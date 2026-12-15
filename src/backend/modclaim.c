/* modclaim.c -- this computer as a publisher at the mod store (modclaim.h). */
#include <windows.h>
#include <bcrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "modclaim.h"
#include "modkey.h"
#include "modcache.h"
#include "modtransfer.h"
#include "modbundle.h"
#include "mp_json.h"
#include "backend_log.h"
#include "../common/text.h"

#ifndef SH_MODCLAIM_PURE
#include "modlibrary.h"
#endif

static SRWLOCK g_lock = SRWLOCK_INIT;      /* the records and the key */
static sh_key *g_key;
static char *g_key_folder;
static char *g_name;                      /* the account name the game showed last (NULL: not read yet) */
#define MC_OLD_KEYS 8
static sh_key *g_old[MC_OLD_KEYS];        /* inactive keys read for their claims' secrets */
#define MC_KEY_SECTION "publishing-key"    /* {"offer": "pending"}: the backup offer after the first publish */
static char *g_root;
static ULONGLONG g_deadline;              /* the busy store's waits end here (GetTickCount64), 0 none */

static void mc_logf(const char *fmt, ...)
{
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(line, sizeof line, _TRUNCATE, fmt, ap);
    va_end(ap);
    backend_log(line);
}

static void mc_why(char **why, const char *fmt, ...)
{
    va_list ap;
    if (!why) return;
    free(*why);
    va_start(ap, fmt);
    *why = sh_vtextf(fmt, ap);
    va_end(ap);
}

/* Forget the loaded keys (lock held): the next use reads the active one again. */
int modclaim_signer_loaded(char id[17]);

static void mc_keys_drop(void)
{
    int i;
    if (g_key) { sh_key_free(g_key); g_key = NULL; }
    for (i = 0; i < MC_OLD_KEYS; i++) if (g_old[i]) { sh_key_free(g_old[i]); g_old[i] = NULL; }
}

void modclaim_set_key_folder(const char *folder)
{
    AcquireSRWLockExclusive(&g_lock);
    free(g_key_folder);
    g_key_folder = folder ? sh_text(folder) : NULL;
    mc_keys_drop();
    ReleaseSRWLockExclusive(&g_lock);
}

void modclaim_set_root(const char *mods_root)
{
    AcquireSRWLockExclusive(&g_lock);
    free(g_root);
    g_root = mods_root ? sh_text(mods_root) : NULL;
    ReleaseSRWLockExclusive(&g_lock);
}

void modclaim_set_budget(unsigned long long ms) { g_deadline = ms ? GetTickCount64() + ms : 0; }

static const char *mc_root(void)
{
    if (g_root) return g_root;
#ifndef SH_MODCLAIM_PURE
    return sh_ms_root();
#else
    return NULL;
#endif
}

/* The key's folder: <data>\publishing beside <data>\mods (malloc'd). */
static char *mc_key_folder(void)
{
    const char *root;
    char *out, *slash;
    if (g_key_folder) return sh_text(g_key_folder);
    if (!(root = mc_root()) || !(out = sh_textf("%s", root))) return NULL;
    slash = strrchr(out, '\\');
    if (!slash) { free(out); return NULL; }
    *slash = 0;
    {
        char *full = sh_textf("%s\\" SH_KEY_DIR, out);
        free(out);
        return full;
    }
}

/* 1 when `folder` (UTF-8) already holds at least one *.key file. When `create_dir` is set, creates `folder`. */
static int mc_folder_has_key(const char *folder, int create_dir)
{
    char *pattern;
    wchar_t *wf, *wp;
    WIN32_FIND_DATAW fd;
    HANDLE h;
    int had = 0;
    if (!folder) return 0;
    if (create_dir && (wf = sh_mb_wpath(folder)) != NULL) {
        CreateDirectoryW(wf, NULL);
        free(wf);
    }
    pattern = sh_textf("%s\\*.key", folder);
    wp = pattern ? sh_mb_wpath(pattern) : NULL;
    h = wp ? FindFirstFileW(wp, &fd) : INVALID_HANDLE_VALUE;
    if (h != INVALID_HANDLE_VALUE) { had = 1; FindClose(h); }
    free(wp);
    free(pattern);
    return had;
}

/* Load or create g_key (caller holds g_lock exclusive). 1 on success. */
static int mc_load_key_locked(int *made, char **why)
{
    char *folder;
    int had, ok;
    if (g_key) return 1;
    folder = mc_key_folder();
    if (!folder) { mc_why(why, "the publishing key's folder is not known"); return 0; }
    had = mc_folder_has_key(folder, 1);
    ok = sh_key_load_or_create(folder, &g_key, why);
    if (ok && !had && made) *made = 1;
    if (ok && g_name) (void)sh_key_set_name(g_key, g_name[0] ? g_name : NULL);
    if (ok) mc_logf("MODS: publish: %s the publishing key %.16s", had ? "using" : "made", sh_key_public(g_key));
    free(folder);
    return ok;
}

/* Locking signer callback: acquires g_lock around key lookup and signing so a concurrent restore or account-name
 * update can never free g_key or g_key->name while a background thread signs a request. */
static int mc_sign_locked(void *context, const char *method, const char *route, const char *timestamp,
                          const char *body_sha, wchar_t **headers)
{
    int ok = 0;
    (void)context;
    if (headers) *headers = NULL;
    AcquireSRWLockExclusive(&g_lock);
    if (!g_key) {
        char *why = NULL;
        (void)mc_load_key_locked(NULL, &why);
        free(why);
    }
    if (g_key) {
        modnet_signer inner = sh_key_signer(g_key);
        ok = inner.sign(inner.context, method, route, timestamp, body_sha, headers);
    }
    ReleaseSRWLockExclusive(&g_lock);
    return ok;
}

int modclaim_signer(modnet_signer *out, int *made, char **why)
{
    int ok;
    if (made) *made = 0;
    AcquireSRWLockExclusive(&g_lock);
    ok = mc_load_key_locked(made, why);
    ReleaseSRWLockExclusive(&g_lock);
    if (ok && out) {
        out->sign = mc_sign_locked;
        out->context = NULL;
    }
    return ok;
}

static mpj *mc_section(const char *section);

/* The records: map-claims holds the published items' claims; map-pending holds the work still to do (a queued claim
 * or release) and the provisional claims (MODCLAIM_PROVISIONAL_PREFIX refs) of publishes in flight. A provisional
 * claim's rev and key live in its map-pending entry, so the Mods tab's list of published maps (map-claims) never names
 * one. Every read-modify-write of a section holds the mods folder's named lock (sh_mb_record_lock), so another thread
 * or process never interleaves with it and every decision reads the record as it is now. The lock is never held over
 * a request to the store. */

static int mc_provisional(const char *ref)
{
    return ref && !strncmp(ref, MODCLAIM_PROVISIONAL_PREFIX, sizeof MODCLAIM_PROVISIONAL_PREFIX - 1);
}

static SRWLOCK g_active_lock = SRWLOCK_INIT;
static char g_active[MODCLAIM_PROVISIONAL_CAP];

void modclaim_set_active(const char *ref)
{
    AcquireSRWLockExclusive(&g_active_lock);
    strcpy_s(g_active, sizeof g_active, ref ? ref : "");
    ReleaseSRWLockExclusive(&g_active_lock);
}

int modclaim_active(const char *ref)
{
    int active;
    AcquireSRWLockShared(&g_active_lock);
    active = ref && g_active[0] && !strcmp(g_active, ref);
    ReleaseSRWLockShared(&g_active_lock);
    return active;
}

static const char *mc_record_section(const char *ref)
{
    return mc_provisional(ref) ? MODCLAIM_PENDING_SECTION : MODCLAIM_CLAIMS_SECTION;
}

static void mc_rec_lock(void)
{
    const char *root = mc_root();
    if (root) sh_mb_record_lock(root);
}

static void mc_rec_unlock(void)
{
    if (mc_root()) sh_mb_record_unlock();
}

static long long mc_time_now(void) { return (long long)time(NULL); }
static long long (*g_now)(void) = mc_time_now;
void modclaim_set_clock(long long (*now)(void)) { g_now = now ? now : mc_time_now; }

/* The id of the key whose secret authorises the claim of `ref`: the record's "key" when it names one, else the
 * active key's (a new claim). */
static void mc_claim_key(const char *ref, char out[17])
{
    mpj *m;
    const mpj *c, *k;
    out[0] = 0;
    m = mc_section(mc_record_section(ref));
    c = m ? mpj_get(m, ref) : NULL;
    k = c ? mpj_get(c, "key") : NULL;
    if (k && k->type == MPJ_STR && strlen(k->text) == 16) memcpy(out, k->text, 17);
    mpj_free(m);
    if (!out[0]) {
        AcquireSRWLockShared(&g_lock);
        if (g_key) sh_key_claim_id(g_key, out);
        ReleaseSRWLockShared(&g_lock);
    }
}

/* The secret of the claim of `ref`, from the key that made the claim (a restore keeps the former key as inactive). A
 * claim whose key is on no file here is claimed anew with the active key. `key_id` gets the id of the key used. */
