/* Pins a map's local rows to units: each root a row names (a placed object, an asset an entity's edit names, the
 * map root) gets its unit, and every row of a mod with a map unit carries that unit too (modunit.h). For
 * publishing, export and editor sound selection. */
#ifndef SNAPMAP_PLUS_MODPIN_H
#define SNAPMAP_PLUS_MODPIN_H

#include <stddef.h>
#include "modunit.h"

struct sh_modmanifest_row;
struct sh_modmanifest_list;

/* The built folder serving a local row on this machine (absolute path, malloc'd), or NULL when none does. The default
 * asks the serving index (modserve.h sh_modserve_row_build) and the mods root (modlibrary.h sh_ms_root). */
typedef char *(*sh_modpin_folder_fn)(void *context, const struct sh_modmanifest_row *row);
/* A placed module's decl text (malloc'd, its length in *len), or NULL: the default reads what the serving index
 * serves for the request. */
typedef char *(*sh_modpin_read_fn)(void *context, const char *request, size_t *len);

void sh_modpin_set_folder(sh_modpin_folder_fn fn, void *context);
void sh_modpin_set_read(sh_modpin_read_fn fn, void *context);
/* The game's files for the units' pointers (modunit.h sh_unit_game_fn). The default reads the installed game
 * (modstock.h) and the product's own container (modprog.h, source "snapmapplus"). */
void sh_modpin_set_game(sh_unit_game_fn fn, void *context);

/* Worker only. Prime this exact local build's editor bank selections without calling the game. */
int sh_modpin_prepare_banks(const char *salt, const char *build);

/* Visit the bank paths of each placed root and its support, or the whole-map selection.
 * The editor uses the local graph. An untraceable root falls back to every bank of the build. */
typedef void (*sh_modpin_bank_fn)(void *context, const char *path);
/* Toybox hints must never trace a cold graph or fall back to an entire pack. */
void sh_modpin_preview_banks(const char *build, const char *root, sh_modpin_bank_fn visit, void *context);
int sh_modpin_row_banks(const struct sh_modmanifest_row *row, const char *build, sh_modpin_bank_fn visit, void *context);
/* Whole-map requests withdrawn in the editor for a local row without explicit map use
 * and in Play alike. 1 with *off and *count (sh_modpin_view_free); 0 with *why (malloc'd). */
int  sh_modpin_row_rule_view(const struct sh_modmanifest_row *row, const char *build, char ***off, size_t *count,
                             char **why);
/* The Play view of a local row (modserve.h sh_modserve_view): the requests of the files of the row's build `build`
 * outside the placed objects, automatic support and any whole-map selection
 * (sh_unit_view; no unit is made and no
 * file read that a walk of the build has read). 1 with *off and *count (sh_modpin_view_free); 0 with *why (malloc'd)
 * when no built folder of that build serves the row here or a file the closure reads is no longer the build's: the
 * row then serves its whole folder. */
int  sh_modpin_row_view(const struct sh_modmanifest_row *row, const char *build, char ***off, size_t *count, char **why);
void sh_modpin_view_free(char **off, size_t count);
/* The default game reader, for tools that pin as the product does. */
int  sh_modpin_game_installed(void *context, const char *request, char sha256[SH_MB_HASH_HEX + 1], char *source,
                              size_t cap);

#define SH_MODPIN_PINNED   1   /* the row names units */
#define SH_MODPIN_UNPROVED 2   /* the folder is here and a root's unit did not prove (a file changed since the mod
                                * was built): an export's row stays local; a publish names the root unavailable */
#define SH_MODPIN_ABSENT   3   /* no built folder here serves the row: it stays local */
#define SH_MODPIN_UNUSED   4   /* obsolete map selection without any placement */

typedef struct sh_modpin_row_result {
    char salt[16];
    int state;                /* SH_MODPIN_* */
    size_t units;             /* units the row names */
    unsigned long long bytes; /* their carried bytes, each distinct file once */
    char *why;                /* not pinned: the reason, for the log (malloc'd) */
} sh_modpin_row_result;

typedef struct sh_modpin_result {
    sh_modpin_row_result *rows;   /* one per local row met, in row order */
    size_t count;
} sh_modpin_result;
void sh_modpin_result_free(sh_modpin_result *r);

/* Pin every local row of `rows` in place (see above). `map_json` is the map text the rows belong to (for the module
 * records). `content_root` is where the manifests go (the profile's cache/content folder; NULL: the cache's own,
 * modcache.h sh_cache_root). Returns the rows pinned, -1 when memory ran out or a manifest could not be written
 * (nothing is half-pinned: the rows are as they were). `out` (optional) says what happened per row. */
int  sh_modpin_rows(struct sh_modmanifest_list *rows, const char *map_json, size_t len, const char *content_root,
                    sh_modpin_result *out);

/* Whether the installed version of a pinned row's mod would change what the row serves: 1 when one of its roots'
 * units computed from the installed build differs from the pinned one, counting a root the installed build lacks
 * and a map unit the row does not name; 0 when all are the same; -1 when no built folder of the salt is here or
 * the row is not pinned. Units are remembered by build and root. Any thread. */
int  sh_modpin_row_differs(const struct sh_modmanifest_row *row);

/* Add the map unit to a pin after proof. 1 changed, 0 already on, -1 failed. */
int sh_modpin_enable_map(const char *salt);

/* One row (the same rules): an export, which carries every root the mod has or nothing. Returns SH_MODPIN_* or -1. */
int  sh_modpin_row(struct sh_modmanifest_row *row, const char *map_json, size_t len, const char *content_root,
                   sh_modpin_row_result *out);

/* One row for a publish: a root with no unit (the installed build lacks it, or its unit did not prove) is frozen
 * in the row as unavailable, so the map publishes and a player sees a stand-in for it. */
int sh_modpin_publish_row(struct sh_modmanifest_row *row, sh_modpin_row_result *out);
void sh_modpin_record_modules(struct sh_modmanifest_row *row, const char *map_json, size_t len);

/* Restore an incomplete pin from the installed build when it carries every root.
 * Returns 1 after replacing the pin. For editor reads and portable exports only. */
int sh_modpin_restore_installed(struct sh_modmanifest_row *row);

#endif
