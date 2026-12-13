/* script_store.h -- A mod's saved data: store.mod (every map, this mod), store.map (this map, this mod) and
 * store.player (this machine's player, this mod).
 *
 * Each store is a set of keys holding plain values (nil, booleans, numbers, strings and tables of these, at most 8
 * tables deep), kept in memory as canonical JSON text and written as one JSON file per store:
 *
 *   <data folder>\store\<salt>\mod.json
 *   <data folder>\store\<salt>\player.json
 *   <data folder>\store\<salt>\maps\<map id>.json
 *
 * with the content {"version":1,"data":{"<key>":<value>,...}}. A store is read when a script first uses it (a small
 * synchronous read); writes are buffered and made by one worker thread (a temporary file, then a replacing rename) at
 * every map end and every SH_STORE_FLUSH_MS while a store has changes, never on the game thread. Lua never names a
 * path, and a mod reaches only its own salt's files. store.player holds the local player's data on the local machine
 * and no account identifier. The map id is "local-<saved map id>" for a My Maps play or an editor Play, and
 * "item-<published item id>" for a published map (its revisions share one store); a map without either keeps its
 * store.map in memory until the map ends. Pure half builds standalone under SH_SCRIPT_PURE. */
#ifndef SH_SCRIPT_STORE_H
#define SH_SCRIPT_STORE_H

#include <stddef.h>
#include <wchar.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SH_STORE_MOD          0
#define SH_STORE_MAP          1
#define SH_STORE_PLAYER       2
#define SH_STORE_KINDS        3

#define SH_STORE_MOD_CAP      (256u * 1024u)   /* bytes of the written file */
#define SH_STORE_MAP_CAP      (64u * 1024u)
#define SH_STORE_PLAYER_CAP   (256u * 1024u)
#define SH_STORE_KEY_MAX      64u              /* key bytes: printable ASCII without '"' or '\' */
#define SH_STORE_DEPTH_MAX    8                /* tables nested in one value */
#define SH_STORE_MAP_ID_MAX   96u
#define SH_STORE_FLUSH_MS     60000u           /* a changed store is written at least this often */
#define SH_STORE_FILE_MAX     (4u * 1024u * 1024u)  /* a file larger than this is set aside as unreadable */

/* What the store needs from the product. */
typedef struct sh_script_store_ops {
    /* The product's data folder (UTF-16, no trailing separator): 1 when known. */
    int  (*root)(wchar_t *out, size_t cap);
    /* This map's store identity, file-name safe (sh_script_store_pick_map_id): 1 when the map has one. Asked on the
     * script thread at the first store.map use of each map. */
    int  (*map_id)(char *out, size_t cap);
    /* One line for the product log. */
    void (*log)(const char *line);
} sh_script_store_ops;

void sh_script_store_set_ops(const sh_script_store_ops *ops);
/* Adds the store's rows, its opener and its map-end step to the script runtime. Idempotent. */
void sh_script_store_register(void);
/* Asks the writer for every changed store and waits up to wait_ms for it (0: no wait). 1 when no store has unwritten
 * changes at return. */
int  sh_script_store_flush(unsigned wait_ms);
/* Stops the writer after a last flush and forgets every store (tests, process end). */
void sh_script_store_shutdown(void);

/* The map identity rule (pure). `launch` is the hub launch the product noted for the running Play (SH_STORE_LAUNCH_*,
 * NONE when no hub launch is running) and `launch_id` what it named: the saved-map id of a My Maps play, or the
 * published item of a published launch ("" when the launch did not name it). `editor_play` is 1 while the Play was
 * entered from the editor, `edit_local_id` the editor's saved-map id and `lobby_item` the published item of the game
 * lobby the machine is in. In that order of preference, writes "local-<id>" or "item-<id>" (made file-name safe) and
 * returns 1, or returns 0 when the map has no identity. */
enum { SH_STORE_LAUNCH_NONE = 0, SH_STORE_LAUNCH_LOCAL = 1, SH_STORE_LAUNCH_PUBLISHED = 2 };
int  sh_script_store_pick_map_id(int launch, const char *launch_id, int editor_play, const char *edit_local_id,
                                 const char *lobby_item, char *out, size_t cap);
/* "<prefix>-<id>" with every byte outside [A-Za-z0-9_.-] made '_', cut to fit, and an 8-digit hash of the original id
 * appended whenever a byte changed or the id was cut, so two ids never share a name. 1 when written. */
int  sh_script_store_safe_name(const char *prefix, const char *id, char *out, size_t cap);

#ifndef SH_SCRIPT_PURE
/* The product's side: the data folder, the map identity and the log; registers the rows. */
int  sh_script_store_install(void);
/* A hub launch passed its gate (modpublished.c): SH_STORE_LAUNCH_LOCAL with the My Maps map's saved id, or
 * SH_STORE_LAUNCH_PUBLISHED with its published item (NULL: the game lobby's item is used). Read while modscope
 * reports the launch running. */
void sh_script_store_note_launch(int kind, const char *id);
#endif

#ifdef __cplusplus
}
#endif

#endif /* SH_SCRIPT_STORE_H */
