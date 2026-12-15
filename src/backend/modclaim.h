/* modclaim.h -- this computer as a publisher at the mod store: a published map claims the units its rows name,
 * authorised by a secret derived from the publishing key (HMAC-SHA256 of the key's claim seed and
 * "snapmap-plus/claim/1\n" + the item id) and signed by that key, each change carrying the next `rev`. Claims
 * and queued claims are sections of mods\snapmap-plus.json written only here; secrets are never stored. A claim
 * or release the store could not take is queued and retried at every start (modclaim_launch). A claim's record
 * names its key, so a map claimed under an inactive key still derives its secret.
 *
 * Claim First: a publish claims its units under a provisional ref (MODCLAIM_PROVISIONAL_PREFIX + 128 random bits)
 * before the game publishes anything, so a publish the game makes is never left without a claim. The provisional
 * claim is recorded before it is sent (modclaim_protect), the item's claim is recorded before it is sent and then
 * replaces it (modclaim_promote, modclaim_claim), and a publish the game never made releases it (modclaim_abandon).
 * A provisional claim whose publish ended without either is reconciled at a start against the account's published
 * maps (modclaim_reconcile): released only after a complete listing in which every one of the account's items is
 * claimed, and no sooner than MODCLAIM_MARGIN_SECONDS after it was made. Every change to a record is written
 * under the mods folder's named lock before the store is asked, and a write that fails stops the step that needed
 * it (MODNET_E_LOCAL). */
#ifndef SNAPMAP_PLUS_MODCLAIM_H
#define SNAPMAP_PLUS_MODCLAIM_H

#include <stddef.h>
#include "modnet.h"

#define MODCLAIM_CLAIMS_SECTION  "map-claims"
#define MODCLAIM_PENDING_SECTION "map-pending"

#define MODCLAIM_PROVISIONAL_PREFIX "pending:"
#define MODCLAIM_PROVISIONAL_CAP    48            /* "pending:" + 32 hex + NUL, rounded */
#define MODCLAIM_ID_CAP             64            /* a cloud or local id kept with a provisional claim */
#define MODCLAIM_ACCOUNT_CAP        128
#define MODCLAIM_MARGIN_SECONDS     (10LL * 60)   /* allow the published-items listing to catch up after a crash */
#define MODCLAIM_RETRY_SECONDS      86400LL       /* a refused queued claim or release is asked again after this */

/* What the store answered for each unit of a publish. */
#define MODCLAIM_HELD     1   /* the store holds it */
#define MODCLAIM_MISSING  0   /* the store lacks it and this computer has its files: it uploads */
#define MODCLAIM_ABSENT  -1   /* the store lacks it and this computer does not have it */
#define MODCLAIM_REMOVED -2   /* moderation removed it; it cannot be uploaded again */

typedef struct modclaim_plan {
    struct sh_transfer_plan *transfer;          /* signed batch for the upload job */
    size_t n;
    char (*units)[MODNET_HASH_HEX + 1];
    int *state;                              /* MODCLAIM_*, per unit */
    unsigned long long *bytes;               /* per missing unit: unique missing bytes assigned to this unit */
    unsigned long long missing_bytes;        /* deduplicated sum across all missing units: what the publish uploads */
    size_t missing, absent, removed;
    char (**unit_missing)[MODNET_HASH_HEX + 1]; /* optional per-unit deduplicated missing blobs from begin */
    size_t *unit_nmissing;                      /* optional per-unit deduplicated missing blob counts */
    int *unit_begun;                            /* optional 1 per unit already begun during modclaim_plan_units */
} modclaim_plan;
void modclaim_plan_free(modclaim_plan *plan);

/* The key of this computer (made now when there is none). 1 with its signer; 0 with *why (malloc'd). The signer
 * stays valid for the process. `made` is set to 1 when this call made the key. */
int  modclaim_signer(modnet_signer *out, int *made, char **why);
/* Tests: the folder the key lives in (NULL: the product's). */
void modclaim_set_key_folder(const char *folder);
/* Tests and tools: the mods root whose record holds the sections (NULL: the product's). */
void modclaim_set_root(const char *mods_root);

/* Bound the waits for a busy store (Retry-After) of the calls below, from now: `ms` in all (0: no waiting). */
void modclaim_set_budget(unsigned long long ms);

/* Ask the store about `units` and size what it lacks. The plan holds the inputs until modclaim_plan_free.
 * MODNET_OK with *plan filled; a MODNET_E_ code when the
 * store could not be asked (the plan's states are then unknown). */
