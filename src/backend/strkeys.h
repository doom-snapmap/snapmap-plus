/* strkeys.h -- how a mod's strings keys name rows of the game's string table. The table's keys are whole names
 * that begin with '#': "#str_<name>" for most, and other prefixes the game ships ("#swf_...", "#dlc_...",
 * "#font_...", "#snap_..."). A key that names a string the game's table (strkeys_game.h, every prefix, every
 * language) or the baked set (strids_baked.h) defines is a string edit and keeps that name; every other key is the
 * mod's own and takes its "<salt>_" prefix. Pure, no engine calls; keys compare without case. */
#ifndef SNAPMAP_PLUS_STRKEYS_H
#define SNAPMAP_PLUS_STRKEYS_H

#include <stddef.h>

/* What a strings key names, as its author wrote it (sh_strkey_author). */
enum {
    SH_STRKEY_OWN = 0,   /* the mod's own string: the engine's row is #str_<salt>_<name> */
    SH_STRKEY_STR = 1,   /* an edit of the row #str_<name> */
    SH_STRKEY_RAW = 2    /* an edit of the row #<name>: a key the game does not spell #str_ */
};

/* Reads one strings key as its author wrote it and answers its class with the name it holds (a part of `key`):
 *   "#str_<name>"   the row #str_<name>: an edit when the game or the product defines it, else the mod's own <name>
 *   "#<name>"       the row #<name>, whole: an edit (the game's "#swf_guis_bfgmarq3", or a row of that exact name)
 *   "<name>"        an edit of #str_<name> when that is defined, else of #<name> when the game defines that
 *                   ("swf_guis_bfgmarq3"), else the mod's own <name>
 * The game defines no pair of rows #str_<name> and #<name>, so the bare spelling is never ambiguous. */
int sh_strkey_author(const char *key, size_t n, const char **name, size_t *name_len);

/* 1 when a strings key as the engine is handed it (modauthor.h sh_ma_json: "<name>" for the row #str_<name>,
 * "#<name>" for a whole key, "<salt>_<name>" for the mod's own) is a string edit, else 0. */
int sh_strkey_is_edit(const char *key, size_t n);

/* Look up a language-table member under the engine's case-insensitive name. */
struct sh_json_object;
const char *sh_strkey_value(const struct sh_json_object *table, const char *key);

#endif