static int mc_secret(const char *ref, char out[MODNET_HASH_HEX + 1], char key_id[17])
{
    char want[17], have[17];
    int ok = 0, i;
    mc_claim_key(ref, want);
    AcquireSRWLockExclusive(&g_lock);
    if (g_key) {
        sh_key_claim_id(g_key, have);
        if (want[0] && strcmp(want, have)) {
            sh_key *old = NULL;
            for (i = 0; i < MC_OLD_KEYS && g_old[i] && !old; i++) {
                char id[17];
                sh_key_claim_id(g_old[i], id);
                if (!strcmp(id, want)) old = g_old[i];
            }
            if (!old) {
                char *folder = mc_key_folder();
                sh_key *found = NULL;
                if (folder && sh_key_find(folder, want, &found, NULL)) {
                    for (i = 0; i < MC_OLD_KEYS && g_old[i]; i++) {}
                    if (i == MC_OLD_KEYS) { sh_key_free(g_old[0]); memmove(g_old, g_old + 1, sizeof g_old - sizeof g_old[0]); i--; }
                    g_old[i] = old = found;
                }
                free(folder);
            }
            if (old) {
                ok = sh_key_claim_secret(old, ref, out);
                if (ok && key_id) memcpy(key_id, want, 17);
            } else mc_logf("MODS: publish: the key that claimed item '%s' is not on this computer; it is claimed anew", ref);
        }
        if (!ok) {
            ok = sh_key_claim_secret(g_key, ref, out);
            if (ok && key_id) memcpy(key_id, have, 17);
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
    return ok;
}


static mpj *mc_section(const char *section)
{
    const char *root = mc_root();
    char *text = NULL;
    mpj *m = NULL;
    if (root && sh_mb_record_get(root, section, &text) == 1 && text) m = mpj_parse(text, strlen(text));
    free(text);
    if (m && m->type != MPJ_OBJ) { mpj_free(m); m = NULL; }
    return m ? m : mpj_new(MPJ_OBJ);
}

/* A section for a read-modify-write: NULL when the record cannot be read (its write would replace what it holds). */
static mpj *mc_section_edit(const char *section)
{
    const char *root = mc_root();
    char *text = NULL;
    mpj *m = NULL;
    int got = root ? sh_mb_record_get(root, section, &text) : -1;
    if (got < 0) { free(text); return NULL; }
    if (got == 1 && text) m = mpj_parse(text, strlen(text));
    free(text);
    if (m && m->type != MPJ_OBJ) { mpj_free(m); m = NULL; }
    return m ? m : mpj_new(MPJ_OBJ);
}

static int mc_section_save(const char *section, const mpj *m)
{
    const char *root = mc_root();
    size_t len = 0;
    char *text = m ? mpj_dump(m, &len) : NULL;
    int ok = root && text && sh_mb_record_put(root, section, text);
    free(text);
    return ok;
}

/* A ref as a record key: plain tokens only (the engine's item ids are), so nothing needs escaping; any length. */
static int mc_ref_ok(const char *ref)
{
    size_t n = ref ? strlen(ref) : 0;
    if (!n || !modnet_valid_ref(ref)) return 0;
    for (; *ref; ref++)
        if (!((*ref >= '0' && *ref <= '9') || (*ref >= 'a' && *ref <= 'z') || (*ref >= 'A' && *ref <= 'Z') || *ref == '-' ||
              *ref == '_' || *ref == '.' || *ref == ':')) return 0;
    return 1;
}

static mpj *mc_units_json(const char *const *units, size_t n)
{
    mpj *a = mpj_new(MPJ_ARR);
    size_t i;
    for (i = 0; a && i < n; i++)
        if (modnet_valid_hash(units[i]) && !mpj_push(a, mpj_new_str(units[i]))) { mpj_free(a); a = NULL; }
    return a;
}

/* A JSON string body (no quotes) of `s` for mpj_new_str: '"', '\\' and control characters escaped (malloc'd). */
static char *mc_escape(const char *s)
{
    size_t n = s ? strlen(s) : 0, i, o = 0;
    char *out = (char *)malloc(n * 6 + 1);
    if (!out) return NULL;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') { out[o++] = '\\'; out[o++] = (char)c; }
        else if (c < 0x20) o += (size_t)_snprintf_s(out + o, 7, _TRUNCATE, "\\u%04x", c);
        else out[o++] = (char)c;
    }
    out[o] = 0;
    return out;
}

static mpj *mc_text_json(const char *s)
{
    char *e = mc_escape(s ? s : "");
    mpj *v = e ? mpj_new_str(e) : NULL;
    free(e);
    return v;
}

static long long mc_int_of(const mpj *e, const char *key)
{
    const mpj *v = e ? mpj_get(e, key) : NULL;
    return v && mpj_is_num(v) ? mpj_int(v) : 0;
}

static long long mc_rev_of(const char *ref)
{
    mpj *m = mc_section(mc_record_section(ref));
    long long rev = mc_int_of(m ? mpj_get(m, ref) : NULL, "rev");
    mpj_free(m);
    return rev;
}

/* A copy of an entry's "mods" (the namespaces the claim's units serve, for the Mods tab), or a fresh empty array. */
static mpj *mc_mods_copy(const mpj *entry)
{
    const mpj *old = entry ? mpj_get(entry, "mods") : NULL;
    mpj *a = mpj_new(MPJ_ARR);
    int k;
    for (k = 0; a && old && old->type == MPJ_ARR && k < old->n; k++)
        if (old->items[k] && old->items[k]->type == MPJ_STR && !mpj_push(a, mpj_new_str(old->items[k]->text))) {
            mpj_free(a);
            a = NULL;
        }
    return a;
}

/* Record that the store holds the claim of `ref` at `rev` with `units`, made with the key `fp`. A published item's
 * record is in map-claims; a provisional claim's rev and key go into its own map-pending entry (which must exist). 1
 * when written: a claim the store holds but this computer could not record is reported (MODNET_E_LOCAL), never
 * dropped quietly. */
static int mc_claim_store(const char *ref, long long rev, const char *const *units, size_t n, const char *fp)
{
    mpj *m;
    int ok = 0;
    mc_rec_lock();
    m = mc_section_edit(mc_record_section(ref));
    if (m && mc_provisional(ref)) {
        mpj *e = (mpj *)mpj_get(m, ref);
        if (e && e->type == MPJ_OBJ && mpj_set(e, "rev", mpj_new_int(rev)) && mpj_set(e, "key", mpj_new_str(fp)) &&
            mpj_set(e, "claimed", mpj_new_int(1)))
            ok = mc_section_save(MODCLAIM_PENDING_SECTION, m);
    } else if (m) {
        mpj *c = mpj_new(MPJ_OBJ);
        int built = c && mpj_set(c, "rev", mpj_new_int(rev)) && mpj_set(c, "units", mc_units_json(units, n)) &&
                    mpj_set(c, "key", mpj_new_str(fp)) && mpj_set(c, "mods", mc_mods_copy(mpj_get(m, ref))) &&
                    mpj_set(c, "at", mpj_new_int(g_now()));
        if (!built) mpj_free(c);
        else if (mpj_set(m, ref, c)) ok = mc_section_save(MODCLAIM_CLAIMS_SECTION, m);
    }
    mpj_free(m);
    mc_rec_unlock();
    if (!ok) mc_logf("MODS: publish: the claim of '%s' could not be recorded on this computer", ref);
    return ok;
}

void modclaim_set_mods(const char *ref, const char *const *salts, size_t n)
{
    mpj *m, *c, *a;
    size_t i;
    int k, dup;
    if (!mc_ref_ok(ref) || mc_provisional(ref)) return;
    mc_rec_lock();
    m = mc_section_edit(MODCLAIM_CLAIMS_SECTION);
    c = m ? (mpj *)mpj_get(m, ref) : NULL;
    if (m && !c && (c = mpj_new(MPJ_OBJ)) != NULL && !mpj_set(m, ref, c)) c = NULL;
    a = mpj_new(MPJ_ARR);
    for (i = 0; a && i < n; i++) {
        if (!salts[i] || !salts[i][0]) continue;
        for (k = 0, dup = 0; k < a->n && !dup; k++) dup = !strcmp(a->items[k]->text, salts[i]);
        if (!dup && !mpj_push(a, mpj_new_str(salts[i]))) { mpj_free(a); a = NULL; }
    }
    if (c && a && mpj_set(c, "mods", a)) (void)mc_section_save(MODCLAIM_CLAIMS_SECTION, m);
    else mpj_free(a);
    mpj_free(m);
    mc_rec_unlock();
}

static void mc_claim_forget(const char *ref)
{
    mpj *m;
    if (mc_provisional(ref)) return;   /* its record is its map-pending entry */
    mc_rec_lock();
    m = mc_section_edit(MODCLAIM_CLAIMS_SECTION);
    if (m && mpj_drop(m, ref)) (void)mc_section_save(MODCLAIM_CLAIMS_SECTION, m);
    mpj_free(m);
    mc_rec_unlock();
}

/* A copy of the map-pending entry of `ref` as it is now (NULL: none). */
static mpj *mc_entry(const char *ref)
{
    mpj *m = mc_section(MODCLAIM_PENDING_SECTION), *e = NULL;
    const mpj *v = m ? mpj_get(m, ref) : NULL;
    if (v && v->type == MPJ_OBJ) e = mpj_clone(v);
    mpj_free(m);
    return e;
}

/* Change the map-pending entry of `ref` under the lock: `fn` edits *entry (NULL when there is none; it may make one or
 * set it NULL to drop it). 1 when written (or nothing changed). */
typedef int (*mc_entry_fn)(mpj **entry, void *context);
static int mc_entry_edit(const char *ref, mc_entry_fn fn, void *context)
{
    mpj *m, *e;
    int ok = 0, changed;
    mc_rec_lock();
    m = mc_section_edit(MODCLAIM_PENDING_SECTION);
    if (m) {
        const mpj *cur = mpj_get(m, ref);
        e = cur && cur->type == MPJ_OBJ ? mpj_clone(cur) : NULL;
        changed = fn(&e, context);
        if (changed <= 0) { ok = !changed; mpj_free(e); }
        else if (!e) ok = !cur || (mpj_drop(m, ref) && mc_section_save(MODCLAIM_PENDING_SECTION, m));
        else ok = mpj_set(m, ref, e) && mc_section_save(MODCLAIM_PENDING_SECTION, m);   /* mpj_set owns e */
    }
    mpj_free(m);
    mc_rec_unlock();
    return ok;
}

static int mc_drop_fn(mpj **e, void *c) { (void)c; if (!*e) return 0; mpj_free(*e); *e = NULL; return 1; }

static int mc_pending_drop(const char *ref) { return mc_entry_edit(ref, mc_drop_fn, NULL); }

/* A queued claim or release: what the entry becomes. */
typedef struct mc_queue_args {
    const char *const *units;
    size_t n;
    int code;
    long long base, now;
    char old_prov[MODCLAIM_PROVISIONAL_CAP];
} mc_queue_args;

static int mc_queue_fn(mpj **e, void *context)
{
    mc_queue_args *a = (mc_queue_args *)context;
    /* A late claim failure must not replace an explicit release recorded during the request. */
    if (a->code && a->units && mpj_str_is(mpj_get(*e, "do"), "release")) return 0;
    mpj *old = *e, *n = mpj_new(MPJ_OBJ);
    const mpj *prov = old ? mpj_get(old, "provisional") : NULL;
    int ok = n && mpj_set(n, "do", mpj_new_str(a->units ? "claim" : "release")) &&
             (!a->units || mpj_set(n, "units", mc_units_json(a->units, a->n))) && mpj_set(n, "base", mpj_new_int(a->base)) &&
             mpj_set(n, "at", mpj_new_int(a->now));
    /* a claim keeps the provisional claim it will release once it lands; a release replacing a queued claim hands
     * back the provisional ref so the caller marks it for release instead of orphaning it */
    if (ok && prov && prov->type == MPJ_STR) {
        if (a->units) ok = mpj_set(n, "provisional", mpj_new_str(prov->text));
        else if (mc_provisional(prov->text)) strcpy_s(a->old_prov, sizeof a->old_prov, prov->text);
    }
    if (ok && a->code) {
        /* a refusal that would recur (a quota, a wrong secret, refused content) waits a day before it is asked again;
         * a busy or unreachable store is asked again at the next start */
        ok = mpj_set(n, "error", mpj_new_int(a->code)) &&
             (modnet_transient(a->code) || a->code == MODNET_E_LOCAL ||
              mpj_set(n, "retry_at", mpj_new_int(a->now + MODCLAIM_RETRY_SECONDS)));
    }
    if (!ok) { mpj_free(n); return -1; }
    mpj_free(old);
    *e = n;
    return 1;
}

int modclaim_queue(const char *ref, const char *const *units, size_t n)
{
    return modclaim_queue_failed(ref, units, n, 0);
}

int modclaim_queue_failed(const char *ref, const char *const *units, size_t n, int code)
{
    mc_queue_args a;
    int ok;
    if (!mc_ref_ok(ref) || mc_provisional(ref)) return 0;
    memset(&a, 0, sizeof a);
    a.units = units;
    a.n = n;
    a.code = code;
    a.base = mc_rev_of(ref);
    a.now = g_now();
    ok = mc_entry_edit(ref, mc_queue_fn, &a);
    if (ok && !units && a.old_prov[0]) (void)modclaim_abandon_record(a.old_prov);
    if (ok) mc_logf("MODS: publish: the %s of item '%s' is queued%s", units ? "claim" : "release", ref,
                    code && !modnet_transient(code) && code != MODNET_E_LOCAL ? "; it is asked again in a day"
                                                                              : "; it is retried at every start");
    else mc_logf("MODS: publish: the %s of item '%s' could not be queued on this computer", units ? "claim" : "release", ref);
    return ok;
}

/* A provisional claim to release: its entry becomes a queued release that keeps the rev and key its secret needs. */
static int mc_to_release_fn(mpj **e, void *context)
{
    (void)context;
    if (!*e) return 0;
    if (mpj_str_is(mpj_get(*e, "do"), "release")) return 0;
    if (!mpj_set(*e, "do", mpj_new_str("release")) || !mpj_set(*e, "at", mpj_new_int(g_now()))) return -1;
    return 1;
}

int modclaim_known(const char *ref)
{
    mpj *c, *p;
    int known;
    if (!ref) return 0;
    c = mc_section(MODCLAIM_CLAIMS_SECTION);
    p = mc_section(MODCLAIM_PENDING_SECTION);
    known = (c && mpj_get(c, ref)) || (p && mpj_get(p, ref) && mpj_str_is(mpj_get(mpj_get(p, ref), "do"), "claim"));
    mpj_free(c);
    mpj_free(p);
    return known;
}

/* Every unit the records name, each once. */
static void mc_collect(const mpj *m, char (**out)[MODNET_HASH_HEX + 1], size_t *n, size_t *cap)
{
    int i, k;
    for (i = 0; m && m->type == MPJ_OBJ && i < m->n; i++) {
        const mpj *u = mpj_get(m->items[i], "units");
        for (k = 0; u && u->type == MPJ_ARR && k < u->n; k++) {
            size_t j;
            int seen = 0;
            if (!u->items[k] || u->items[k]->type != MPJ_STR || !modnet_valid_hash(u->items[k]->text)) continue;
            for (j = 0; j < *n && !seen; j++) seen = !strcmp((*out)[j], u->items[k]->text);
            if (seen) continue;
            if (*n == *cap) {
                size_t c2 = *cap ? *cap * 2 : 32;
                char (*g)[MODNET_HASH_HEX + 1] = realloc(*out, c2 * sizeof *g);
                if (!g) return;
                *out = g;
                *cap = c2;
            }
            strcpy_s((*out)[(*n)++], MODNET_HASH_HEX + 1, u->items[k]->text);
        }
    }
}

size_t modclaim_held(char (**out)[MODNET_HASH_HEX + 1])
{
    mpj *c, *p;
    size_t n = 0, cap = 0;
    *out = NULL;
    c = mc_section(MODCLAIM_CLAIMS_SECTION);
    p = mc_section(MODCLAIM_PENDING_SECTION);
    mc_collect(c, out, &n, &cap);
    mc_collect(p, out, &n, &cap);
    mpj_free(c);
    mpj_free(p);
    return n;
}

/* A busy answer (429, 503, unreachable) is retried after its Retry-After while the budget lasts. 1 to retry. A quota
 * refusal (403 quota) is never retried here. */
static int mc_wait(const modnet_result *r, int code, unsigned attempt, const modnet_io *io)
{
    ULONGLONG now = GetTickCount64(), wait;
    if (code != MODNET_E_RATE && code != MODNET_E_UNAVAILABLE && code != MODNET_E_TIMEOUT && code != MODNET_E_NET) return 0;
    if (r && r->offline) return 0;
    if (!g_deadline || now >= g_deadline || attempt >= 6) return 0;
    wait = r && r->retry_after_ms ? r->retry_after_ms : 1000ull << attempt;
    if (now + wait > g_deadline) return 0;
    while (wait) {
        DWORD step = wait > 250 ? 250 : (DWORD)wait;
        if (io && io->cancel && *io->cancel) return 0;
        Sleep(step);
        wait -= step;
    }
    return 1;
}

void modclaim_plan_free(modclaim_plan *plan)
{
    size_t i;
    if (!plan) return;
    sh_transfer_free(plan->transfer);
    if (plan->unit_missing) {
        for (i = 0; i < plan->n; i++) free(plan->unit_missing[i]);
        free(plan->unit_missing);
    }
    free(plan->unit_nmissing);
    free(plan->unit_begun);
    for (i = 0; i < plan->n; i++) sh_cache_release_unit(plan->units[i]);
    free(plan->units);
    free(plan->state);
    free(plan->bytes);
    memset(plan, 0, sizeof *plan);
}

#define MC_CLAIM_PAR_THREADS 6

typedef struct mc_claim_sha_set {
    char (*slots)[MODNET_HASH_HEX + 1];
    size_t cap;
    size_t n;
} mc_claim_sha_set;

static size_t mc_claim_sha_hash(const char *sha)
{
    size_t h = 0;
    int i;
    for (i = 0; i < 16; i++) {
        char c = sha[i];
        unsigned v = (c >= '0' && c <= '9') ? (unsigned)(c - '0') : (unsigned)(c - 'a' + 10);
        h = (h << 4) | v;
    }
    return h;
}

static void mc_claim_sha_set_free(mc_claim_sha_set *s)
{
    free(s->slots);
    memset(s, 0, sizeof *s);
}

/* Insert `sha` into `s`: 1 newly added, 0 already present, -1 OOM. */
static int mc_claim_sha_set_add(mc_claim_sha_set *s, const char *sha)
{
    size_t mask, idx;
    if (!s->cap || (s->n + 1) * 10 >= s->cap * 7) {
        size_t ncap = s->cap ? s->cap * 2 : 256, i;
        char (*nslots)[MODNET_HASH_HEX + 1] = (char (*)[MODNET_HASH_HEX + 1])calloc(ncap, sizeof *nslots);
        if (!nslots) return -1;
        mask = ncap - 1;
        for (i = 0; i < s->cap; i++) {
            if (!s->slots[i][0]) continue;
            idx = mc_claim_sha_hash(s->slots[i]) & mask;
            while (nslots[idx][0]) idx = (idx + 1) & mask;
            memcpy(nslots[idx], s->slots[i], MODNET_HASH_HEX + 1);
        }
        free(s->slots);
        s->slots = nslots;
        s->cap = ncap;
    }
    mask = s->cap - 1;
    idx = mc_claim_sha_hash(sha) & mask;
    while (s->slots[idx][0]) {
        if (!memcmp(s->slots[idx], sha, MODNET_HASH_HEX)) return 0;
        idx = (idx + 1) & mask;
    }
    memcpy(s->slots[idx], sha, MODNET_HASH_HEX + 1);
    s->n++;
    return 1;
}

typedef struct mc_file_size_slot {
    char sha[MODNET_HASH_HEX + 1];
    unsigned long long size;
    int used;
} mc_file_size_slot;

/* Build an O(1) sha -> size lookup over one unit manifest's files[] array (first entry wins). */
static mc_file_size_slot *mc_manifest_size_map(const char *manifest, size_t len, size_t *out_cap)
{
    mpj *m = mpj_parse(manifest, len);
    const mpj *files = m ? mpj_get(m, "files") : NULL;
    mc_file_size_slot *slots = NULL;
    size_t cap = 16, mask;
    int i;
    *out_cap = 0;
    if (!files || files->type != MPJ_ARR || files->n <= 0) { mpj_free(m); return NULL; }
    while (cap < (size_t)files->n * 2 + 8) cap *= 2;
    slots = (mc_file_size_slot *)calloc(cap, sizeof *slots);
    if (!slots) { mpj_free(m); return NULL; }
    mask = cap - 1;
    for (i = 0; i < files->n; i++) {
        const mpj *sha = mpj_get(files->items[i], "sha256"), *sz = mpj_get(files->items[i], "size");
        size_t idx;
        if (!sha || sha->type != MPJ_STR || !modnet_valid_hash(sha->text) || !sz || !mpj_is_num(sz)) continue;
        idx = mc_claim_sha_hash(sha->text) & mask;
        while (slots[idx].used) {
            if (!memcmp(slots[idx].sha, sha->text, MODNET_HASH_HEX)) break;
            idx = (idx + 1) & mask;
        }
        if (!slots[idx].used) {
            memcpy(slots[idx].sha, sha->text, MODNET_HASH_HEX + 1);
            slots[idx].size = (unsigned long long)mpj_int(sz);
            slots[idx].used = 1;
        }
    }
    mpj_free(m);
    *out_cap = cap;
    return slots;
}

static unsigned long long mc_size_map_lookup(const mc_file_size_slot *slots, size_t cap, const char *sha)
{
    size_t mask, idx;
    if (!slots || !cap) return 0;
    mask = cap - 1;
    idx = mc_claim_sha_hash(sha) & mask;
    while (slots[idx].used) {
        if (!memcmp(slots[idx].sha, sha, MODNET_HASH_HEX)) return slots[idx].size;
        idx = (idx + 1) & mask;
    }
    return 0;
}

typedef struct mc_begin_pool {
    const modnet_begin_item *items;
    modnet_begin_unit_out *outs;
    size_t n;
    const modnet_signer *signer;
    const modnet_io *io;
    volatile LONG next;
    volatile LONG stop;
    CRITICAL_SECTION lock;
    int err_code;
    char *err_msg;
} mc_begin_pool;

static DWORD WINAPI mc_begin_worker(LPVOID context)
{
    mc_begin_pool *p = (mc_begin_pool *)context;
    for (;;) {
        LONG j = InterlockedIncrement(&p->next) - 1;
        int held = 0, code;
        char (*need)[MODNET_HASH_HEX + 1] = NULL;
        size_t nneed = 0;
        unsigned attempt = 0;
        modnet_result pr;
        if (j < 0 || (size_t)j >= p->n || InterlockedCompareExchange(&p->stop, 0, 0)) break;
        do {
            memset(&pr, 0, sizeof pr);
            code = modnet_begin_unit(p->items[j].hash, p->items[j].manifest, p->items[j].len, p->signer, &held,
                                     &need, &nneed, p->io, &pr);
        } while (code != MODNET_OK && mc_wait(&pr, code, attempt++, p->io));
        if (code == MODNET_E_BLOCKED) {
            p->outs[j].removed = 1;
            if (pr.message && pr.message[0]) p->outs[j].why = sh_text(pr.message);
            free(need);
            continue;
        }
        if (code != MODNET_OK) {
            free(need);
            EnterCriticalSection(&p->lock);
            if (p->err_code == MODNET_OK) {
                p->err_code = code;
                p->err_msg = sh_text(pr.message ? pr.message : modnet_code_text(code));
            }
            InterlockedExchange(&p->stop, 1);
            LeaveCriticalSection(&p->lock);
            break;
        }
        p->outs[j].held = held;
        p->outs[j].missing = need;
        p->outs[j].nmissing = nneed;
    }
    return 0;
}

int modclaim_plan_units(const char *const *units, size_t n, modclaim_plan *plan, const modnet_io *io, char **why)
{
    modnet_result r;
    modnet_signer signer;
    int code = MODNET_OK, *states = NULL, legacy = 0;
    size_t i, j, nbegin = 0, *begin_idx = NULL;
    char **manifests = NULL;
    modnet_begin_item *begin_items = NULL;
    modnet_begin_unit_out *begin_outs = NULL;
    mc_claim_sha_set seen_blobs = {0};
    unsigned attempt = 0;

    memset(plan, 0, sizeof *plan);
    if (!n) return MODNET_OK;
    plan->units = calloc(n, sizeof *plan->units);
    plan->state = (int *)calloc(n, sizeof *plan->state);
    plan->bytes = (unsigned long long *)calloc(n, sizeof *plan->bytes);
    plan->unit_missing = (char (**)[MODNET_HASH_HEX + 1])calloc(n, sizeof *plan->unit_missing);
    plan->unit_nmissing = (size_t *)calloc(n, sizeof *plan->unit_nmissing);
    plan->unit_begun = (int *)calloc(n, sizeof *plan->unit_begun);
    states = (int *)calloc(n, sizeof *states);
    if (!plan->units || !plan->state || !plan->bytes || !plan->unit_missing || !plan->unit_nmissing ||
        !plan->unit_begun || !states) {
        free(states);
        modclaim_plan_free(plan);
        return MODNET_E_NOMEM;
    }
    plan->n = n;
    for (i = 0; i < n; i++) {
        strcpy_s(plan->units[i], MODNET_HASH_HEX + 1, units[i]);
        sh_cache_hold_unit(units[i]);
    }
    if (!modclaim_signer(&signer, NULL, why)) { free(states); modclaim_plan_free(plan); return MODNET_E_KEY; }
    /* A complete local publish needs only the signed manifest exchange. The status route
     * remains necessary when a map also carries remote-only pins or moderated units. */
    manifests = calloc(n, sizeof *manifests);
    begin_items = calloc(n, sizeof *begin_items);
    if (!manifests || !begin_items) { code = MODNET_E_NOMEM; goto fail; }
    for (i = 0; i < n; i++) {
        size_t len = 0;
        if (sh_cache_unit_state(units[i], NULL, NULL, NULL) != 1 ||
            !(manifests[i] = sh_cache_manifest(units[i], &len))) break;
        begin_items[i].hash = units[i];
        begin_items[i].manifest = manifests[i];
        begin_items[i].len = len;
        nbegin++;
    }
    if (nbegin == n) {
        code = sh_transfer_begin(begin_items, n, &signer, io, &plan->transfer, states, plan->bytes, why);
        if (code == MODNET_OK) {
            for (i = 0; i < n; i++) {
                plan->state[i] = states[i] ? MODCLAIM_HELD : MODCLAIM_MISSING;
                if (!states[i]) plan->missing++;
                plan->missing_bytes += plan->bytes[i];
            }
            goto finish;
        }
        if (code != MODNET_E_NOT_FOUND && code != MODNET_E_BLOCKED) goto fail;
        legacy = code == MODNET_E_NOT_FOUND;
        if (why) { free(*why); *why = NULL; }
    }
    for (i = 0; i < nbegin; i++) { free(manifests[i]); manifests[i] = NULL; }
    nbegin = 0;
    do code = modnet_unit_status(units, n, states, io, &r);
    while (code != MODNET_OK && mc_wait(&r, code, attempt++, io));
    if (code != MODNET_OK) {
        mc_why(why, "%s", r.message ? r.message : modnet_code_text(code));
        goto fail;
    }

    begin_idx = (size_t *)calloc(n, sizeof *begin_idx);
    if (!begin_idx || !manifests || !begin_items) {
        code = MODNET_E_NOMEM;
        goto fail;
    }
    for (i = 0; i < n; i++) {
        size_t missing = 0, mlen = 0;
        unsigned long long mbytes = 0;
        char *manifest;
        /* Already held at the store: no local files are needed. */
        if (states[i] == MODNET_UNIT_HELD) { plan->state[i] = MODCLAIM_HELD; continue; }
        if (states[i] == MODNET_UNIT_REMOVED) { plan->state[i] = MODCLAIM_REMOVED; plan->removed++; continue; }
        /* Missing at the store: here whole (its manifest and every file in the cache or a local mod)? */
        if (sh_cache_unit_state(units[i], &missing, &mbytes, NULL) != 1 || !(manifest = sh_cache_manifest(units[i], &mlen))) {
            plan->state[i] = MODCLAIM_ABSENT;
            plan->absent++;
            continue;
        }
        begin_idx[nbegin] = i;
        manifests[nbegin] = manifest;
        begin_items[nbegin].hash = units[i];
        begin_items[nbegin].manifest = manifest;
        begin_items[nbegin].len = mlen;
        nbegin++;
    }

    /* A map can combine remote-only pins and new local content. Once status has
     * accounted for the pins, offer all remaining local manifests together. */
    if (nbegin && !legacy) {
        memset(states, 0, n * sizeof *states);
        code = sh_transfer_begin(begin_items, nbegin, &signer, io, &plan->transfer, states, plan->bytes, why);
        if (code == MODNET_OK) {
            /* Move the compact list back to map order, from the end to avoid overlap. */
            for (j = nbegin; j-- > 0;) {
                size_t ui = begin_idx[j];
                plan->state[ui] = states[j] ? MODCLAIM_HELD : MODCLAIM_MISSING;
                if (!states[j]) plan->missing++;
                plan->missing_bytes += plan->bytes[j];
                if (ui != j) { plan->bytes[ui] = plan->bytes[j]; plan->bytes[j] = 0; }
            }
            goto finish;
        }
        if (code != MODNET_E_NOT_FOUND) goto fail;
    }
    if (nbegin > 0) {
        begin_outs = (modnet_begin_unit_out *)calloc(nbegin, sizeof *begin_outs);
        if (!begin_outs) { code = MODNET_E_NOMEM; goto fail; }
        attempt = 0;
        do {
            memset(&r, 0, sizeof r);
            code = modnet_begin_units(begin_items, nbegin, &signer, begin_outs, io, &r);
        } while (code != MODNET_OK && code != MODNET_E_NOT_FOUND && mc_wait(&r, code, attempt++, io));

        if (code == MODNET_E_NOT_FOUND) {
            /* Older store without POST /mods/units/begin: fall back to 6-way parallel modnet_begin_unit. */
            mc_begin_pool pool;
            HANDLE threads[MC_CLAIM_PAR_THREADS];
            DWORD started = 0, t;
            memset(&pool, 0, sizeof pool);
            pool.items = begin_items;
            pool.outs = begin_outs;
            pool.n = nbegin;
            pool.signer = &signer;
            pool.io = io;
            InitializeCriticalSection(&pool.lock);
            for (t = 0; t < MC_CLAIM_PAR_THREADS && t < nbegin; t++) {
                threads[started] = CreateThread(NULL, 0, mc_begin_worker, &pool, 0, NULL);
                if (threads[started]) started++;
            }
            if (!started) (void)mc_begin_worker(&pool);
            else WaitForMultipleObjects(started, threads, TRUE, INFINITE);
            for (t = 0; t < started; t++) CloseHandle(threads[t]);
            DeleteCriticalSection(&pool.lock);
            code = pool.err_code;
            if (code != MODNET_OK) {
                mc_why(why, "%s", pool.err_msg ? pool.err_msg : modnet_code_text(code));
                free(pool.err_msg);
                goto fail;
            }
            free(pool.err_msg);
        } else if (code != MODNET_OK) {
            mc_why(why, "%s", r.message ? r.message : modnet_code_text(code));
            goto fail;
        }

        /* O(1) cross-unit missing-blob deduplication across all begun units. */
        for (j = 0; j < nbegin; j++) {
            size_t ui = begin_idx[j];
            if (begin_outs[j].removed) {
                plan->state[ui] = MODCLAIM_REMOVED;
                plan->removed++;
                continue;
            }
            if (begin_outs[j].refused) {
                mc_why(why, "%s", begin_outs[j].why ? begin_outs[j].why : "the mod store refused part of the mod content");
                code = MODNET_E_ARG;
                goto fail;
            }
            if (begin_outs[j].held) {
                plan->state[ui] = MODCLAIM_HELD;
                continue;
            }
            plan->state[ui] = MODCLAIM_MISSING;
            plan->unit_begun[ui] = 1;
            plan->missing++;
            if (begin_outs[j].nmissing > 0) {
                size_t scap = 0, m, ucount = 0;
                mc_file_size_slot *smap = mc_manifest_size_map(begin_items[j].manifest, begin_items[j].len, &scap);
                char (*ulist)[MODNET_HASH_HEX + 1] =
                    (char (*)[MODNET_HASH_HEX + 1])calloc(begin_outs[j].nmissing, sizeof *ulist);
                if (!ulist || (!smap && begin_items[j].len > 0 && strstr(begin_items[j].manifest, "\"sha256\""))) {
                    free(smap);
                    free(ulist);
                    code = MODNET_E_NOMEM;
                    goto fail;
                }
                for (m = 0; m < begin_outs[j].nmissing; m++) {
                    const char *bsha = begin_outs[j].missing[m];
                    int added = mc_claim_sha_set_add(&seen_blobs, bsha);
                    if (added < 0) {
                        free(smap);
                        free(ulist);
                        code = MODNET_E_NOMEM;
                        goto fail;
                    }
                    if (!added) continue;   /* shared blob already assigned & counted on an earlier unit */
                    memcpy(ulist[ucount], bsha, MODNET_HASH_HEX + 1);
                    ucount++;
                    plan->bytes[ui] += mc_size_map_lookup(smap, scap, bsha);
                }
                free(smap);
                if (ucount > 0) {
                    plan->unit_missing[ui] = ulist;
                    plan->unit_nmissing[ui] = ucount;
                    plan->missing_bytes += plan->bytes[ui];
                } else {
                    free(ulist);
                }
            }
        }
        modnet_begin_units_free(begin_outs, nbegin);
        free(begin_outs);
        begin_outs = NULL;
    }

finish:
    mc_claim_sha_set_free(&seen_blobs);
    for (j = 0; j < nbegin; j++) free(manifests[j]);
    free(manifests);
    free(begin_items);
    free(begin_idx);
    free(states);
    return MODNET_OK;

fail:
    if (begin_outs) {
        modnet_begin_units_free(begin_outs, nbegin);
        free(begin_outs);
    }
    mc_claim_sha_set_free(&seen_blobs);
    if (manifests) for (j = 0; j < nbegin; j++) free(manifests[j]);
    free(manifests);
    free(begin_items);
    free(begin_idx);
    free(states);
    modclaim_plan_free(plan);
    return code;
}

/* The caller's progress across the plan: each unit reports its own monotonic bytes; a unit that starts again from zero
 * adds the last one's total to the base. */
typedef struct mc_progress { const modnet_io *outer; unsigned long long base, last_done, last_total, total; } mc_progress;
static void mc_progress_fn(void *context, unsigned long long done, unsigned long long total)
{
    mc_progress *p = (mc_progress *)context;
    if (done < p->last_done) p->base += p->last_total ? p->last_total : p->last_done;
    p->last_done = done;
    p->last_total = total;
    if (p->outer && p->outer->progress) {
        unsigned long long sum = p->base + done;
        p->outer->progress(p->outer->context, sum > p->total ? p->total : sum, p->total);
    }
}

typedef struct mc_complete_pool {
    const modclaim_plan *plan;
    const size_t *indices;
    size_t n;
    const modnet_signer *signer;
    const modnet_io *io;
    volatile LONG next;
    volatile LONG stop;
    CRITICAL_SECTION lock;
    int err_code;
    char *err_why;
} mc_complete_pool;

static DWORD WINAPI mc_complete_worker(LPVOID context)
{
    mc_complete_pool *p = (mc_complete_pool *)context;
    for (;;) {
        LONG j = InterlockedIncrement(&p->next) - 1;
        size_t i;
        unsigned attempt = 0;
        int code;
        modnet_result pr;
        if (j < 0 || (size_t)j >= p->n || InterlockedCompareExchange(&p->stop, 0, 0)) break;
        i = p->indices[j];
        do {
            memset(&pr, 0, sizeof pr);
            code = modnet_complete_unit(p->plan->units[i], p->signer, p->io, &pr);
        } while (code != MODNET_OK && code != MODNET_E_NOT_FOUND && code != MODNET_E_CONFLICT &&
                 mc_wait(&pr, code, attempt++, p->io));
        if (code == MODNET_E_NOT_FOUND || code == MODNET_E_CONFLICT) {
            /* Self-heal if the pending unit record expired or needed a blob re-upload. */
            char *local_why = NULL;
            sh_cache_upload_stats st;
            modnet_io silent_io = {0};
            if (p->io) silent_io.cancel = p->io->cancel;
            attempt = 0;
            for (;;) {
                memset(&st, 0, sizeof st);
                memset(&pr, 0, sizeof pr);
                free(local_why);
                local_why = NULL;
                code = sh_cache_publish_unit(p->plan->units[i], p->signer, &silent_io, &st, &local_why);
                if (code == MODNET_OK || !mc_wait(&pr, code, attempt++, &silent_io)) break;
            }
            if (code != MODNET_OK) {
                EnterCriticalSection(&p->lock);
                if (p->err_code == MODNET_OK) {
                    p->err_code = code;
                    p->err_why = local_why;
                    local_why = NULL;
                }
                InterlockedExchange(&p->stop, 1);
                LeaveCriticalSection(&p->lock);
            }
            free(local_why);
            continue;
        }
        if (code != MODNET_OK) {
            EnterCriticalSection(&p->lock);
            if (p->err_code == MODNET_OK) {
                p->err_code = code;
                p->err_why = sh_text(pr.message ? pr.message : modnet_code_text(code));
            }
            InterlockedExchange(&p->stop, 1);
            LeaveCriticalSection(&p->lock);
            break;
        }
        mc_logf("MODS: publish: unit %.16s finalized (shared blobs already held)", p->plan->units[i]);
    }
    return 0;
}

int modclaim_upload(const modclaim_plan *plan, const modnet_io *io, char **why)
{
    modnet_signer signer;
    mc_progress prog;
    modnet_io mine;
    const modnet_io *outer_io = io;
    size_t i, *complete_only = NULL, ncomplete_only = 0;

    if (!modclaim_signer(&signer, NULL, why)) return MODNET_E_KEY;
    if (!plan || !plan->n) return MODNET_OK;
    if (plan->transfer) return sh_transfer_send(plan->transfer, &signer, io, NULL, why);
    memset(&prog, 0, sizeof prog);
    memset(&mine, 0, sizeof mine);
    prog.outer = outer_io;
    prog.total = plan->missing_bytes;
    if (outer_io) mine.cancel = outer_io->cancel;
    mine.progress = mc_progress_fn;
    mine.context = &prog;

    /* Phase 1: upload all units carrying unique missing blobs (or un-begun units), skipping redundant 2nd begin. */
    for (i = 0; i < plan->n; i++) {
        sh_cache_upload_stats st;
        unsigned attempt = 0;
        int code;
        int begun = plan->unit_begun && plan->unit_begun[i];
        size_t nknown = (begun && plan->unit_nmissing) ? plan->unit_nmissing[i] : 0;
        const char (*known)[MODNET_HASH_HEX + 1] =
            (begun && plan->unit_missing && plan->unit_missing[i])
                ? (const char (*)[MODNET_HASH_HEX + 1])plan->unit_missing[i] : NULL;
        if (plan->state[i] != MODCLAIM_MISSING) continue;
        if (begun && nknown == 0) continue;   /* finalized in Phase 2 once shared blobs are stored */
        for (;;) {
            modnet_result r;
            memset(&st, 0, sizeof st);
            memset(&r, 0, sizeof r);
            code = sh_cache_publish_unit_known(plan->units[i], known, nknown, begun, &signer, &mine, &st, why);
            if (code == MODNET_OK || !mc_wait(&r, code, attempt++, &mine)) break;
        }
        if (code != MODNET_OK) return code;
        prog.base += prog.last_total ? prog.last_total : prog.last_done;
        prog.last_done = prog.last_total = 0;
        mc_logf("MODS: publish: unit %.16s uploaded (%.1f MB in %u request(s))", plan->units[i],
                (double)st.bytes_sent / 1048576.0, st.requests);
    }

    /* Phase 2: finalize any remaining begun units whose blobs were 100% shared with Phase 1 units (6-way parallel). */
    complete_only = (size_t *)calloc(plan->n, sizeof *complete_only);
    if (!complete_only) return MODNET_E_NOMEM;
    for (i = 0; i < plan->n; i++) {
        if (plan->state[i] == MODCLAIM_MISSING && plan->unit_begun && plan->unit_begun[i] &&
            (!plan->unit_nmissing || plan->unit_nmissing[i] == 0))
            complete_only[ncomplete_only++] = i;
    }
    if (ncomplete_only > 0) {
        mc_complete_pool cpool;
        modnet_io cio = {0};
        HANDLE threads[MC_CLAIM_PAR_THREADS];
        DWORD started = 0, t;
        int ccode;
        if (outer_io) cio.cancel = outer_io->cancel;
        memset(&cpool, 0, sizeof cpool);
        cpool.plan = plan;
        cpool.indices = complete_only;
        cpool.n = ncomplete_only;
        cpool.signer = &signer;
        cpool.io = &cio;
        InitializeCriticalSection(&cpool.lock);
        for (t = 0; t < MC_CLAIM_PAR_THREADS && t < ncomplete_only; t++) {
            threads[started] = CreateThread(NULL, 0, mc_complete_worker, &cpool, 0, NULL);
            if (threads[started]) started++;
        }
        if (!started) (void)mc_complete_worker(&cpool);
        else WaitForMultipleObjects(started, threads, TRUE, INFINITE);
        for (t = 0; t < started; t++) CloseHandle(threads[t]);
        DeleteCriticalSection(&cpool.lock);
        ccode = cpool.err_code;
        if (ccode != MODNET_OK) {
            if (why) { free(*why); *why = cpool.err_why; cpool.err_why = NULL; }
            free(cpool.err_why);
            free(complete_only);
            return ccode;
        }
        free(cpool.err_why);
    }
    free(complete_only);
    return MODNET_OK;
}

/* 1 when every unit of `want` is in `have`. */
static int mc_covers(const char *const *have, size_t nhave, const char *const *want, size_t nwant)
{
    size_t i, k;
    for (i = 0; i < nwant; i++) {
        int found = 0;
        for (k = 0; k < nhave && !found; k++) found = !strcmp(have[k], want[i]);
        if (!found) return 0;
    }
    return 1;
}

/* `a` and then the units of `b` it lacks, each once (*out malloc'd, pointing into a and b). */
static size_t mc_union(const char *const *a, size_t na, const char *const *b, size_t nb, const char ***out)
{
    size_t i, n = 0;
    *out = (const char **)calloc(na + nb ? na + nb : 1, sizeof **out);
    if (!*out) return 0;
    for (i = 0; i < na; i++) if (!mc_covers(*out, n, &a[i], 1)) (*out)[n++] = a[i];
    for (i = 0; i < nb; i++) if (!mc_covers(*out, n, &b[i], 1)) (*out)[n++] = b[i];
    return n;
}

/* Pointers to a claim info's units. */
static const char **mc_info_list(const modnet_claim_info *info)
{
    const char **l = (const char **)calloc(info->nunits ? info->nunits : 1, sizeof *l);
    size_t i;
    for (i = 0; l && i < info->nunits; i++) l[i] = info->units[i];
    return l;
}

/* 1 when the store's claim names exactly `units` (by its units, else its digest). */
static int mc_info_same(const modnet_claim_info *info, const char *const *units, size_t n)
{
    char digest[MODNET_HASH_HEX + 1];
    return modnet_units_digest(units, n, digest) && !strcmp(digest, info->digest);
}

/* After a stale answer (409 with the stored rev): read the claim instead of rebasing blindly (defect 4). */
static int mc_read(const char *ref, const char *secret, const modnet_signer *signer, modnet_claim_info *info,
                   const modnet_io *io)
{
    modnet_result r;
    unsigned attempt = 0;
    int code;
    do code = modnet_map_claim_read(ref, secret, signer, info, io, &r);
    while (code != MODNET_OK && code != MODNET_E_NOT_FOUND && mc_wait(&r, code, attempt++, io));
    return code;
}

/* Claim `units` for `ref`. merge 0 (a publish happening now): the set replaces the stored one, which is older by
 * definition. merge 1 (a queued claim, a launch repair): when the store holds a different set at a rev newer than
 * `base` (the rev this computer knew when it queued the claim; another computer with the same key claimed since),
 * the claim names both sets, so neither revision's units lose protection. */
static int mc_claim(const char *ref, const char *const *units, size_t n, int merge, long long base,
                    char (**removed)[MODNET_HASH_HEX + 1], size_t *nremoved, const modnet_io *io, char **why)
{
    modnet_signer signer;
    modnet_result r;
    char secret[MODNET_HASH_HEX + 1], kid[17];
    long long rev, got = 0;
    int code, uploaded = 0;
    unsigned attempt = 0, stale = 0;
    char (*owned_buf)[MODNET_HASH_HEX + 1] = NULL;   /* value-copied hashes so info.units can be freed safely */
    const char **owned_ptrs = NULL;
    modnet_claim_info info;
    int pruned = 0;
    memset(&info, 0, sizeof info);
    if (removed) *removed = NULL;
    if (nremoved) *nremoved = 0;
    if (!mc_ref_ok(ref)) { mc_why(why, "the published item's id is not one Snapmap+ can use"); return MODNET_E_ARG; }
    if (!modclaim_signer(&signer, NULL, why) || !mc_secret(ref, secret, kid)) return MODNET_E_KEY;
    rev = mc_rev_of(ref) + 1;
    for (;;) {
        char (*gone)[MODNET_HASH_HEX + 1] = NULL;
        size_t ngone = 0;
        code = modnet_map_claim(ref, units, n, secret, rev, &signer, &got, &gone, &ngone, io, &r);
        if (code == MODNET_OK) {
            long long at = got > 0 ? got : rev;
            if (!mc_claim_store(ref, at, units, n, kid)) {
                /* the store holds it; the queue entry stays so a later start records it (fail closed, defect 9) */
                free(gone);
                mc_why(why, "%s", sh_mb_record_why() ? sh_mb_record_why() : modnet_code_text(MODNET_E_LOCAL));
                code = MODNET_E_LOCAL;
                break;
            }
            if (removed) *removed = gone; else free(gone);
            if (nremoved) *nremoved = ngone;
            mc_logf("MODS: publish: '%s' claims %zu unit(s) (rev %lld)", ref, n, at);
            break;
        }
        free(gone);
        if (code == MODNET_E_CONFLICT && got >= 0 && stale++ < 3) {
            /* stale: read what the store holds, and send again only when it differs */
            int rc;
            modnet_claim_info_free(&info);
            rc = mc_read(ref, secret, &signer, &info, io);
            if (rc == MODNET_OK && info.active && mc_info_same(&info, units, n)) {
                if (!mc_claim_store(ref, info.rev, units, n, kid)) {
                    mc_why(why, "%s", sh_mb_record_why() ? sh_mb_record_why() : modnet_code_text(MODNET_E_LOCAL));
                    code = MODNET_E_LOCAL;
                } else {
                    code = MODNET_OK;
                    mc_logf("MODS: publish: '%s' already claims these %zu unit(s) at the store (rev %lld)", ref, n,
                            info.rev);
                }
                break;
            }
            if (rc == MODNET_OK && merge && info.active && info.rev > base && !mc_info_same(&info, units, n)) {
                if (!info.has_units) {
                    /* the store's newer set is unknown: neither set may replace the other; the claim stays queued */
                    mc_why(why, "the mod store holds newer mod content for '%s' that it did not list", ref);
                    code = MODNET_E_CONFLICT;
                    break;
                }
                {
                    const char **theirs = mc_info_list(&info);
                    const char **u = NULL;
                    size_t nu = theirs ? mc_union(units, n, theirs, info.nunits, &u) : 0, k;
                    char (*nbuf)[MODNET_HASH_HEX + 1] = NULL;
                    const char **nptrs = NULL;
                    if (!theirs || !u) { free((void *)theirs); free((void *)u); code = MODNET_E_NOMEM; break; }
                    /* Copy every hash by value so later modnet_claim_info_free(&info) never leaves dangling pointers. */
                    nbuf = calloc(nu ? nu : 1, sizeof *nbuf);
                    nptrs = (const char **)calloc(nu ? nu : 1, sizeof *nptrs);
                    if (!nbuf || !nptrs) {
                        free(nbuf);
                        free((void *)nptrs);
                        free((void *)theirs);
                        free((void *)u);
                        code = MODNET_E_NOMEM;
                        break;
                    }
                    for (k = 0; k < nu; k++) {
                        strcpy_s(nbuf[k], MODNET_HASH_HEX + 1, u[k]);
                        nptrs[k] = nbuf[k];
                    }
                    free((void *)u);
                    free((void *)theirs);
                    free((void *)owned_ptrs);
                    free(owned_buf);
                    owned_buf = nbuf;
                    owned_ptrs = nptrs;
                    mc_logf("MODS: publish: '%s': the store holds a newer set (rev %lld); the claim names both (%zu unit(s))",
                            ref, info.rev, nu);
                    units = owned_ptrs;
                    n = nu;
                }
            }
            rev = (rc == MODNET_OK && info.rev >= got ? info.rev : got) + 1;
            continue;
        }
        if (code == MODNET_E_CONFLICT && got < 0 && !uploaded) {
            /* a unit the store lacks: send what this computer has, and leave out of the claim what is on no computer
             * and not in the store, since no claim of it could succeed and no later start could send it */
            modclaim_plan plan;
            uploaded = 1;
            if (modclaim_plan_units(units, n, &plan, io, why) == MODNET_OK) {
                int up = modclaim_upload(&plan, io, why);
                size_t i, k, left = 0;
                for (i = 0; i < plan.n; i++)
                    if (plan.state[i] == MODCLAIM_ABSENT || plan.state[i] == MODCLAIM_REMOVED) left++;
                if (up == MODNET_OK && left && !pruned) {
                    char (*nbuf)[MODNET_HASH_HEX + 1] = calloc(n ? n : 1, sizeof *nbuf);
                    const char **nptrs = (const char **)calloc(n ? n : 1, sizeof *nptrs);
                    size_t nkept = 0;
                    pruned = 1;
                    for (i = 0; nbuf && nptrs && i < n; i++) {
                        int gone2 = 0;
                        for (k = 0; k < plan.n && !gone2; k++)
                            gone2 = !strcmp(plan.units[k], units[i]) &&
                                    (plan.state[k] == MODCLAIM_ABSENT || plan.state[k] == MODCLAIM_REMOVED);
                        if (!gone2) {
                            strcpy_s(nbuf[nkept], MODNET_HASH_HEX + 1, units[i]);
                            nptrs[nkept] = nbuf[nkept];
                            nkept++;
                        }
                    }
                    if (!nbuf || !nptrs) {
                        free(nbuf);
                        free((void *)nptrs);
                        modclaim_plan_free(&plan);
                        code = MODNET_E_NOMEM;
                        break;
                    }
                    if (!nkept) {
                        /* Never send an empty "units":[] claim: it would wipe the item's claim or fail with 400. */
                        free(nbuf);
                        free((void *)nptrs);
                        modclaim_plan_free(&plan);
                        mc_logf("MODS: publish: '%s': none of its %zu unit(s) are on this computer or in the mod store; claim stopped",
                                ref, n);
                        mc_why(why, "none of the mod content of '%s' is on this computer or in the mod store", ref);
                        break;
                    }
                    free((void *)owned_ptrs);
                    free(owned_buf);
                    owned_buf = nbuf;
                    owned_ptrs = nptrs;
                    mc_logf("MODS: publish: '%s': %zu unit(s) are on no computer and not in the mod store; the "
                            "claim names the other %zu", ref, n - nkept, nkept);
                    units = owned_ptrs;
                    n = nkept;
                }
                modclaim_plan_free(&plan);
                if (up == MODNET_OK) continue;
            }
        }
        if (mc_wait(&r, code, attempt++, io)) continue;
        mc_why(why, "%s", r.message ? r.message : modnet_code_text(code));
        break;
    }
    free((void *)owned_ptrs);
    free(owned_buf);
    modnet_claim_info_free(&info);
    SecureZeroMemory(secret, sizeof secret);
    return code;
}

/* A claim of a published item landed: its queued entry is done, and the provisional claim that protected its units
 * while it was queued is released (queued as a release when the store cannot take it now). */
static void mc_settle(const char *item, const modnet_io *io)
{
    char pref[MODCLAIM_PROVISIONAL_CAP] = "";
    /* Serialize the check and drop with Unpublish. Its newer release must survive a late claim response. */
    mc_rec_lock();
    mpj *e = mc_entry(item);
    if (mpj_str_is(mpj_get(e, "do"), "claim")) {
        const mpj *prov = mpj_get(e, "provisional");
        if (prov && prov->type == MPJ_STR && mc_provisional(prov->text) && strlen(prov->text) < sizeof pref) {
            strcpy_s(pref, sizeof pref, prov->text);
            (void)modclaim_abandon_record(pref);
        }
        (void)mc_pending_drop(item);
    }
    mpj_free(e);
    mc_rec_unlock();
    if (pref[0]) {
        char *why = NULL;
        if (modclaim_release(pref, io, &why) != MODNET_OK)
            mc_logf("MODS: publish: the provisional claim of item '%s' stays queued for release: %s", item,
                    why ? why : "the store did not answer");
        free(why);
    }
}

int modclaim_claim(const char *ref, const char *const *units, size_t n, char (**removed)[MODNET_HASH_HEX + 1],
                   size_t *nremoved, const modnet_io *io, char **why)
{
    int code = mc_claim(ref, units, n, 0, 0, removed, nremoved, io, why);
    if (code == MODNET_OK && !mc_provisional(ref)) mc_settle(ref, io);
    return code;
}

/* Release the claim of `ref`. live 1: the item is gone now (an unpublish, a delete check, a provisional claim this
 * computer made): a stale answer is read and the release sent at the stored rev. live 0 (a queued release at a later
 * start): when the store's claim is active at a rev newer than `base`, it was claimed again after the release was
 * queued, and it is left alone. */
static int mc_release(const char *ref, int live, long long base, const modnet_io *io, char **why)
{
    modnet_signer signer;
    modnet_result r;
    modnet_claim_info info;
    char secret[MODNET_HASH_HEX + 1];
    long long rev, got = 0;
    int code;
    unsigned attempt = 0, stale = 0;
    if (!mc_ref_ok(ref)) return MODNET_OK;
    if (!modclaim_signer(&signer, NULL, why) || !mc_secret(ref, secret, NULL)) return MODNET_E_KEY;
    rev = mc_rev_of(ref) + 1;
    memset(&info, 0, sizeof info);
    for (;;) {
        code = modnet_map_release(ref, secret, rev, &signer, &got, io, &r);
        if (code == MODNET_OK || code == MODNET_E_NOT_FOUND) {
            mc_claim_forget(ref);
            (void)mc_pending_drop(ref);
            mc_logf("MODS: publish: the claim of '%s' is released%s", ref, code ? " (the store had none)" : "");
            code = MODNET_OK;
            break;
        }
        if (code == MODNET_E_CONFLICT && got >= 0 && stale++ < 3) {
            int rc;
            modnet_claim_info_free(&info);
            rc = mc_read(ref, secret, &signer, &info, io);
            if (rc == MODNET_E_NOT_FOUND || (rc == MODNET_OK && !info.active)) {
                mc_claim_forget(ref);
                (void)mc_pending_drop(ref);
                mc_logf("MODS: publish: the claim of '%s' was already released at the store", ref);
                code = MODNET_OK;
                break;
            }
            if (rc == MODNET_OK && !live && info.rev > base) {
                /* claimed again after this release was queued: the newer claim stands */
                (void)mc_pending_drop(ref);
                mc_logf("MODS: publish: '%s' was claimed again (rev %lld) after its release was queued; it is kept", ref,
                        info.rev);
                code = MODNET_OK;
                break;
            }
            rev = (rc == MODNET_OK && info.rev >= got ? info.rev : got) + 1;
            continue;
        }
        if (mc_wait(&r, code, attempt++, io)) continue;
        mc_why(why, "%s", r.message ? r.message : modnet_code_text(code));
        break;
    }
    modnet_claim_info_free(&info);
    SecureZeroMemory(secret, sizeof secret);
    return code;
}

int modclaim_release(const char *ref, const modnet_io *io, char **why)
{
    return mc_release(ref, 1, 0, io, why);
}

/* ---- Claim First: the provisional claim of a publish in flight ---- */

int modclaim_provisional_ref(char out[MODCLAIM_PROVISIONAL_CAP])
{
    unsigned char r[16];
    size_t i, o;
    out[0] = 0;
    if (!BCRYPT_SUCCESS(BCryptGenRandom(NULL, r, (ULONG)sizeof r, BCRYPT_USE_SYSTEM_PREFERRED_RNG))) return 0;
    o = (size_t)_snprintf_s(out, MODCLAIM_PROVISIONAL_CAP, _TRUNCATE, "%s", MODCLAIM_PROVISIONAL_PREFIX);
    for (i = 0; i < sizeof r; i++) o += (size_t)_snprintf_s(out + o, MODCLAIM_PROVISIONAL_CAP - o, _TRUNCATE, "%02x", r[i]);
    SecureZeroMemory(r, sizeof r);
    return 1;
}

/* An id kept in a provisional entry: a plain token (the engine's ids are), else "". */
static const char *mc_id_or_empty(const char *s)
{
    return s && s[0] && mc_ref_ok(s) && strlen(s) < MODCLAIM_ID_CAP ? s : "";
}

typedef struct mc_protect_args { const char *const *units; size_t n; const modclaim_map *map; long long now; } mc_protect_args;

static int mc_protect_fn(mpj **e, void *context)
{
    mc_protect_args *a = (mc_protect_args *)context;
    mpj *n = mpj_new(MPJ_OBJ);
    int ok = n && mpj_set(n, "do", mpj_new_str("provisional")) && mpj_set(n, "units", mc_units_json(a->units, a->n)) &&
             mpj_set(n, "cloud", mpj_new_str(mc_id_or_empty(a->map ? a->map->cloud : NULL))) &&
             mpj_set(n, "local", mpj_new_str(mc_id_or_empty(a->map ? a->map->local : NULL))) &&
             mpj_set(n, "account", mc_text_json(a->map && a->map->account ? a->map->account : "")) &&
             mpj_set(n, "created", mpj_new_int(a->now));
    if (!ok) { mpj_free(n); return -1; }
    mpj_free(*e);
    *e = n;
    return 1;
}

int modclaim_protect(const char *ref, const char *const *units, size_t n, const modclaim_map *map,
                     char (**removed)[MODNET_HASH_HEX + 1], size_t *nremoved, const modnet_io *io, char **why)
{
    mc_protect_args a;
    int code;
    if (removed) *removed = NULL;
    if (nremoved) *nremoved = 0;
    if (!mc_provisional(ref) || !mc_ref_ok(ref) || !n) return MODNET_E_ARG;
    a.units = units;
    a.n = n;
    a.map = map;
    a.now = g_now();
    /* Written before the store is asked, so a crash between the two leaves the entry for the next start; nothing goes
     * on when it cannot be written (defect 9). */
    if (!mc_entry_edit(ref, mc_protect_fn, &a)) {
        mc_why(why, "%s", sh_mb_record_why() ? sh_mb_record_why() : modnet_code_text(MODNET_E_LOCAL));
        mc_logf("MODS: publish: the provisional claim %s could not be recorded; the publish stops", ref);
        return MODNET_E_LOCAL;
    }
    code = mc_claim(ref, units, n, 0, 0, removed, nremoved, io, why);
    if (code == MODNET_OK) {
        mc_logf("MODS: publish: provisional claim %.16s... protects %zu unit(s) before the publish starts", ref, n);
        return MODNET_OK;
    }
    /* Not acknowledged: the store may still have taken it (an answer lost on the way); its release is recorded so a
     * later start sends it if this one cannot. */
    {
        char *rwhy = NULL;
        if (!mc_entry_edit(ref, mc_to_release_fn, NULL))
            mc_logf("MODS: publish: the release of provisional claim %.16s... could not be recorded", ref);
        else if (mc_release(ref, 1, 0, io, &rwhy) != MODNET_OK)
            mc_logf("MODS: publish: the release of provisional claim %.16s... is queued: %s", ref,
                    rwhy ? rwhy : "the store did not answer");
        free(rwhy);
    }
    return code;
}

typedef struct mc_promote_args { const char *item; const char *const *units; size_t n; const char *prov; long long base, now; } mc_promote_args;

static int mc_promote_item_fn(mpj **e, void *context)
{
    mc_promote_args *a = (mc_promote_args *)context;
    mpj *n = mpj_new(MPJ_OBJ);
    int ok = n && mpj_set(n, "do", mpj_new_str("claim")) && mpj_set(n, "units", mc_units_json(a->units, a->n)) &&
             mpj_set(n, "base", mpj_new_int(a->base)) && mpj_set(n, "at", mpj_new_int(a->now)) &&
             (!a->prov || mpj_set(n, "provisional", mpj_new_str(a->prov)));
    if (!ok) { mpj_free(n); return -1; }
    mpj_free(*e);
    *e = n;
    return 1;
}

static int mc_promote_prov_fn(mpj **e, void *context)
{
    mc_promote_args *a = (mc_promote_args *)context;
    if (!*e) return 0;   /* released already: nothing to link */
    if (!mpj_set(*e, "item", mpj_new_str(a->item))) return -1;
    return 1;
}

int modclaim_promote(const char *provisional, const char *item, const char *const *units, size_t n)
{
    mc_promote_args a;
    if (!mc_ref_ok(item) || mc_provisional(item) || (provisional && !mc_provisional(provisional))) return 0;
    a.item = item;
    a.units = units;
    a.n = n;
    a.prov = provisional;
    a.base = mc_rev_of(item);
    a.now = g_now();
    /* the item's claim first, naming the provisional claim; then the provisional entry names the item */
    if (!mc_entry_edit(item, mc_promote_item_fn, &a)) {
        mc_logf("MODS: publish: the claim of item '%s' could not be recorded on this computer; its provisional claim "
                "keeps protecting its units", item);
        return 0;
    }
    if (provisional && !mc_entry_edit(provisional, mc_promote_prov_fn, &a))
        mc_logf("MODS: publish: provisional claim %.16s... could not be linked to item '%s'", provisional, item);
    return 1;
}

int modclaim_abandon_record(const char *provisional)
{
    if (!mc_provisional(provisional) || !mc_ref_ok(provisional)) return 0;
    return mc_entry_edit(provisional, mc_to_release_fn, NULL);
}

int modclaim_abandon(const char *provisional, const modnet_io *io, char **why)
{
    mpj *e;
    if (!mc_provisional(provisional) || !mc_ref_ok(provisional)) return MODNET_E_ARG;
    if (!(e = mc_entry(provisional))) return MODNET_OK;
    mpj_free(e);
    if (!modclaim_abandon_record(provisional)) {
        mc_why(why, "%s", sh_mb_record_why() ? sh_mb_record_why() : modnet_code_text(MODNET_E_LOCAL));
        return MODNET_E_LOCAL;   /* the entry stays a provisional claim: the next start reconciles it */
    }
    return mc_release(provisional, 1, 0, io, why);
}

static int mc_set_cloud_fn(mpj **e, void *context)
{
    const char *cloud = (const char *)context;
    if (!*e || !mpj_str_is(mpj_get(*e, "do"), "provisional")) return 0;
    if (mpj_str_is(mpj_get(*e, "cloud"), cloud)) return 0;
    if (!mpj_set(*e, "cloud", mpj_new_str(cloud))) return -1;
    return 1;
}

int modclaim_provisional_set_cloud(const char *provisional, const char *cloud)
{
    if (!mc_provisional(provisional) || !mc_ref_ok(provisional) || !mc_id_or_empty(cloud)[0]) return 0;
    return mc_entry_edit(provisional, mc_set_cloud_fn, (void *)cloud);
}

int modclaim_provisional_units(const char *provisional, char (**out)[MODNET_HASH_HEX + 1], size_t *n)
{
    mpj *e = mc_entry(provisional);
    const mpj *u = e ? mpj_get(e, "units") : NULL;
    int k;
    *out = NULL;
    *n = 0;
    if (!e || !mpj_str_is(mpj_get(e, "do"), "provisional") || !u || u->type != MPJ_ARR) { mpj_free(e); return 0; }
    if (u->n && !(*out = calloc((size_t)u->n, sizeof **out))) { mpj_free(e); return 0; }
    for (k = 0; k < u->n; k++)
        if (u->items[k] && u->items[k]->type == MPJ_STR && modnet_valid_hash(u->items[k]->text))
            strcpy_s((*out)[(*n)++], MODNET_HASH_HEX + 1, u->items[k]->text);
    mpj_free(e);
    return 1;
}

static void mc_copy_text(char *out, size_t cap, const mpj *v)
{
    out[0] = 0;
    if (v && v->type == MPJ_STR && v->text && strlen(v->text) < cap) strcpy_s(out, cap, v->text);
}

size_t modclaim_provisionals(modclaim_provisional **out)
{
    mpj *p = mc_section(MODCLAIM_PENDING_SECTION);
    size_t n = 0;
    int i;
    *out = NULL;
    if (p && p->n) *out = (modclaim_provisional *)calloc((size_t)p->n, sizeof **out);
    for (i = 0; *out && i < p->n; i++) {
        const mpj *e = p->items[i];
        modclaim_provisional *v = &(*out)[n];
        if (!mc_provisional(p->keys[i]) || !mpj_str_is(mpj_get(e, "do"), "provisional") || strlen(p->keys[i]) >= sizeof v->ref)
            continue;
        strcpy_s(v->ref, sizeof v->ref, p->keys[i]);
        mc_copy_text(v->cloud, sizeof v->cloud, mpj_get(e, "cloud"));
        mc_copy_text(v->local, sizeof v->local, mpj_get(e, "local"));
        mc_copy_text(v->account, sizeof v->account, mpj_get(e, "account"));
        mc_copy_text(v->item, sizeof v->item, mpj_get(e, "item"));
        v->created = mc_int_of(e, "created");
        v->claimed = mc_int_of(e, "claimed") != 0;
        n++;
    }
    mpj_free(p);
    if (!n) { free(*out); *out = NULL; }
    return n;
}

int modclaim_provisional_find(const char *cloud, const char *local, char out[MODCLAIM_PROVISIONAL_CAP])
{
    modclaim_provisional *v = NULL;
    size_t n = modclaim_provisionals(&v), i;
    long long best = -1;
    out[0] = 0;
    for (i = 0; i < n; i++) {
        int same = (cloud && cloud[0] && !strcmp(v[i].cloud, cloud)) || (local && local[0] && !strcmp(v[i].local, local));
        if (!same || v[i].item[0] || !v[i].claimed || v[i].created < best) continue;
        best = v[i].created;
        strcpy_s(out, MODCLAIM_PROVISIONAL_CAP, v[i].ref);
    }
    free(v);
    return out[0] != 0;
}

/* The units of an mpj entry as pointers into it (*out malloc'd). */
static size_t mc_units_of(const mpj *e, const char ***out)
{
    const mpj *u = e ? mpj_get(e, "units") : NULL;
    size_t n = 0;
    int k;
    *out = NULL;
    if (!u || u->type != MPJ_ARR || !u->n || !(*out = (const char **)calloc((size_t)u->n, sizeof **out))) return 0;
    for (k = 0; k < u->n; k++)
        if (u->items[k] && u->items[k]->type == MPJ_STR && modnet_valid_hash(u->items[k]->text)) (*out)[n++] = u->items[k]->text;
    return n;
}

int modclaim_reconcile(const char *provisional, const char *const *items, size_t nitems, int complete, long long now,
                       const modnet_io *io, modclaim_reconcile_stats *out, char **why)
{
    modclaim_reconcile_stats st;
    mpj *e, *claims;
    const char **punits = NULL;
    size_t np, i;
    int code = MODNET_OK, stop = 0;
    long long created;
    modnet_signer signer;
    memset(&st, 0, sizeof st);
    if (out) *out = st;
    if (!mc_provisional(provisional)) return MODNET_E_ARG;
    if (modclaim_active(provisional)) {
        if (out) out->held = 1;
        return MODNET_OK;
    }
    e = mc_entry(provisional);
    if (!e || !mpj_str_is(mpj_get(e, "do"), "provisional")) { mpj_free(e); return MODNET_OK; }   /* settled meanwhile */
    np = mc_units_of(e, &punits);
    created = mc_int_of(e, "created");
    if (!modclaim_signer(&signer, NULL, why)) { free((void *)punits); mpj_free(e); return MODNET_E_KEY; }
    {
        const mpj *pitem = mpj_get(e, "item");
        const char *promoted = pitem && pitem->type == MPJ_STR && mc_ref_ok(pitem->text) ? pitem->text : NULL;
        int promoted_seen = 0;
        claims = mc_section(MODCLAIM_CLAIMS_SECTION);
        for (i = 0; i < nitems && !stop; i++) {
            const char *item = items[i];
            const mpj *rec;
            const char **have = NULL;
            size_t nhave;
            mpj *queued;
            char secret[MODNET_HASH_HEX + 1], kid[17];
            modnet_claim_info info;
            int rc;
            if (!mc_ref_ok(item) || mc_provisional(item)) continue;
            /* A promoted provisional belongs only to its promoted item: never attach its units to other items. */
            if (promoted && strcmp(item, promoted)) continue;
            if (promoted) promoted_seen = 1;
            st.listed++;
            /* this computer's record already covers the publish's units, and no release of it is queued */
            rec = claims ? mpj_get(claims, item) : NULL;
            nhave = rec ? mc_units_of(rec, &have) : 0;
            queued = mc_entry(item);
            if (rec && !queued && mc_covers(have, nhave, punits, np)) { free((void *)have); st.accounted++; continue; }
            if (queued) {
                /* a queued claim or release of this item: the queue settles it first; until then the item counts as
                 * unaccounted and the provisional claim keeps protecting the units */
                mpj_free(queued);
                free((void *)have);
                st.unaccounted++;
                continue;
            }
            /* ask the store what it holds for this item under this computer's key */
            memset(&info, 0, sizeof info);
            if (!mc_secret(item, secret, kid)) { free((void *)have); code = MODNET_E_KEY; break; }
            rc = mc_read(item, secret, &signer, &info, io);
            SecureZeroMemory(secret, sizeof secret);
            if (rc != MODNET_OK && rc != MODNET_E_NOT_FOUND) {
                /* no answer: nothing is judged on missing evidence */
                free((void *)have);
                st.unaccounted++;
                code = rc;
                stop = modnet_unreachable(rc);
                continue;
            }
            if (rc == MODNET_OK && info.active && info.has_units) {
                const char **theirs = mc_info_list(&info);
                int covers = theirs && mc_covers(theirs, info.nunits, punits, np);
                if (covers) {
                    /* the store's claim covers the publish: this computer records it (it had lost or never had it) */
                    if (mc_claim_store(item, info.rev, theirs, info.nunits, kid)) st.accounted++;
                    else st.unaccounted++;
                    free((void *)theirs);
                    free((void *)have);
                    modnet_claim_info_free(&info);
                    continue;
                }
                free((void *)theirs);
            } else if (rc == MODNET_OK && info.active && mc_info_same(&info, punits, np)) {
                st.accounted++;
                free((void *)have);
                modnet_claim_info_free(&info);
                continue;
            } else if (rc == MODNET_OK && info.active && !info.has_units && !rec) {
                /* an active claim of another set the store did not name: claiming would replace it; kept as it is */
                st.unaccounted++;
                free((void *)have);
                modnet_claim_info_free(&info);
                continue;
            }
            /* an own item no claim covers (released, never claimed, or naming other units): claim it with the publish's
             * units and whatever its claim already names, so nothing it pins is left unprotected */
            {
                const char **theirs = rc == MODNET_OK && info.active && info.has_units ? mc_info_list(&info) : NULL;
                const char **u1 = NULL, **u2 = NULL;
                size_t n1 = mc_union(punits, np, have, nhave, &u1), n2 = 0;
                char *cwhy = NULL;
                int cc;
                if (u1 && theirs) n2 = mc_union(u1, n1, theirs, info.nunits, &u2);
                cc = u1 ? mc_claim(item, u2 ? u2 : u1, u2 ? n2 : n1, 1, rc == MODNET_OK ? info.rev : 0, NULL, NULL, io, &cwhy)
                        : MODNET_E_NOMEM;
                if (cc == MODNET_OK) {
                    st.claimed++;
                    st.accounted++;
                    mc_logf("MODS: launch: published item '%s' had no claim covering its units; it claims them now", item);
                } else {
                    st.unaccounted++;
                    mc_logf("MODS: launch: published item '%s' could not be claimed: %s", item,
                            cwhy ? cwhy : modnet_code_text(cc));
                    if (modnet_unreachable(cc)) { code = cc; stop = 1; }
                }
                free(cwhy);
                free((void *)u1);
                free((void *)u2);
                free((void *)theirs);
            }
            free((void *)have);
            modnet_claim_info_free(&info);
        }
        if (promoted && !promoted_seen) {
            mpj *q = mc_entry(promoted);
            if (q) {
                mpj_free(q);
                st.unaccounted++;
            }
        }
    }
    mpj_free(claims);
    /* L1: released only on a complete listing with nothing unaccounted, past the margin */
    if (!stop && complete && !st.unaccounted && now - created >= MODCLAIM_MARGIN_SECONDS) {
        char *rwhy = NULL;
        if (mc_entry_edit(provisional, mc_to_release_fn, NULL) && mc_release(provisional, 1, 0, io, &rwhy) == MODNET_OK)
            st.released = 1;
        else mc_logf("MODS: launch: the release of provisional claim %.16s... is queued: %s", provisional,
                     rwhy ? rwhy : "the record or the store did not take it");
        free(rwhy);
    } else {
        st.held = 1;
        mc_logf("MODS: launch: provisional claim %.16s... kept (%s; %u listed item(s), %u unaccounted, %lld minute(s) old)",
                provisional, !complete ? "the listing was not complete" : st.unaccounted ? "an item is unaccounted"
                : stop ? "the store did not answer" : "younger than the margin", st.listed, st.unaccounted,
                (now - created) / 60);
    }
    free((void *)punits);
    mpj_free(e);
    if (out) *out = st;
    return code;
}

/* Copies of a section's keys (each malloc'd), so the loop reads every entry fresh. */
static size_t mc_keys(const char *section, char ***out)
{
    mpj *m = mc_section(section);
    size_t n = 0;
    int i;
    *out = m && m->n ? (char **)calloc((size_t)m->n, sizeof **out) : NULL;
    for (i = 0; *out && i < m->n; i++) if (((*out)[n] = sh_text(m->keys[i])) != NULL) n++;
    mpj_free(m);
    return n;
}

static void mc_keys_free(char **k, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) free(k[i]);
    free(k);
}

