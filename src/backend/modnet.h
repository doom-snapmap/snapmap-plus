/* The backend's HTTP client for the mod store: units, their blobs and map claims using pooled WinHTTP sessions.
 * Every call blocks, so the engine's main thread must never call these; the caller picks the thread. */
#ifndef SNAPMAP_PLUS_MODNET_H
#define SNAPMAP_PLUS_MODNET_H

#include <stddef.h>

/* Transport: HTTPS only (TLS 1.2 or newer), plain http only for a loopback host; the system proxy, no redirects, bodies
 * never logged. The store is untrusted: the content cache (modcache.h) checks every manifest and blob against the
 * hash a map names before anything serves. */
#define MODNET_HASH_HEX       64
#define MODNET_DEFAULT_STORE  "https://api.snapmapplus.com"
#define MODNET_ARCHIVE_TYPE   "application/zip"
/* The HTTP ref is text without control characters. The local claim record has its own size limit. */
#define MODNET_REF_RULE       "the ref must be text without control characters"

/* Result codes. 0 is success; every failure is negative. */
enum {
    MODNET_OK            =   0,
    MODNET_E_ARG         =  -1,   /* a bad argument (hash spelling, ref, size) */
    MODNET_E_NOMEM       =  -2,
    MODNET_E_CONFIG      =  -3,   /* the store URL is unusable */
    MODNET_E_NET         =  -4,   /* resolve, connect, TLS, send or receive failed */
    MODNET_E_TIMEOUT     =  -5,
    MODNET_E_CANCELLED   =  -6,
    MODNET_E_HTTP        =  -7,   /* a status this client does not expect */
    MODNET_E_PROTOCOL    =  -8,   /* a malformed or inconsistent response */
    MODNET_E_HASH        =  -9,   /* an archive did not match the build it was fetched for */
    MODNET_E_TOO_LARGE   = -10,   /* over a cap (local check or 413) */
    MODNET_E_NOT_FOUND   = -11,   /* 404 */
    MODNET_E_FORBIDDEN   = -12,   /* 403: wrong claim secret (a 403 {"error":"quota"} is MODNET_E_QUOTA) */
    MODNET_E_CONFLICT    = -13,   /* 409: a claim names a build the store does not hold */
    MODNET_E_REFUSED     = -14,   /* 400, 411, 415, 422: the store refused the content */
    MODNET_E_RATE        = -15,   /* 429: rate limited only; retried after its Retry-After */
    MODNET_E_BLOCKED     = -16,   /* 451: on the takedown list */
    MODNET_E_UNAVAILABLE = -17,   /* 5xx */
    /* Not a store answer: fetched content names game bytes this machine does not hold (a different game revision). */
    MODNET_E_GAME        = -18,
    MODNET_E_RETIRED     = -19,   /* 410: the store no longer serves this version of the product */
    MODNET_E_KEY         = -20,   /* not a store answer: the publishing key could not be made or used */
    /* 403 {"error":"quota", ...}: the publishing key's byte quota is used up. Never retried in a loop: a refused
     * claim waits a day (modclaim.c). */
    MODNET_E_QUOTA       = -21,
    MODNET_E_LOCAL       = -22    /* not a store answer: this computer's record of its claims could not be written */
};

/* The codes that mean the store could not be asked or did not answer:
 * the network, a timeout, the address, 5xx, 429, an unexpected or malformed
 * response. 1 for those, 0 otherwise (an answer, a refusal, a local error). */
int modnet_unreachable(int code);

typedef struct modnet_result {
    int  code;                    /* MODNET_OK or a MODNET_E_ value */
    int  status;                  /* HTTP status of the last response, 0 when none arrived */
    int  created;                 /* 201: the store did not have the object before */
    unsigned long long sent;      /* request body bytes written, summed over the call */
    unsigned long long received;  /* response body bytes read, summed over the call */
    unsigned requests;            /* HTTP exchanges made */
    double ms;                    /* wall time of the call */
    double check_ms;              /* an upload in parts: the wait for the store to join and check the archive */
    unsigned parts;               /* an upload in parts: parts sent by this call */
    unsigned long long retry_after_ms;   /* a busy store's Retry-After, 0 when it gave none */
    int  offline;                 /* the store's name did not resolve: this computer is not connected */
    unsigned long long quota_used, quota_limit;   /* MODNET_E_QUOTA: the bytes the key holds and may hold (0 unknown) */
    const char *message;          /* the cause, whole (the store's own sentence when it gave one), never a
                                     body; valid until this thread's next modnet call */
} modnet_result;