int  modclaim_plan_units(const char *const *units, size_t n, modclaim_plan *plan, const modnet_io *io, char **why);
/* Upload the plan's missing units. MODNET_OK when all are held now. */
int  modclaim_upload(const modclaim_plan *plan, const modnet_io *io, char **why);
/* Claim `units` for the published item `ref`, replacing its set. MODNET_OK; the units moderation removed are
 * left out of the claim and named in *removed (malloc'd, *nremoved). A unit the store lacks is uploaded from
 * this computer first when it can be. */
int  modclaim_claim(const char *ref, const char *const *units, size_t n, char (**removed)[MODNET_HASH_HEX + 1],
                    size_t *nremoved, const modnet_io *io, char **why);
/* Release the claim of `ref`. MODNET_OK, also when the store or this computer has no such claim. */
int  modclaim_release(const char *ref, const modnet_io *io, char **why);

/* Queue a claim (units) or release (units NULL) of the published item `ref` that could not reach the store;
 * replaces the item's queued entry (a queued claim keeps the provisional claim it settles). 1 queued.
 * modclaim_queue_failed records the refusal `code` too: a busy or unreachable store (modnet_transient) is asked
 * again at the next start, any other refusal (a quota, a wrong secret) after MODCLAIM_RETRY_SECONDS. */
int  modclaim_queue(const char *ref, const char *const *units, size_t n);
int  modclaim_queue_failed(const char *ref, const char *const *units, size_t n, int code);
/* Retry the queue (each entry read again as it is now), release the provisional claims whose item's claim has
 * landed, then repair this computer's claims. The provisional claims still to reconcile are counted in
 * `provisional` (modpublish.c lists the account's published maps for them and calls modclaim_reconcile). */
typedef struct modclaim_launch_stats {
    unsigned retried, settled, repaired, uploaded;
    int left;
    unsigned deferred;        /* refused entries waiting out MODCLAIM_RETRY_SECONDS */
    unsigned quota;           /* entries the store refused for the key's quota */
    unsigned provisional;     /* provisional claims to reconcile against a listing */
    unsigned released;        /* provisional claims released */
} modclaim_launch_stats;
int  modclaim_launch(const modnet_io *io, modclaim_launch_stats *out);

/* ---- Claim First ---- */

/* A new provisional ref: MODCLAIM_PROVISIONAL_PREFIX + 32 hex from BCryptGenRandom. 1, or 0 (no randomness). */
int  modclaim_provisional_ref(char out[MODCLAIM_PROVISIONAL_CAP]);
/* The map a provisional claim protects: its cloud (Bethesda.net item) and local slot ids and the account. Any may
 * be NULL or "". */
typedef struct modclaim_map { const char *cloud, *local, *account; } modclaim_map;
/* Record the provisional claim of `units` under `ref` (checked; MODNET_E_LOCAL when it cannot be written) and claim
 * it at the store. MODNET_OK when the store acknowledged it: only then may the game publish. Any other code: the
 * publish must stop; its release has been sent, or recorded for the next start. */
int  modclaim_protect(const char *ref, const char *const *units, size_t n, const modclaim_map *map,
                      char (**removed)[MODNET_HASH_HEX + 1], size_t *nremoved, const modnet_io *io, char **why);
/* The game published `item` from the publish that `provisional` protects: record the item's claim (to be made) and
 * link the two. 1 written; 0 when the item's claim could not be recorded (the provisional claim keeps protecting the
 * units and a start reconciles it). No request; modclaim_claim(item) then makes the claim and, on success, releases
 * the provisional one. */
int  modclaim_promote(const char *provisional, const char *item, const char *const *units, size_t n);
/* The publish `provisional` protects did not happen (refused, cancelled, failed before the game sent it): its
 * release is recorded and sent. MODNET_OK released; otherwise it is queued for the next start. */
int  modclaim_abandon(const char *provisional, const modnet_io *io, char **why);
/* Only the record of that release (no request), so it outlives the process before modclaim_abandon sends it. 1
 * written. */
int  modclaim_abandon_record(const char *provisional);
/* The cloud-saved id of the map a provisional claim protects, learnt after it was made (a delete, the slot's
 * details): what its reconcile lists. 1 written. */