/* One queued claim at a start: its units uploaded first when the store lost them. */
static int mc_launch_claim(const char *ref, const mpj *e, const modnet_io *io, modclaim_launch_stats *st, char **why)
{
    const char **units = NULL;
    size_t n = mc_units_of(e, &units);
    modclaim_plan plan;
    int code = modclaim_plan_units(units, n, &plan, io, why);
    if (code == MODNET_OK && plan.missing) { code = modclaim_upload(&plan, io, why); st->uploaded += (unsigned)plan.missing; }
    modclaim_plan_free(&plan);
    if (code == MODNET_OK) code = mc_claim(ref, units, n, 1, mc_int_of(e, "base"), NULL, NULL, io, why);
    if (code == MODNET_OK) mc_settle(ref, io);
    else (void)modclaim_queue_failed(ref, units, n, code);   /* the failure recorded: transient again next start, else in a day */
    free((void *)units);
    return code;
}

int modclaim_launch(const modnet_io *io, modclaim_launch_stats *out)
{
    char **keys = NULL;
    size_t nkeys, i;
    long long now = g_now();
    modclaim_launch_stats st;
    memset(&st, 0, sizeof st);
    /* The queue: claims (their units uploaded first), releases, and provisional claims. Each entry is read again as
     * it is now before it is acted on (another thread or process may have settled it), never from a snapshot. */
    nkeys = mc_keys(MODCLAIM_PENDING_SECTION, &keys);
    for (i = 0; i < nkeys; i++) {
        const char *ref = keys[i];
        mpj *e = mc_entry(ref);
        char *why = NULL;
        int code = MODNET_OK;
        if (!e) continue;
        if (modclaim_active(ref)) { mpj_free(e); continue; }
        if (mpj_str_is(mpj_get(e, "do"), "provisional")) {
            const mpj *item = mpj_get(e, "item");
            if (!mc_int_of(e, "claimed")) {
                /* recorded, never acknowledged: the game only publishes after the acknowledgement is recorded, so
                 * no item can name these units through it; the store may still hold it (an answer lost) */
                st.retried++;
                if (modclaim_abandon_record(ref) && (code = mc_release(ref, 1, 0, io, &why)) == MODNET_OK) {
                    st.settled++;
                    st.released++;
                } else mc_logf("MODS: launch: unacknowledged provisional claim %.16s... stays queued for release: %s", ref,
                               why ? why : "the record or the store did not take it");
            } else if (item && item->type == MPJ_STR && mc_ref_ok(item->text)) {
                /* promoted: released once the item's claim has landed (it is in the claims record and no longer
                 * queued); while the item still has a queued entry, wait for the queue instead of reconciling */
                mpj *q = mc_entry(item->text), *c = mc_section(MODCLAIM_CLAIMS_SECTION);
                int has_queued = q != NULL;
                int landed = !has_queued && c && mpj_get(c, item->text);
                mpj_free(q);
                mpj_free(c);
                if (landed) {
                    st.retried++;
                    code = modclaim_release(ref, io, &why);
                    if (code == MODNET_OK) { st.settled++; st.released++; }
                    else mc_logf("MODS: launch: provisional claim %.16s... stays: %s", ref, why ? why : modnet_code_text(code));
                } else if (!has_queued) st.provisional++;
            } else st.provisional++;   /* to reconcile against the owner's published maps (modpublish.c) */
            free(why);
            mpj_free(e);
            continue;
        }
        if (mc_int_of(e, "retry_at") > now) {
            st.deferred++;
            mc_logf("MODS: launch: the queued %s of '%s' was refused (%s); it is asked again in %lld hour(s)",
                    mpj_str_is(mpj_get(e, "do"), "release") ? "release" : "claim", ref,
                    modnet_code_text((int)mc_int_of(e, "error")), (mc_int_of(e, "retry_at") - now + 3599) / 3600);
            mpj_free(e);
            continue;
        }
        st.retried++;
        if (mpj_str_is(mpj_get(e, "do"), "release")) {
            code = mc_release(ref, mc_provisional(ref), mc_int_of(e, "base"), io, &why);
            if (code != MODNET_OK && !mc_provisional(ref)) (void)modclaim_queue_failed(ref, NULL, 0, code);
            if (code == MODNET_OK && mc_provisional(ref)) st.released++;
        } else code = mc_launch_claim(ref, e, io, &st, &why);
        if (code == MODNET_OK) st.settled++;
        else {
            if (code == MODNET_E_QUOTA) st.quota++;
            mc_logf("MODS: launch: the queued work of '%s' stays queued: %s", ref, why ? why : modnet_code_text(code));
        }
        free(why);
        mpj_free(e);
    }
    mc_keys_free(keys, nkeys);
    /* Repair: a claim whose units the store lost gets them back from this computer, and is made again. */
    nkeys = mc_keys(MODCLAIM_CLAIMS_SECTION, &keys);
    for (i = 0; i < nkeys; i++) {
        const char *ref = keys[i], **units = NULL;
        char *why = NULL;
        mpj *c = mc_section(MODCLAIM_CLAIMS_SECTION), *q = mc_entry(ref);
        const mpj *rec = c ? mpj_get(c, ref) : NULL;
        size_t n = rec && !q ? mc_units_of(rec, &units) : 0;   /* a queued release or claim of it wins */
        modclaim_plan plan;
        if (n && modclaim_plan_units(units, n, &plan, io, &why) == MODNET_OK) {
            if (plan.absent)
                mc_logf("MODS: launch: item '%s' needs %zu unit(s) no longer on this computer. Its claim was left alone.",
                        ref, plan.absent);
            else if (plan.missing && modclaim_upload(&plan, io, &why) == MODNET_OK &&
                mc_claim(ref, units, n, 1, mc_int_of(rec, "rev"), NULL, NULL, io, &why) == MODNET_OK) {
                st.repaired++;
                st.uploaded += (unsigned)plan.missing;
                mc_logf("MODS: launch: item '%s' had lost %zu unit(s) at the store; they were sent again", ref, plan.missing);
            }
            modclaim_plan_free(&plan);
        } else if (n) modclaim_plan_free(&plan);
        free((void *)units);
        free(why);
        mpj_free(q);
        mpj_free(c);
    }
    mc_keys_free(keys, nkeys);
    {
        mpj *p = mc_section(MODCLAIM_PENDING_SECTION);
        st.left = p ? p->n : 0;
        mpj_free(p);
    }
    if (out) *out = st;
    return MODNET_OK;
}