/* Progress of the current transfer: done of total bytes (total 0 when unknown). */
typedef void (*modnet_progress_fn)(void *context, unsigned long long done, unsigned long long total);

typedef struct modnet_io {
    volatile long *cancel;        /* checked during download waits and between upload chunks; may be NULL */
    modnet_progress_fn progress;  /* may be NULL */
    void *context;
} modnet_io;

/* The product's version as the User-Agent sends it ("dev" for a local build). */
const char *modnet_version(void);
/* a < b: -1, equal 0, a > b: 1, by dot-separated numbers; "dev" is newest. */
int  modnet_version_cmp(const char *a, const char *b);
/* 1 once per process when a store answer named a minimum version newer than this product: the caller says
 * "A newer Snapmap+ is available; run the Snapmap+ installer to update." */
int  modnet_newer_needed(void);
#define MODNET_NEWER_SENTENCE "A newer Snapmap+ is available; run the Snapmap+ installer to update."
#define MODNET_RETIRED_SENTENCE "This version of Snapmap+ cannot use the mod store; run the Snapmap+ installer to update."

/* Short static text for a code ("network error", "not found", ...). */
const char *modnet_code_text(int code);
/* 1 when a later retry could succeed (network, timeout, cancel, rate limit,
 * 5xx, 409, protocol or hash trouble in transit); 0 for refusals that will
 * recur (bad argument, refused content, takedown, wrong secret, caps). */
int  modnet_transient(int code);

/* The store base URL in effect (override, else the "mods.store" setting,
 * else the default), whole (malloc'd; free); NULL when memory runs out. */
char *modnet_base_url(void);
/* Override the base URL for this process (tests; NULL or "" restores the
 * setting). Waits for requests in flight and drops the pooled session.
 * Returns 1 when the URL is usable. */
int  modnet_set_base_url(const char *url);
/* Close the pooled session (process detach is not required to call it). */
void modnet_shutdown(void);

/* 1 when `text` is exactly 64 lowercase hex characters. */
int  modnet_valid_hash(const char *text);
/* 1 when `ref` is a claim reference the store accepts: valid UTF-8 text of
 * any length without control characters (MODNET_REF_RULE). */
int  modnet_valid_ref(const char *ref);

/* The store's unit routes. A unit is the closure of one placed object, named by the SHA-256 of its manifest
 * (modunit.h); its files are blobs, named by their SHA-256. Writes are signed (modkey.h) through a signer. */

#define MODNET_UNITS_MAX        4096                          /* units one status request names */
#define MODNET_ONE_REQUEST_MAX  (95ull * 1024u * 1024u)       /* the largest body one PUT takes */

#define MODNET_UNIT_MISSING  0
#define MODNET_UNIT_HELD     1
#define MODNET_UNIT_REMOVED (-1)

/* Signs one request: fills *headers (malloc'd, the X-Publisher-Key, -Name and -Signature header lines, each ending in
 * CRLF) for `method` `route` (the path with its query, as sent) whose body's SHA-256 is `body_sha` (64 lowercase hex).
 * `timestamp` NULL signs the store's v1 transcript ("snapmap-plus/request/1", the /mods/ routes); a canonical Unix
 * seconds text signs v2 ("snapmap-plus/request/2", the /account/ and /workshop/ routes: method, path and query, name
 * header, timestamp, body hash) and adds its X-SP-Timestamp line. 1 on success. */
typedef struct modnet_signer {
    int (*sign)(void *context, const char *method, const char *route, const char *timestamp, const char *body_sha,
                wchar_t **headers);
    void *context;
} modnet_signer;

/* Fast transfers. Plans and commits go to the configured store only. The capability URL receives
 * only the exact range or the checksum header, with neither publisher credentials nor cookies. */