int  modclaim_provisional_set_cloud(const char *provisional, const char *cloud);
/* The units a provisional claim names (*out malloc'd). 1 when it is recorded as provisional. */
int  modclaim_provisional_units(const char *provisional, char (**out)[MODNET_HASH_HEX + 1], size_t *n);
/* The one publish still waiting for the store or the game. Set before protect, clear on termination or handoff
 * to the durable item claim. Startup work can overlap it on another thread. */
void modclaim_set_active(const char *provisional);
int  modclaim_active(const char *provisional);
/* The provisional claims recorded now (*out malloc'd; the count). */
typedef struct modclaim_provisional {
    char ref[MODCLAIM_PROVISIONAL_CAP];
    char cloud[MODCLAIM_ID_CAP], local[MODCLAIM_ID_CAP], account[MODCLAIM_ACCOUNT_CAP];
    char item[MODCLAIM_ID_CAP];                  /* the item it was promoted to ("" none yet) */
    long long created;                           /* seconds since 1970 */
    int claimed;                                 /* the store acknowledged it */
} modclaim_provisional;
size_t modclaim_provisionals(modclaim_provisional **out);
/* The newest acknowledged, unpromoted provisional claim of the map with this cloud or local id (a publish whose
 * in-memory context is gone). 1 found. */
int  modclaim_provisional_find(const char *cloud, const char *local, char out[MODCLAIM_PROVISIONAL_CAP]);
/* Reconcile `provisional` against the account's published items (`items`, as the game listed them; `complete` 0
 * when the listing may have left some out). Each item whose claim (here or at the store) does not cover the
 * provisional units is claimed with them added; an item whose claim cannot be judged counts as unaccounted. The
 * provisional claim is released only when the listing is complete, nothing is unaccounted, and it is at least
 * MODCLAIM_MARGIN_SECONDS old at `now`. MODNET_OK, or the code that stopped it (the claim is kept). */
typedef struct modclaim_reconcile_stats { unsigned listed, accounted, claimed, unaccounted; int released, held; } modclaim_reconcile_stats;
int  modclaim_reconcile(const char *provisional, const char *const *items, size_t nitems, int complete, long long now,
                        const modnet_io *io, modclaim_reconcile_stats *out, char **why);
/* Tests: the clock the records use (seconds since 1970; NULL: time()). */
void modclaim_set_clock(long long (*now)(void));

/* Record which namespaces the claim of `ref` serves (the salts of the rows whose units it names), for the Mods tab's
 * published maps (modui.c). Kept across later claims of the item. */
void modclaim_set_mods(const char *ref, const char *const *salts, size_t n);

/* 1 when this computer holds a claim (or queued claim) of `ref`. */
int  modclaim_known(const char *ref);
/* Inventory of server claim references for diagnostics. Independent of local retention. *out malloc'd. */
size_t modclaim_held(char (**out)[MODNET_HASH_HEX + 1]);

/* The signed-in account name the key's requests present (UTF-8; "" signed out). Any thread. */
void modclaim_set_account_name(const char *name);
/* 1 when the key is loaded in this process (id: its claim id). */
int  modclaim_signer_loaded(char id[17]);
/* The backup offer: pending (1) after the publish that made the key, done (0) once answered. */
void modclaim_key_offer(int pending);
int  modclaim_key_offer_pending(void);
/* {"exists":bool,"id":"<16 hex>","offer":bool} (malloc'd): what Settings and the offer show. */
char *modclaim_key_status_json(void);
/* Write the active key's passphrase backup to `path`. 1, or 0 with *why (a sentence). Slow (the key derivation). */
int  modclaim_key_backup(const char *path, const char *passphrase, char **why);
/* Restore the backup at `path` and make its key the active one: SH_KEY_RESTORE_* (modkey.h), *why its sentence. */
int  modclaim_key_restore(const char *path, const char *passphrase, char **why);

/* The Settings page's and the offer's requests (SH_MODS_ACT_KEY, modui.c): "status"; "later";
 * "backup\t<path>\t<passphrase>"; "restore\t<path>\t<passphrase>". The answer (malloc'd) is
 * {"ok":bool,"message":"<sentence>","key":<modclaim_key_status_json>}. Never logs the passphrase; any thread; a
 * backup or restore takes about half a second. */
char *modclaim_key_action(const char *arg);

/* The secret of the claim of `ref` as the next claim or release sends it, and the id of the key it came from (tests). */
int  modclaim_secret_for(const char *ref, char out[MODNET_HASH_HEX + 1], char key_id[17]);

#endif /* SNAPMAP_PLUS_MODCLAIM_H */
