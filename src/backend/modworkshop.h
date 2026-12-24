/* The Workshop keeps one installed snapshot per subscription under workshop\<salt>.
 * The record's active {unit,seq,bytes} describes that folder. head_unit, head_seq and
 * head_bytes describe the listing only. Existing folders change on Update. A matching
 * folder anywhere in mods\ replaces the Workshop folder without ending the subscription.
 * Downloads build a temporary sibling, switched in by the main thread at a safe point. */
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
/* Canonical Workshop folder for a valid id (malloc'd). */
char *sh_ws_release_dir(const char *id);

/* The product's version (product_min is compared with it; "dev" is newer than every release). NULL restores. */
void sh_ws_set_product_version(const char *version);
/* 1 when this product may serve a release that needs `product_min` ("" or NULL: any). */
int  sh_ws_product_ok(const char *product_min);

/* The builder's resolver for release folders (the game's stock check), as the store's builds use. */
void sh_ws_set_resolver(const sh_mb_resolver *resolver);
/* The publishing key that signs account and Workshop requests: 1 with *out, 0 with *why (malloc'd). */
typedef int (*sh_ws_signer_fn)(modnet_signer *out, char **why);
void sh_ws_set_signer(sh_ws_signer_fn fn);
/* Main thread. Both the editor and the menus can activate a finished download.
 * SH_WS_SAFE_NEVER in Play, a lobby or a match. */
#define SH_WS_SAFE_NEVER  0
#define SH_WS_SAFE_MENU   1
#define SH_WS_SAFE_EDITOR 2
void sh_ws_set_safe_point(int (*fn)(void));
/* Main thread at a safe point. Return SH_WS_RESCAN_PENDING to be polled again at a safe point after preparing
 * the index in the background. A nonnegative result completes the swap, -1 asks the player to retry. */
#define SH_WS_RESCAN_PENDING (-2)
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
    int owned;                         /* this computer published a release of it (Edit this mod here) */
    int shadowed;                      /* computed from local descriptors, never persisted */
    sh_ws_release active;
    char head_unit[MODNET_HASH_HEX + 1];
    unsigned long long head_bytes;
    long long head_seq;                /* the newest release the store named */
    char product_min[41];              /* the head's minimum product version */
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
/* Mark entries in `l` whose id matches a mod folder in mods\ (`s->shadowed = 1`). */
void sh_ws_mark_shadows(sh_ws_list *l);

/* Subscribe (from the Workshop view) or unsubscribe. Unsubscribing prunes the folder at the next safe point
 * and schedules a sweep of unused bytes. 1 changed, 0 already so, -1 the record could not be written. */
int  sh_ws_subscribe(const char *id, const char *name);
int  sh_ws_unsubscribe(const char *id);
/* Unsubscribe preview lists the local maps that would lose the installed copy. */
typedef struct sh_ws_impact {
    char *map;                         /* the map's name as My Maps shows it */
    char *local_id;
    char **objects;                    /* each placed object's name as its Toybox row shows it, else its root */
    size_t nobjects;
} sh_ws_impact;
typedef struct sh_ws_impacts { sh_ws_impact *maps; size_t count; } sh_ws_impacts;
void sh_ws_impacts_free(sh_ws_impacts *i);
int  sh_ws_maps_placing(const char *id, sh_ws_impacts *out);

/* ------------------------------------------------------------------ boot and sync */

/* Before indexing, recover interrupted swaps and migrate legacy release folders offline. */
int  sh_ws_boot(void);
/* The active release folders the serving index scans (modserve_index.c's workshop area): `fn` per subscribed mod
 * whose active folder is built. Returns the count. */
typedef void (*sh_ws_folder_fn)(void *context, const char *id, const char *folder);
size_t sh_ws_each_active(sh_ws_folder_fn fn, void *context);

