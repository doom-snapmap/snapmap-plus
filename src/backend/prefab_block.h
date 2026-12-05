/* prefab_block.h -- the product's block inside a prefab file: the "snapmap-plus" member a map carries
 * (map_carrier.h: the same key, format and "mods" rows), written after the last engine member, which every reader
 * strips to restore the engine's bytes exactly. A prefab the engine serialized has comments and the Prefabs list
 * reads only a file's end, so the member is found here. Prefabs carrying an earlier "snapmapPlus" key are refused
 * (the installer migrates them to "snapmap-plus" format 3). Pure C, so the backend and the WebView host link it;
 * prefab_mods.c composes and reads the block. */
#ifndef SH_PREFAB_BLOCK_H
#define SH_PREFAB_BLOCK_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SH_PREFAB_BLOCK_KEY         "snapmap-plus"   /* map_carrier.h SH_CARRIER_KEY */
#define SH_PREFAB_BLOCK_FORMAT      3                /* map_carrier.h SH_CARRIER_FORMAT */

/* The part every prefab's block holds and no map's member does: what tells a module prefab's file, which the engine
 * types an idSnapMap, from a map's. */
#define SH_PREFAB_BLOCK_PART        "description"

typedef struct sh_prefab_block_span {
    size_t value_at, value_len;   /* the block's object text */
    size_t cut_at, cut_len;       /* the bytes strip removes (the member and its separator) */
} sh_prefab_block_span;

/* Find the block among the top-level members of a complete JSON object (comments and a UTF-8 BOM are skipped;
 * the last member under SH_PREFAB_BLOCK_KEY wins). Returns 1 found, 0 none, -1 not a complete top-level object. */
int    sh_prefab_block_find(const char *text, size_t len, sh_prefab_block_span *out);

/* Read-only refusal detectors for an earlier top-level "snapmapPlus" member (without reading or rewriting it). */
int    sh_prefab_block_has_earlier(const char *text, size_t len);
int    sh_prefab_block_has_earlier_tail(const char *tail, size_t len);

/* Whether a complete JSON object is a prefab's by its block: 1 when it has a block under SH_PREFAB_BLOCK_KEY that
 * holds SH_PREFAB_BLOCK_PART; 0 when it has none or its member is a map's; -1 not a complete top-level object. A
 * file the engine types idSnapEntityPrefab is a prefab with or without a block. */
int    sh_prefab_block_is_prefab(const char *text, size_t len);

/* The same for the end of a file whose start was not read (the Prefabs list reads a tail of a large file): finds
 * the last SH_PREFAB_BLOCK_KEY member that closes the top-level object. Prefer sh_prefab_block_find on a complete
 * text. */
int    sh_prefab_block_find_tail(const char *tail, size_t len, sh_prefab_block_span *out);

/* Remove the block in place: every member under SH_PREFAB_BLOCK_KEY. Returns the new length (len when there is none
 * or the text is not an object) and NUL-terminates when there is room. */
size_t sh_prefab_block_strip(char *text, size_t len);

/* The text with `block` (a JSON object's text) as its block under the current key: every block there is removed
 * and this one inserted after the last top-level member. malloc'd, NUL-terminated, *out_len set; NULL when not a
 * complete object or out of memory. */
char  *sh_prefab_block_put(const char *text, size_t len, const char *block, size_t block_len, size_t *out_len);

/* Remove every block and line comment outside a string, in place, since the engine's serializer writes one before
 * almost every member and a product-written prefab is plain JSON. Strings are kept byte for byte; an unterminated
 * block comment runs to the end and a line comment keeps its newline. Returns the new length, NUL-terminated. */
size_t sh_prefab_block_strip_comments(char *text, size_t len);

/* The top-level "~type" string's escaped body, copied into out (truncated).
 * Returns 1 when found, 0 when the object has none, -1 not an object. */
int    sh_prefab_block_top_type(const char *text, size_t len, char *out, size_t cap);

/* The one prefab name rule, for the Prefabs tab and the backend: 1 when `name` (UTF-8) is 1 to SH_PREFAB_NAME_MAX
 * bytes, has no control character or any of < > : " / \ | ? *, no leading or trailing space or dot, no "..", no
 * ".meta" ending, and is not a Windows device name (CON, PRN, AUX, NUL, COM0-9, LPT0-9, alone or before an extension). */
#define SH_PREFAB_NAME_MAX 200
int    sh_prefab_block_valid_name(const char *name);


#ifdef __cplusplus
}
#endif

#endif