void modclaim_set_account_name(const char *name)
{
    char *folder = NULL;
    int changed;
    AcquireSRWLockExclusive(&g_lock);
    changed = !g_name || strcmp(g_name, name ? name : "");
    if (changed) {
        free(g_name);
        g_name = sh_text(name ? name : "");
        if (g_key) {
            (void)sh_key_set_name(g_key, g_name && g_name[0] ? g_name : NULL);
            folder = mc_key_folder();
            if (folder && !sh_key_save(g_key, folder, NULL)) mc_logf("MODS: publish: the key's account name could not be kept");
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
    free(folder);
    if (changed) mc_logf("MODS: publish: the signed-in account name is %s", name && name[0] ? "read" : "empty (signed out)");
}

/* 1 when this computer has a publishing key (none is made here). */
static int mc_key_exists(char id[17])
{
    char *folder;
    int had = 0;
    id[0] = 0;
    if (modclaim_signer_loaded(id)) return 1;
    AcquireSRWLockShared(&g_lock);
    folder = mc_key_folder();
    ReleaseSRWLockShared(&g_lock);
    had = mc_folder_has_key(folder, 0);
    free(folder);
    if (had && modclaim_signer(NULL, NULL, NULL)) (void)modclaim_signer_loaded(id);
    return had;
}

int modclaim_signer_loaded(char id[17])
{
    int ok;
    AcquireSRWLockShared(&g_lock);
    ok = g_key != NULL;
    if (ok && id) sh_key_claim_id(g_key, id);
    ReleaseSRWLockShared(&g_lock);
    return ok;
}

void modclaim_key_offer(int pending)
{
    mpj *m;
    AcquireSRWLockExclusive(&g_lock);
    m = mc_section(MC_KEY_SECTION);
    if (m && mpj_set(m, "offer", mpj_new_str(pending ? "pending" : "done")))
        (void)mc_section_save(MC_KEY_SECTION, m);
    mpj_free(m);
    ReleaseSRWLockExclusive(&g_lock);
}

int modclaim_key_offer_pending(void)
{
    mpj *m;
    const mpj *o;
    int pending;
    AcquireSRWLockShared(&g_lock);
    m = mc_section(MC_KEY_SECTION);
    ReleaseSRWLockShared(&g_lock);
    o = m ? mpj_get(m, "offer") : NULL;
    pending = o && o->type == MPJ_STR && !strcmp(o->text, "pending");
    mpj_free(m);
    return pending;
}

char *modclaim_key_status_json(void)
{
    char id[17];
    int exists = mc_key_exists(id);
    return sh_textf("{\"exists\":%s,\"id\":\"%s\",\"offer\":%s}", exists ? "true" : "false", exists ? id : "",
                    exists && modclaim_key_offer_pending() ? "true" : "false");
}

int modclaim_key_backup(const char *path, const char *passphrase, char **why)
{
    char id[17];
    int ok;
    if (why) *why = NULL;
    if (!mc_key_exists(id)) {
        mc_why(why, "%s", "You have no publishing key yet. Snapmap+ makes one the first time you publish a map with mods.");
        return 0;
    }
    AcquireSRWLockShared(&g_lock);
    ok = g_key && sh_key_backup(g_key, passphrase, path, why);
    ReleaseSRWLockShared(&g_lock);
    if (ok) {
        modclaim_key_offer(0);
        mc_logf("MODS: publish: the publishing key %s was backed up", id);
    }
    return ok;
}

int modclaim_key_restore(const char *path, const char *passphrase, char **why)
{
    sh_key *k = NULL;
    char *folder = NULL;
    char id[17];
    int r;
    if (why) *why = NULL;
    r = sh_key_restore(path, passphrase, &k, why);
    if (r != SH_KEY_RESTORE_OK) return r;
    AcquireSRWLockExclusive(&g_lock);
    folder = mc_key_folder();
    if (g_name) (void)sh_key_set_name(k, g_name[0] ? g_name : NULL);
    if (!folder || !sh_key_make_active(k, folder, why)) r = SH_KEY_RESTORE_DAMAGED;
    else mc_keys_drop();   /* the former key stays on file as an inactive key: its claims keep their secrets */
    ReleaseSRWLockExclusive(&g_lock);
    sh_key_claim_id(k, id);
    sh_key_free(k);
    free(folder);
    if (r == SH_KEY_RESTORE_OK) {
        modclaim_key_offer(0);
        /* Mark the Workshop link state for recheck so the next sync probes whether the restored key is linked. */
        {
            const char *root = mc_root();
            if (root) {
                char *json = NULL;
                int linked = 0;
                sh_mb_record_lock(root);
                if (sh_mb_record_get(root, "workshop", &json) > 0 && json) {
                    mpj *wm = mpj_parse(json, strlen(json));
                    const mpj *lv = wm && wm->type == MPJ_OBJ ? mpj_get(wm, "linked") : NULL;
                    linked = lv && lv->type == MPJ_BOOL && lv->b;
                    mpj_free(wm);
                }
                free(json);
                (void)sh_mb_record_put(root, "workshop",
                                       linked ? "{\"linked\":true,\"recheck\":true}" : "{\"linked\":false,\"recheck\":true}");
                sh_mb_record_unlock();
            }
        }
        mc_logf("MODS: publish: the publishing key %s was restored from a backup and is the active key", id);
    } else if (why && !*why) mc_why(why, "%s", "The restored key could not be kept on this computer.");
    return r;
}

int modclaim_secret_for(const char *ref, char out[MODNET_HASH_HEX + 1], char key_id[17])
{
    if (!modclaim_signer(NULL, NULL, NULL)) return 0;
    return mc_secret(ref, out, key_id);
}

/* A JSON string of `s` with its quotes (malloc'd). */
static char *mc_jstr(const char *s)
{
    size_t n = s ? strlen(s) : 0, i, o = 0;
    char *out = (char *)malloc(n * 6 + 3);
    if (!out) return NULL;
    out[o++] = '"';
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') { out[o++] = '\\'; out[o++] = (char)c; }
        else if (c < 0x20) o += (size_t)_snprintf_s(out + o, 7, _TRUNCATE, "\\u%04x", c);
        else out[o++] = (char)c;
    }
    out[o++] = '"';
    out[o] = 0;
    return out;
}

static char *mc_key_answer(int ok, const char *message)
{
    char *st = modclaim_key_status_json(), *msg = mc_jstr(message ? message : ""), *out;
    out = st && msg ? sh_textf("{\"ok\":%s,\"message\":%s,\"key\":%s}", ok ? "true" : "false", msg, st) : NULL;
    free(st);
    free(msg);
    return out;
}

char *modclaim_key_action(const char *arg)
{
    const char *a = arg ? arg : "", *t1 = strchr(a, '\t'), *t2 = t1 ? strchr(t1 + 1, '\t') : NULL;
    char *why = NULL, *path = NULL, *out;
    int ok;
    if (!strcmp(a, "status")) return mc_key_answer(1, "");
    if (!strcmp(a, "later")) { modclaim_key_offer(0); return mc_key_answer(1, ""); }
    if (!t1 || !t2 || !(path = sh_textn(t1 + 1, (size_t)(t2 - t1 - 1)))) return mc_key_answer(0, "Snapmap+ did not understand that request.");
    if (!strncmp(a, "backup\t", 7)) {
        ok = modclaim_key_backup(path, t2 + 1, &why);
        if (ok) {
            const char *leaf = strrchr(path, '\\');
            char *line = sh_textf("Your publishing key is saved in %s. Keep that file and its passphrase somewhere safe: "
                                  "together they bring your key back on any computer.", leaf ? leaf + 1 : path);
            out = mc_key_answer(1, line ? line : "");
            free(line);
        } else out = mc_key_answer(0, why ? why : "The backup was not written.");
    } else if (!strncmp(a, "restore\t", 8)) {
        ok = modclaim_key_restore(path, t2 + 1, &why) == SH_KEY_RESTORE_OK;
        out = mc_key_answer(ok, ok ? "Snapmap+ now publishes with the key from this backup. Your earlier key stays on "
                                     "this computer, so the maps it published can still be republished and unpublished."
                                   : why ? why : "This file is not a Snapmap+ publishing key backup.");
    } else out = mc_key_answer(0, "Snapmap+ did not understand that request.");
    free(why);
    free(path);
    return out;
}