typedef struct sh_ws_sync_stats {
    int linked;                        /* the account's subscriptions were merged */
    size_t merged_in, merged_out;      /* entries the account changed here, and here sent to it */
    size_t heads;                      /* mods the heads request named */
    size_t downloaded_units;           /* missing subscriptions fetched */
    unsigned long long bytes;
    size_t unpublished, removed, too_new;
    int code;                          /* the first network failure, MODNET_OK when none */
} sh_ws_sync_stats;
/* Merge subscriptions and check heads. Only missing, unshadowed installs fetch content. */
int  sh_ws_sync(const modnet_io *io, sh_ws_sync_stats *st);
/* Queue sh_ws_sync on the background lane (one at a time). 1 queued, 0 one runs. */
int  sh_ws_sync_start(void);
int  sh_ws_sync_running(void);
/* Main thread, every frame (apply_engine.c): after a sync, at a safe point, promote what may swap and turn off what
 * was taken down, then the Refresh path. Returns how many entries changed. */
int  sh_ws_poll(void);

/* ------------------------------------------------------------------ the player's choices */

/* Queue an explicit update on the background lane. The main thread applies it in sh_ws_poll. */
int  sh_ws_update_now(const char *id, char **why);
/* Make my own copy: the active release becomes a new mod of the player's own in mods\ under a new salt. */
int  sh_ws_make_copy(const char *id, char **name_out, char **why);
/* Edit this mod here (an author's own mod, sh_ws_sub.owned): the active release becomes the player's folder in
 * mods\ with the same salt, which then serves before the Workshop's (resolution: mods\ > workshop > stand-in). */
int  sh_ws_edit_here(const char *id, char **name_out, char **why);

/* A map published from this computer (modpublish.c, its claim's rows): for each subscribed mod among `salts`, the
 * map's local id and the active release its published copy pins, so the Mods tab can say "uses release 6; release 8
 * is available". 1 recorded, 0 nothing to record, -1 the record could not be written. */
int  sh_ws_note_published(const char *local_id, const char *const *salts, size_t n);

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
 * lacks, then POST /workshop/mods/<salt>/releases. Only a first publication can retry a collision
 * under a new salt (modlibrary.h sh_ms_resalt_folder). Updates preserve the owned mod's identity. */
int  sh_ws_publish(const char *folder, const char *label, const char *notes, const modnet_io *io,
                   sh_ws_publish_result *out, char **why);

/* GET /workshop/mods/<id>: the listing's name (decoded) and state. MODNET_OK, MODNET_E_NOT_FOUND, MODNET_E_BLOCKED. */
int  sh_ws_mod_info(const char *id, char **name, int *listing, const modnet_io *io);
/* GET /workshop/mods/<id>: the listing's full JSON (summary, media gallery, current release; malloc'd). */
int  sh_ws_detail(const char *id, char **json, const modnet_io *io);
/* GET /workshop/mods?q=&cursor=: the store's JSON, as the Mods tab shows it (malloc'd). */
int  sh_ws_browse(const char *query, const char *cursor, char **json, const modnet_io *io);
/* POST /workshop/mods/<id>/media: upload a PNG, JPEG or WebP screenshot (at most SH_WS_MEDIA_MAX_BYTES).
 * Returns 1 on success, 0 on refusal/failure with *why (malloc'd) in player words. */
int  sh_ws_upload_media(const char *id, const char *path, const modnet_io *io, char **why);

/* ------------------------------------------------------------------ the Mods tab */

/* The release currently downloading: 1 with its id, release and bytes, 0 none. */
int  sh_ws_downloading(char id[SH_WS_ID_LEN + 1], long long *seq, unsigned long long *done, unsigned long long *total);
/* One sentence for a subscription's state (malloc'd) and its state word in *state. */
char *sh_ws_state_sentence(const sh_ws_sub *s, const char **state);

#define SH_WS_UI_CHANGE 0   /* the mods worker: subscribe, unsubscribe, update, copy, edit, publish */
#define SH_WS_UI_READ   1   /* the mods worker, nothing in the game changes: list, browse, link, previews */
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
