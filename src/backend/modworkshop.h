/* modworkshop.h -- the Workshop on this computer (docs/architecture.md, "The Workshop"): subscriptions, their
 * release folders, the boot's promotion, the background sync, the breaking-change brake, rollback, takedowns, the
 * author's device link and release publish, and the explicit editable copies.
 *
 * A Workshop mod's id is its salt ([a-z][a-z0-9]{7}). A release is one unit (modunit.h SH_UNIT_RELEASE) the store
 * holds; this computer keeps up to three per subscription, by hash:
 *   active    the release that serves (the third serving area, modserve_index.c: workshop\<id>\r-<hash16>\)
 *   previous  the one before it (Roll back)
 *   staged    a newer one, downloaded and materialized, waiting for a safe point or for the player's choice
 * Each is a folder of read-only hard links to cache\content\files\ (a checked copy where links are refused), a real
 * mod.json and .build\; subscribing never writes to mods\. Deleting the folders is never unsubscribing: the next boot
 * links them again from the cache, or the background lane downloads what the cache lacks.
 *
 * The record: section "subscriptions" of mods\snapmap-plus.json (modbundle.h sh_mb_record_get), written whole under
 * the store lock, one entry per mod id:
 *   {"state":"subscribed"|"unsubscribed","changed_at":<Unix ms>,"name":"..","updates":"auto"|"ask",
 *    "active":{"seq":7,"unit":"<hex64>","bytes":N},"previous":{..},"staged":{..},"breaking":1,
 *    "removed_roots":[..],"changed_roots":[..],"paused_seq":7,"head_seq":8,"product_min":"1.2.0",
 *    "listing":"listed"|"unlisted"|"unpublished"|"removed"|"missing","turn_off":1,"owned":1}
 * The installer's snapmapplus:// handler adds entries ({"state","changed_at","name","updates"}) under the same lock;
 * the running game picks them up at its next sync. Section "workshop" holds {"linked":true} once this computer's
 * publishing key is linked to an account. */
#ifndef SNAPMAP_PLUS_MODWORKSHOP_H
#define SNAPMAP_PLUS_MODWORKSHOP_H

#include <stddef.h>
#include "modnet.h"
#include "modbundle.h"

#define SH_WS_ID_LEN          8
#define SH_WS_SECTION         "subscriptions"
#define SH_WS_ACCOUNT         "workshop"
#define SH_WS_HEADS_MAX       256
#define SH_WS_HEADS_MS        5000u
#define SH_WS_MEDIA_MAX_BYTES (4u * 1024u * 1024u)
#define SH_WS_MEDIA_MAX_COUNT 8

/* 1 when `id` is a Workshop mod id: [a-z][a-z0-9]{7}. */
int sh_ws_id_valid(const char *id);

/* Where release folders live: <data>\workshop (beside cache\), or `root` (tests; NULL restores). */
void  sh_ws_set_root(const char *root);
char *sh_ws_root(void);
/* The folder of the release `unit` of `id` (malloc'd): <root>\<id>\r-<first 16 hex>. */
char *sh_ws_release_dir(const char *id, const char *unit);

/* The product's version (product_min is compared with it; "dev" is newer than every release). NULL restores. */
void sh_ws_set_product_version(const char *version);
/* 1 when this product may serve a release that needs `product_min` ("" or NULL: any). */
int  sh_ws_product_ok(const char *product_min);

/* The builder's resolver for release folders (the game's stock check), as the store's builds use. */
void sh_ws_set_resolver(const sh_mb_resolver *resolver);
/* The publishing key that signs account and Workshop requests: 1 with *out, 0 with *why (malloc'd). */
typedef int (*sh_ws_signer_fn)(modnet_signer *out, char **why);
void sh_ws_set_signer(sh_ws_signer_fn fn);
/* Where the game is (main thread): SH_WS_SAFE_MENU when any release may swap now (the menus), SH_WS_SAFE_EDITOR when
 * the editor shows a map (first-time subscriptions activate now; updates to active mods wait for the menus),
 * SH_WS_SAFE_NEVER in Play, a lobby or a match. */
#define SH_WS_SAFE_NEVER  0
#define SH_WS_SAFE_MENU   1
#define SH_WS_SAFE_EDITOR 2
void sh_ws_set_safe_point(int (*fn)(void));
/* The Refresh path (modui.c): read the serving areas again and let the game take the change. Main thread. */
void sh_ws_set_rescan(int (*fn)(void));
/* Opens the browser at a URL (the device link); tests capture it. */
void sh_ws_set_browser(void (*open)(const char *url));
/* The current time in Unix milliseconds (tests set their own). NULL restores. */
void sh_ws_set_clock_ms(long long (*now)(void));

