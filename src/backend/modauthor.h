/* modauthor.h -- the mod folder an author writes, and the engine names it stands for (docs/architecture.md, "The mod
 * folder"). Pure text and path work. A name beginning with one of the mod's folders is the mod's (`materials/body`
 * -> `mods/<salt>/body`), every other name is DOOM's, and `native:<name>` names DOOM's own where it begins like
 * a mod folder. */
#ifndef SNAPMAP_PLUS_MODAUTHOR_H
#define SNAPMAP_PLUS_MODAUTHOR_H

#include <stddef.h>
#include "strkeys.h"

/* The folder that holds DOOM's own files the mod changes, at DOOM's own paths. */
#define SH_MA_NATIVE "native/"

/* Map rules (docs/authoring.md, "Map rules"): rules/<rule>/ holds the mod's folders (native/, scripts/, decls/, any
 * other) for whole-map behavior a mapper turns on per map, and an optional rules/<rule>/rule.json
 * {"name": "...", "description": "..."}. A file there stands for the same engine name as the same path outside
 * rules/<rule>/. <rule> is lower-case letters, digits and dashes, at most SH_MA_RULE_MAX characters. */
#define SH_MA_RULES_DIR "rules"
#define SH_MA_RULE_JSON "rule.json"
#define SH_MA_RULE_MAX  40
/* 1 when the n bytes at s are a rule's name. */
int sh_ma_rule_slug(const char *s, size_t n);
/* 1 when the author path `path` is a file of a map rule's folder, with the rule's name in id (cap bytes; may be NULL). */
int sh_ma_rule_of(const char *path, char *id, size_t cap);

/* The engine request path of the author path `path` (relative to the mod folder, any case) of the mod with `salt`.
 * Returns 1 with *request (malloc'd, lower case); 0 with *cause (malloc'd sentence) when no folder takes the path,
 * or 0 with *cause NULL for a file beside mod.json. */
int sh_ma_request(const char *salt, const char *path, char **request, char **cause);

/* Short binary name of an authored static mesh, borrowed from its cooked request, or NULL. */
const char *sh_ma_static_model_alias(const char *request);

/* The author path of an engine request of the mod with `salt` (the inverse of sh_ma_request), malloc'd; a request
 * of DOOM's own is native/<request>. NULL only when out of memory. */
char *sh_ma_path(const char *salt, const char *request);

/* A mod carries no shader files: Snapmap+ serves every render program of DOOM's campaign and of SnapMap itself, and
 * the build of a mod folder ignores any the folder holds (docs/authoring.md, "Shaders").
 * sh_ma_shader_request: 1 when the engine request (any case) is a render program's file: its decl
 * (generated/decls/renderprog/), its cooked stages and permutations (generated/renderprogs/), their SPIR-V
 * (generated/spirv/) or an include (decls/renderprogs/).
 * sh_ma_shader_file: 1 when the file at `path` below a mod folder (any case, '/' or '\', inside rules/<rule>/ or
 * not) is one: anything in programs/ or decls/renderprog/, and a file at one of those requests under native/ or
 * at the folder's top. */
int sh_ma_shader_request(const char *request);
int sh_ma_shader_file(const char *path);

/* 1 when the top-level folder `name` (no '/', any case) is one of the mod folder's own folders. */
int sh_ma_folder(const char *name, size_t n);

/* The engine name for the name at `name` (n bytes) when it begins with a folder of the mod ("materials/body" ->
 * "mods/<salt>/body") or with native: ("native:art/x" -> "art/x"); malloc'd. NULL when the name is the game's as written
 * (or out of memory). */
char *sh_ma_engine_name(const char *salt, const char *name, size_t n);

/* The engine name of one of the mod's own sounds, as a printf format taking the salt, the sound's name below
 * sounds/ (lower case, no extension) and the salt again: "a/roar" is "mods/<salt>/a/roar_<salt>". The namespace
 * ends the last part, because the game posts a sound decl as the Wwise event play_<last part>
 * (sh_ma_engine_name gives the same name for "sounds/a/roar"). */