typedef int (*modnet_consume_fn)(void *context, const unsigned char *bytes, size_t size);
int modnet_transfer_post(const char *route, const char *body, size_t len, const modnet_signer *signer,
                         char **response, size_t *response_len, const modnet_io *io, modnet_result *result);
int modnet_transfer_get(const char *url, unsigned long long offset, size_t len, modnet_consume_fn consume,
                        void *context, const modnet_io *io, modnet_result *result);
int modnet_transfer_put(const char *url, const char *sha, const void *bytes, const char *file,
                        unsigned long long offset, size_t len, char **etag, char **receipt,
                        const modnet_io *io, modnet_result *result);

/* The clock the v2 transcript signs (Unix seconds); tests set their own (NULL restores time()). */
void modnet_set_clock(long long (*now)(void));
long long modnet_unix_now(void);

/* POST /mods/units: each hash's state (MODNET_UNIT_*), in batches of MODNET_UNITS_MAX. */
int  modnet_unit_status(const char *const *hashes, size_t n, int *states, const modnet_io *io, modnet_result *r);
/* GET /mods/blob/<sha> into `out_path`, resuming after the `have` bytes the file holds (Range). Not checked here. */
int  modnet_get_blob(const char *sha, const char *out_path, unsigned long long have, const modnet_io *io, modnet_result *r);
/* GET /mods/unit/<hash>/archive (a ZIP of unit.json and every file, or with `mask`, ?want=<base64url>, the files whose
 * bit is set: bit i, byte i >> 3, value 1 << (i & 7), the manifest's file i; `mask_len` bytes, ceil(files / 8)),
 * resumed the same way. A unit arrives in this one request. */
int  modnet_get_unit_archive(const char *hash, const unsigned char *mask, size_t mask_len, const char *out_path,
                             unsigned long long have, const modnet_io *io, modnet_result *r);
/* POST /mods/unit/<hash>/begin with the manifest: *held 1, or the blobs the store lacks in *missing (malloc'd). */
int  modnet_begin_unit(const char *hash, const char *manifest, size_t len, const modnet_signer *signer, int *held,
                       char (**missing)[MODNET_HASH_HEX + 1], size_t *nmissing, const modnet_io *io, modnet_result *r);

#define MODNET_BEGIN_BATCH_MAX   64
#define MODNET_BEGIN_BATCH_BYTES (12ull * 1024u * 1024u)
typedef struct modnet_begin_item {
    const char *hash;
    const char *manifest;
    size_t len;
} modnet_begin_item;
typedef struct modnet_begin_unit_out {
    int held;                     /* 1 when the store already holds every file of the unit */
    int removed;                  /* 1 when moderation removed the unit */
    int refused;                  /* 1 when the store refused the unit's manifest */
    char (*missing)[MODNET_HASH_HEX + 1];
    size_t nmissing;
    char *why;                    /* malloc'd store reason when removed or refused, else NULL */
} modnet_begin_unit_out;
void modnet_begin_units_free(modnet_begin_unit_out *out, size_t n);
/* POST /mods/units/begin (signed, chunked <= MODNET_BEGIN_BATCH_MAX units and <= MODNET_BEGIN_BATCH_BYTES per batch).
 * Returns MODNET_E_NOT_FOUND when the store does not implement the route (HTTP 404, 405, or 501). */
int  modnet_begin_units(const modnet_begin_item *items, size_t n, const modnet_signer *signer,
                        modnet_begin_unit_out *out, const modnet_io *io, modnet_result *r);

/* PUT /mods/unit/<hash>/archive: a ZIP (modzip.h) of unit.json and missing files, at most MODNET_ONE_REQUEST_MAX
 * bytes, signed over its SHA-256. *held 1 when the store now holds every file of the unit. */
int  modnet_put_unit_archive(const char *hash, const char *path, unsigned long long size, const modnet_signer *signer,
                             int *held, const modnet_io *io, modnet_result *r);
/* PUT /mods/unit/<hash>/archive from an in-memory archive buffer whose SHA-256 is `sha256_hex` (computed if NULL). */
int  modnet_put_unit_archive_bytes(const char *hash, const void *bytes, size_t size, const char *sha256_hex,
                                   const modnet_signer *signer, int *held, const modnet_io *io, modnet_result *r);