/* ------------------------------------------------------------------ the record */

typedef struct sh_ws_release {
    long long seq;                     /* 0: none */
    char unit[MODNET_HASH_HEX + 1];
    unsigned long long bytes;
} sh_ws_release;

#define SH_WS_LISTED      0
#define SH_WS_UNLISTED    1
#define SH_WS_UNPUBLISHED 2
#define SH_WS_REMOVED     3
#define SH_WS_MISSING     4

/* A local map this computer published while it used the mod: the release its published copy pins. */
typedef struct sh_ws_published {
    char local[41];                    /* the map's local id (letters and digits) */
    long long seq;
} sh_ws_published;

typedef struct sh_ws_sub {
    char id[SH_WS_ID_LEN + 1];
    char *name;                        /* decoded UTF-8; the id when the record has none */
    int subscribed;
    long long changed_at;              /* Unix ms of the last subscribe or unsubscribe */
    int ask;                           /* "updates":"ask": every update waits for Update now */
    int owned;                         /* this computer published a release of it (Edit this mod here) */
    sh_ws_release active, previous, staged;
    int breaking;                      /* the staged release changes or removes what local maps place */
    char **removed_roots, **changed_roots;   /* the staged release against the active one */
    size_t nremoved, nchanged;
    long long paused_seq;              /* rolled back: no automatic update to a release at or below it */
    long long head_seq;                /* the newest release the store named */
    char product_min[41];              /* the head's, when this product is too old for it ("" otherwise) */
    int listing;                       /* SH_WS_LISTED .. SH_WS_MISSING */
    int turn_off;                      /* taken down: turned off at the next safe point */
    sh_ws_published *published;        /* "published": the maps published with a release of it */
    size_t npublished;
} sh_ws_sub;

typedef struct sh_ws_list {
    sh_ws_sub *subs;
    size_t count;
} sh_ws_list;
void sh_ws_list_free(sh_ws_list *l);
/* The record's subscriptions (unsubscribed tombstones included). 1, 0 none, -1 the record cannot be read. */
int  sh_ws_read(sh_ws_list *out);
const sh_ws_sub *sh_ws_find(const sh_ws_list *l, const char *id);

/* Subscribe (from the Workshop view) or unsubscribe. Unsubscribing removes the release folders; the cache keeps
 * the bytes until a sweep. 1 changed, 0 already so, -1 the record could not be written. */
int  sh_ws_subscribe(const char *id, const char *name);
int  sh_ws_unsubscribe(const char *id);
/* Updates: 1 ask before each one, 0 automatic. */
int  sh_ws_set_ask(const char *id, int ask);

/* ------------------------------------------------------------------ the brake */

/* A local map and what it places of a mod that a release changes or removes. */
typedef struct sh_ws_impact {
    char *map;                         /* the map's name as My Maps shows it */
    char *local_id;
    char **objects;                    /* each placed object's name as its Toybox row shows it, else its root */
    size_t nobjects;
    int removed;                       /* some object is removed (it stands in after Update) */
} sh_ws_impact;
typedef struct sh_ws_impacts { sh_ws_impact *maps; size_t count; } sh_ws_impacts;
void sh_ws_impacts_free(sh_ws_impacts *i);
/* The local maps that place, from `id`'s active release, any of `roots` (`n` author roots; NULL: every object of
 * the mod, as Unsubscribe asks). -1 the maps could not be read. */
int  sh_ws_maps_placing(const char *id, const char *const *roots, size_t n, const char *const *removed,
                        size_t nremoved, sh_ws_impacts *out);
/* The roots a release changes and removes against another: the Workshop's own comparison (entities/,
 * decls/snapeditorentitydef/ and map-modules/ decls, rules/<id>), with "renamed" counted as a change. 1, 0 out of memory. */
int  sh_ws_compare(const char *old_manifest, size_t old_len, const char *new_manifest, size_t new_len,
                   char ***removed, size_t *nremoved, char ***changed, size_t *nchanged);
void sh_ws_roots_free(char **roots, size_t n);

/* ------------------------------------------------------------------ boot and sync */