#define SH_MA_SOUND_NAME "mods/%s/%s_%s"

/* Whether `key` (n bytes) is one of the mod's own strings keys: the caller's list (sh_ma_string_keys). */
typedef int (*sh_ma_key_fn)(void *ctx, const char *key, size_t n);
/* What a strings key names as its author wrote it, and the name it holds (strkeys.h sh_strkey_author): the mod's
 * own string, an edit of the row #str_<name>, or an edit of the row #<name>. */
typedef int (*sh_ma_game_key_fn)(const char *key, size_t n, const char **name, size_t *name_len);

/* Rewrites a decl text (or any text but a script) with every mod name as the engine names it: folder names,
 * native:<name>, and #str_<key> for a key own_key answers. Returns the new malloc'd text (*out_len its length),
 * or NULL when nothing changes (or out of memory: *out_len is then (size_t)-1). */
char *sh_ma_text(const char *salt, const char *text, size_t len, sh_ma_key_fn own_key, void *ctx, size_t *out_len);

/* The author's part of mod.json as the engine names it: sh_ma_text on every string, and every key of a `strings`
 * language object in the one spelling the string layer reads (strids.c): the mod's own <salt>_<name> ("#str_<name>"
 * and "<name>" are one key), an edit of the row #str_<name> as <name>, an edit of the row #<name> as #<name>
 * (is_game_key classifies; "swf_x" for the game's "#swf_x" becomes "#swf_x"). Same return as sh_ma_text. */
char *sh_ma_json(const char *salt, const char *text, size_t len, sh_ma_game_key_fn is_game_key, size_t *out_len);

/* sh_ma_json's strings keys back to the author's spelling (<salt>_<key> -> <key>); same return as sh_ma_text. */
char *sh_ma_json_author_keys(const char *salt, const char *text, size_t len, size_t *out_len);

/* The mod's own strings keys in mod.json's author text (every key of a `strings` language object that is_game_key
 * classes as the mod's own, each as its name: no "#str_"), sorted, without duplicates: *keys malloc'd array of
 * malloc'd strings, *count. 1, or 0 when out of memory. Free with sh_ma_keys_free. */
int sh_ma_string_keys(const char *text, size_t len, sh_ma_game_key_fn is_game_key, char ***keys, size_t *count);
void sh_ma_keys_free(char **keys, size_t count);
/* The first string one `strings` language object gives twice, under two spellings of its key ("#str_<name>" beside
 * "<name>", "#swf_x" beside "swf_x"; keys compare without case): the row it names, malloc'd ("#str_<name>",
 * "#swf_x"). NULL when every key is a string of its own. */
char *sh_ma_string_twice(const char *text, size_t len, sh_ma_game_key_fn is_game_key);
/* own_key for sh_ma_text over a sorted key list; ctx is an sh_ma_keys. */
typedef struct sh_ma_keys { char **keys; size_t count; } sh_ma_keys;
int sh_ma_keys_has(void *ctx, const char *key, size_t n);

/* The refusal sentence (malloc'd; NULL out of memory) for a file at `path` that is in none of the mod's folders:
 * `dooms` 1 when DOOM holds a file at that path (move it to native/ or delete it), 0 to list the folders. */
char *sh_ma_outside_cause(const char *path, int dooms);
/* The sentence listing the folders, each with an example. */
const char *sh_ma_kind_list(void);

/* The author path an engine path stands for as one of the mod's own files (no salt in it: "generated/decls/entitydef/
 * ai/x.decl" -> "entities/ai/x.decl"), for saying where a file belongs; NULL when no folder takes it (or out of
 * memory). */
char *sh_ma_kind_path(const char *request);

#endif /* SNAPMAP_PLUS_MODAUTHOR_H */