/* One blob larger than one request, in parts: POST .../parts (signed), PUT .../parts/<n> for the parts the store
 * lacks (each signed over the SHA-256 of its own bytes), POST .../complete (signed); a later call resumes. */
int  modnet_put_blob(const char *sha, const char *path, unsigned long long size, const modnet_signer *signer,
                     const modnet_io *io, modnet_result *r);
/* POST /mods/unit/<hash>/complete (signed): MODNET_OK when the store holds every file; MODNET_E_CONFLICT. */
int  modnet_complete_unit(const char *hash, const modnet_signer *signer, const modnet_io *io, modnet_result *r);
/* POST /mods/map/claim {ref, units, secret, rev} (signed): MODNET_OK with the claim's rev in *rev_out (and, on a 451,
 * the units moderation removed in *removed: the claim holds the rest); MODNET_E_CONFLICT with the stored rev in
 * *rev_out when `rev` was stale, or -1 when a unit is missing. */
int  modnet_map_claim(const char *ref, const char *const *units, size_t n, const char *secret, long long rev,
                      const modnet_signer *signer, long long *rev_out, char (**removed)[MODNET_HASH_HEX + 1],
                      size_t *nremoved, const modnet_io *io, modnet_result *r);
/* POST /mods/map/release {ref, secret, rev} (signed): MODNET_OK (204), MODNET_E_NOT_FOUND, MODNET_E_CONFLICT (stale,
 * the stored rev in *rev_out). */
int  modnet_map_release(const char *ref, const char *secret, long long rev, const modnet_signer *signer, long long *rev_out,
                        const modnet_io *io, modnet_result *r);

/* A claim as the store holds it. `digest` is modnet_units_digest of its set; `units` (malloc'd) is the set itself when
 * the store sent it (has_units). */
typedef struct modnet_claim_info {
    long long rev;
    int active;                                  /* 1 active, 0 released */
    char digest[MODNET_HASH_HEX + 1];
    int has_units;
    char (*units)[MODNET_HASH_HEX + 1];
    size_t nunits;
} modnet_claim_info;
void modnet_claim_info_free(modnet_claim_info *info);
/* GET /mods/map/claim?ref=<ref> with X-Claim-Secret (signed over the path with query and the empty body): MODNET_OK
 * with *info, MODNET_E_NOT_FOUND when the store has no claim of `ref` under this secret. */
int  modnet_map_claim_read(const char *ref, const char *secret, const modnet_signer *signer, modnet_claim_info *info,
                           const modnet_io *io, modnet_result *r);
/* The digest of a unit set the store and this client both compute: the lowercase hex SHA-256 of the set's distinct
 * hashes, sorted and joined by "\n" without a trailing newline (the empty set: SHA-256 of nothing). 1, or 0 on a bad
 * hash or no memory. */
int  modnet_units_digest(const char *const *units, size_t n, char out[MODNET_HASH_HEX + 1]);

/* The account and Workshop routes (docs: the store's product connector contract). These carry JSON both ways and
 * return the answer's body whole (malloc'd, NUL-terminated) in *resp for any 2xx status (r->status says which);
 * any other status is the MODNET_E_ code of mn_status_fail with the store's sentence. A signed request (`signer` not
 * NULL) signs the v2 transcript with modnet_unix_now(). `route` is the path with its query. GET, POST, PUT and DELETE. */
int  modnet_json(const char *method, const char *route, const char *body, size_t len, const modnet_signer *signer,
                 unsigned timeout_ms, char **resp, size_t *rlen, const modnet_io *io, modnet_result *r);
/* Signed or unsigned raw-bytes POST (e.g. Workshop screenshots): identical v2 signing and JSON response handling
 * as modnet_json, sending `body` (`len` bytes) with caller-supplied `content_type`. */
int  modnet_post_bytes(const char *route, const char *content_type, const void *body, size_t len,
                       const modnet_signer *signer, unsigned timeout_ms, char **resp, size_t *rlen,
                       const modnet_io *io, modnet_result *r);