/* At boot, before the serving index (no network): a complete, harmless staged release becomes active in one write
 * (previous = active; active = staged); a taken-down mod is turned off and its folders removed; an active release
 * whose folder is gone is linked again from the cache. Returns how many entries changed, -1 the record failed. */
int  sh_ws_boot(void);
/* The active release folders the serving index scans (modserve_index.c's workshop area): `fn` per subscribed mod
 * whose active folder is built. Returns the count. */
typedef void (*sh_ws_folder_fn)(void *context, const char *id, const char *folder);
size_t sh_ws_each_active(sh_ws_folder_fn fn, void *context);

typedef struct sh_ws_sync_stats {
    int linked;                        /* the account's subscriptions were merged */
    size_t merged_in, merged_out;      /* entries the account changed here, and here sent to it */
    size_t heads;                      /* mods the heads request named */
    size_t staged, downloaded_units;   /* releases staged; units fetched */
    unsigned long long bytes;
    size_t unpublished, removed, too_new, breaking;
    int code;                          /* the first network failure, MODNET_OK when none */
} sh_ws_sync_stats;
/* The background sync (any thread; the background lane): the account merge when linked, one heads request, and
 * for each new head this product may serve its manifest, the files this computer lacks, its folder, and its brake
 * verdict, recorded as staged. MODNET_OK, MODNET_E_CANCELLED, or the first failure (entries already done stay). */
int  sh_ws_sync(const modnet_io *io, sh_ws_sync_stats *st);
/* Queue sh_ws_sync on the background lane (one at a time). 1 queued, 0 one runs. */
int  sh_ws_sync_start(void);
int  sh_ws_sync_running(void);
/* Main thread, every frame (apply_engine.c): after a sync, at a safe point, promote what may swap and turn off what
 * was taken down, then the Refresh path. Returns how many entries changed. */
int  sh_ws_poll(void);

/* ------------------------------------------------------------------ the player's choices */

/* Update now: the staged release becomes active (a breaking one too: what it removed stands in). */
int  sh_ws_update_now(const char *id, char **why);
/* Roll back: active and previous swap in one write; automatic updates wait for a release newer than the one rolled
 * back from. */
int  sh_ws_roll_back(const char *id, char **why);
/* Keep the open map on the active release (before a breaking update): its row of the mod is pinned to the active
 * release's units (modpin.h). 1 pinned, 0 the open map does not place the mod, -1 failure with *why. Main thread. */
int  sh_ws_keep_open_map(const char *id, char **why);
/* Make my own copy: the active release becomes a new mod of the player's own in mods\ under a new salt. */
int  sh_ws_make_copy(const char *id, char **name_out, char **why);
/* Edit this mod here (an author's own mod, sh_ws_sub.owned): the active release becomes the player's folder in
 * mods\ with the same salt, which then serves before the Workshop's (resolution: mods\ > workshop > stand-in). */
int  sh_ws_edit_here(const char *id, char **name_out, char **why);

/* The release units this computer keeps (active, previous, staged of every subscription), for the cache sweep
 * (modcache.h sh_cache_set_held_releases). */
size_t sh_ws_held(char (**out)[MODNET_HASH_HEX + 1]);

/* A map published from this computer (modpublish.c, its claim's rows): for each subscribed mod among `salts`, the
 * map's local id and the active release its published copy pins, so the Mods tab can say "uses release 6; release 8
 * is available". 1 recorded, 0 nothing to record, -1 the record could not be written. */
int  sh_ws_note_published(const char *local_id, const char *const *salts, size_t n);

/* ------------------------------------------------------------------ renames */

/* At a local map's load (modui.c's scope hook), with its rows: each placed name the mod's active release renamed
 * resolves to the new object through the release folder's alias; one notice per map and release is said (and kept
 * for the Mods tab). Returns the renamed objects found. */
struct sh_modmanifest_list;
int  sh_ws_map_loaded(const struct sh_modmanifest_list *rows, const char *const *names, size_t count);
/* The notices for the Mods tab (one sentence each, newline-separated; malloc'd, NULL for none) and clear them. */
char *sh_ws_take_notices(void);

/* ------------------------------------------------------------------ author: link and publish */

typedef struct sh_ws_link {
    char user_code[16];                /* "ABCD-EFGH" */
    char device_code[MODNET_HASH_HEX + 1];
    char *verification_uri;
    long long expires;                 /* Unix seconds */
    int interval;
    int browser_opened;
} sh_ws_link;
void sh_ws_link_free(sh_ws_link *l);
/* Link this PC: POST /account/device/start, then the browser at its verification page. */
int  sh_ws_link_start(const char *device_name, sh_ws_link *out, const modnet_io *io, char **why);
/* One poll: 1 linked (recorded), 0 pending, -1 expired or failed (*why). */
int  sh_ws_link_poll(const sh_ws_link *l, const modnet_io *io, char **why);
/* 1 when this computer's key is linked to an account (the record). */
int  sh_ws_linked(void);

typedef struct sh_ws_publish_result {
    long long seq;
    char unit[MODNET_HASH_HEX + 1];
    char id[SH_WS_ID_LEN + 1];         /* the Workshop id (the salt; a new one after a collision) */
    int created;                       /* 201: a new release; 0 the store already had it */
    int resalted;                      /* the salt belonged to another author: the mod took a new one */
    unsigned long long bytes;
} sh_ws_publish_result;
/* Publish to the Workshop / Publish update: the release unit of the mod in mods\<folder> (built), the files the store
 * lacks, then POST /workshop/mods/<salt>/releases. A salt another author holds: the mod takes a new salt
 * (modlibrary.h sh_ms_resalt_folder), builds, and is published once more. */
int  sh_ws_publish(const char *folder, const char *label, const char *notes, const modnet_io *io,
                   sh_ws_publish_result *out, char **why);

/* GET /workshop/mods/<id>: the listing's name (decoded) and state. MODNET_OK, MODNET_E_NOT_FOUND, MODNET_E_BLOCKED. */
int  sh_ws_mod_info(const char *id, char **name, int *listing, const modnet_io *io);
/* GET /workshop/mods/<id>: the listing's full JSON (summary, media gallery, releases; malloc'd). */
int  sh_ws_detail(const char *id, char **json, const modnet_io *io);
/* GET /workshop/mods?q=&cursor=: the store's JSON, as the Mods tab shows it (malloc'd). */
int  sh_ws_browse(const char *query, const char *cursor, char **json, const modnet_io *io);
/* POST /workshop/mods/<id>/media: upload a PNG, JPEG or WebP screenshot (at most SH_WS_MEDIA_MAX_BYTES).
 * Returns 1 on success, 0 on refusal/failure with *why (malloc'd) in player words. */
int  sh_ws_upload_media(const char *id, const char *path, const modnet_io *io, char **why);

/* ------------------------------------------------------------------ the Mods tab */

/* 1 when the mods folder holds a folder of `id` that serves instead of its Workshop release (modserve.h
 * sh_modserve_salt_area). Without one, no subscription reads as shadowed. */
void sh_ws_set_shadow(int (*fn)(const char *id));
/* The release the background sync is downloading: 1 with its id, release and bytes, 0 none. */
int  sh_ws_downloading(char id[SH_WS_ID_LEN + 1], long long *seq, unsigned long long *done, unsigned long long *total);
/* One sentence for a subscription's state (malloc'd) and its state word in *state ("current", "downloading",
 * "ready", "affects", "shadowed", "unpublished", "removed", "newer", "paused", "waiting"). */
char *sh_ws_state_sentence(const sh_ws_sub *s, const char **state);

#define SH_WS_UI_CHANGE 0   /* the mods worker: subscribe, unsubscribe, update, rollback, ask, copy, edit, publish */
#define SH_WS_UI_READ   1   /* the mods worker, nothing in the game changes: list, browse, link, previews */
#define SH_WS_UI_MAP    2   /* the main thread: keep (the open map stays on the active release) */
/* A Mods tab request "<verb>\t<field>..." (modui.c SH_MODS_ACT_WORKSHOP*). Returns 1 done, 0 refused, -1 out of
 * memory; *message is the player's sentence ("" or malloc'd), *members the result's extra JSON members (",\"k\":v",
 * malloc'd or NULL), and *changed 1 when what serves changed (the Refresh path follows). */
int  sh_ws_ui(int kind, const char *arg, char **message, char **members, int *changed);

/* Tests: forget the in-memory state (notices, a finished sync); and the game reader a release unit's stock pointers
 * use (modunit.h sh_unit_game_fn; NULL: the installed game's, modpin.h sh_modpin_game_installed). */
void sh_ws_reset(void);
#include "modunit.h"
void sh_ws_test_set_game(sh_unit_game_fn fn);

#endif /* SNAPMAP_PLUS_MODWORKSHOP_H */