/* The manifest of a held unit without its files: GET /mods/unit/<hash>/manifest first, falling back to HTTP Range
 * reads of the first entry (unit.json, stored) of /mods/unit/<hash>/archive on 404/405/501, checked against `hash`.
 * *out malloc'd. MODNET_E_HASH when the bytes are not the unit's. */
int  modnet_get_unit_manifest(const char *hash, char **out, size_t *len, const modnet_io *io, modnet_result *r);

#define MODNET_MANIFESTS_MAX 64   /* units one batch manifest request names */
typedef struct modnet_unit_manifest {
    int state;                    /* MODNET_UNIT_MISSING, MODNET_UNIT_HELD, MODNET_UNIT_REMOVED */
    char *bytes;                  /* malloc'd exact canonical unit.json UTF-8 bytes when state == HELD; else NULL */
    size_t len;                   /* byte length of bytes */
} modnet_unit_manifest;
void modnet_unit_manifests_free(modnet_unit_manifest *items, size_t n);
/* POST /mods/units/manifests in batches of MODNET_MANIFESTS_MAX: each hash's state and, when held, exact canonical
 * unit.json bytes verified against hashes[i]'s SHA-256. Returns MODNET_E_NOT_FOUND when the store does not implement
 * the route (HTTP 404, 405, or 501), so callers can fall back to modnet_get_unit_manifest. */
int  modnet_get_unit_manifests(const char *const *hashes, size_t n, modnet_unit_manifest *out,
                               const modnet_io *io, modnet_result *r);

/* A job body: runs on the worker thread with the io the helper owns (its
 * cancel flag and the progress callback given to modnet_job_start). Returns
 * the job's result code. */
typedef int  (*modnet_job_fn)(void *context, const modnet_io *io);
/* Called on the worker thread after the body returns, before the helper
 * accepts the next job. */
typedef void (*modnet_job_done_fn)(void *context, int result);

/* Start one job. Returns 1 when started, 0 when a job is already running
 * (nothing is started), -1 when the thread could not be created. `name` is
 * copied (status text). */
int  modnet_job_start(const char *name, modnet_job_fn run, modnet_job_done_fn done,
                      modnet_progress_fn progress, void *progress_context, void *context);
/* Ask the running job to stop. Returns 1 when a job was running. */
int  modnet_job_cancel(void);
/* 1 while a job runs; its name is copied to name when non-NULL. */
int  modnet_job_busy(char *name, size_t cap);
/* Wait for the running job (and its done callback) to finish. Returns 1 when
 * idle within timeout_ms. */
int  modnet_job_wait(unsigned timeout_ms);

/* The background network lane: the Workshop's heads check and downloads, the launch claim retry and prefetch run
 * here, at most MODNET_BG_LANES jobs at once, beside the foreground job above (a map open, a publish), which never
 * waits for them. Every request a background job makes first waits while a foreground job runs or is wanted
 * (modnet_foreground_want), so the lane yields between two transfers; a blob it fetches is verified and renamed
 * into the cache, so the two lanes never write one file. */
#define MODNET_BG_LANES 2
/* Queue `run` (then `done`, both on the lane's thread; see modnet_bg_cancel for a dropped job). 1 queued; 0 out of
 * memory or no lane thread could start. */
int  modnet_bg_submit(const char *name, modnet_job_fn run, modnet_job_done_fn done, void *context);
/* Jobs queued or running on the lane. */
int  modnet_bg_busy(void);
/* Wait until the lane is idle. 1 when idle within timeout_ms. */
int  modnet_bg_wait(unsigned timeout_ms);
/* Ask every background job running now to stop (their requests return MODNET_E_CANCELLED); queued ones are dropped
 * (their `done` runs with MODNET_E_CANCELLED on the caller's thread). A job submitted afterwards runs. */
void modnet_bg_cancel(void);
/* A foreground job is about to be queued (+1) or no longer is (-1): background requests wait meanwhile. */
void modnet_foreground_want(int delta);
/* How many times a background request waited for the foreground (tests, diagnostics). */
unsigned modnet_bg_yields(void);
/* 1 on a background lane thread. */
int  modnet_on_bg_lane(void);
/* A pool worker carrying a background job yields before taking a transfer slot. */
int modnet_background_gate(const modnet_io *io);

#endif /* SNAPMAP_PLUS_MODNET_H */
