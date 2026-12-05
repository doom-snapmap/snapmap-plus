/* map_carrier.h -- the one place a file carries Snapmap+'s data: one compact root member the engine does not
 * declare, appended last at the root, never in the author's variable table. A saved map, a rawmap and a prefab
 * carry the same member, at one format, with one row shape in "mods" (modmanifest.h):
 *   "snapmap-plus":{"format":3,"mods":[<row>,...],"settings":{"render":"<text>","bounds":"<text>"},
 *       "nav":[{"module":"<category>/<module>","class":"<class>","digest":"<16 hex>","geom":"<16 hex>",
 *               "data":["<base64 chunk>",...]},...]}
 * A prefab's member has "mods" and, in place of the map's parts, "description", "tags" and "summary"; a prefab
 * the engine serialized has comments, so prefab_block.h finds the member there. Every part is optional and
 * unknown parts are ignored; a file with nothing to carry has no member. Format 3 is the only format read or
 * written: a member of another format is malformed, and a map whose member of an earlier format holds anything is
 * refused before it is read (sh_map_old_shape). */
#ifndef SNAPMAP_PLUS_MAP_CARRIER_H
#define SNAPMAP_PLUS_MAP_CARRIER_H

#include <stddef.h>

#define SH_CARRIER_KEY      "snapmap-plus"
#define SH_CARRIER_KEY_LEN  12
#define SH_CARRIER_FORMAT   "3"   /* the member's format: what a write gives it and the only one read */

enum {
    SH_CARRIER_ABSENT    = 0,
    SH_CARRIER_PRESENT   = 1,
    SH_CARRIER_MALFORMED = -1
};

typedef struct sh_carrier_span {
    int    present;
    size_t from, to;           /* the part's value, [from, to) in the text */
} sh_carrier_span;

typedef struct sh_carrier_view {
    int    state;              /* SH_CARRIER_ABSENT, _PRESENT or _MALFORMED */
    int format;                /* A single numeric format, or zero when unknown. */
    unsigned members;          /* root members with the carrier's key */
    size_t cut_from, cut_to;   /* the first such member with its separator */
    size_t value_from, value_to;
    sh_carrier_span mods, settings, nav;
    char   why[96];            /* MALFORMED: what did not read */
} sh_carrier_view;

/* Reads the root of `json`: 1 when it is one JSON object (view filled, ABSENT when it has no member), 0 when
 * not. Two members with the key, a format that is not read, or a part of the wrong type are MALFORMED. */
int sh_carrier_view_read(const char *json, size_t len, sh_carrier_view *view);

/* The part's value span, from a fresh read: 1 present, 0 absent, -1 when the member is malformed. */
int sh_carrier_part(const char *json, size_t len, const char *part, size_t *from, size_t *to);

/* `json` without the member (every one) as a process-heap buffer (HeapFree); NULL when it has none or does not read. */
char *sh_carrier_strip(const char *json, size_t len, size_t *out_len);
char *sh_carrier_strip_view(const char *json, size_t len, const sh_carrier_view *view, size_t *out_len);

enum {
    SH_CARRIER_PART_KEEP   = 0,  /* keep the existing part as read (absent if none) */
    SH_CARRIER_PART_SET    = 1,  /* set the part to value[0..value_len) (raw JSON) */
    SH_CARRIER_PART_REMOVE = 2   /* remove the part */
};

typedef struct sh_carrier_part_op {
    int         op;
    const char *value;
    size_t      value_len;
} sh_carrier_part_op;

typedef struct sh_carrier_put_spec {
    sh_carrier_part_op mods;
    sh_carrier_part_op settings;
    sh_carrier_part_op nav;
} sh_carrier_put_spec;

/* `json` with any subset of ("mods", "settings", "nav") updated in one pass: each part is kept, set to
 * raw JSON, or removed; the member is written compact and last at the root with parts in mods, settings, nav
 * order, and removed when no part is left; a malformed member is replaced when any part is set or removed.
 * Returns a process-heap buffer (HeapFree), or NULL with err "" when the text is already that, else the
 * failure reason. */
char *sh_carrier_put_all(const char *json, size_t len, const sh_carrier_put_spec *spec,
                         size_t *out_len, char *err, size_t err_cap);

/* `json` with the member's `part` ("mods", "settings" or "nav") set to `value` (raw JSON; NULL removes it),
 * other parts kept; the member is removed when no part is left, and a malformed member is replaced. Returns a
 * process-heap buffer (HeapFree), or NULL with err "" when the text is already that, else the failure reason. */
char *sh_carrier_put(const char *json, size_t len, const char *part, const char *value, size_t value_len,
                     size_t *out_len, char *err, size_t err_cap);

/* Iterates a JSON array span; *cursor starts at the '['. 1 with the next element's span, 0 at the end,
 * -1 when malformed. */
int sh_carrier_array_next(const char **cursor, const char *end, const char **elem, size_t *elem_len);

/* The value span of member `key` directly inside the object span [obj, end):
 * 1 found, 0 absent, -1 when the object does not read. */
int sh_carrier_object_member(const char *obj, const char *end, const char *key, const char **value,
                             size_t *value_len);

/* The string body (no quotes, escapes as written) of member `key` directly inside [obj, end): 1 found,
 * 0 absent, -1 when the member is not a string or the object does not read. */
int sh_carrier_object_string(const char *obj, const char *end, const char *key, const char **body,
                             size_t *body_len);

/* One line for the load log ("member: mods, settings, nav" or the malformed reason); empty with no member. */
void sh_carrier_describe(const sh_carrier_view *view, char *out, size_t cap);

/* Tests typed string-variable entries and earlier map members for recognized mod data.
 * A producer version, an empty member or an author's similarly named variable is insufficient. */
enum { SH_MAP_OLD_NONE = 0, SH_MAP_OLD_VARIABLES = 1, SH_MAP_OLD_ROWS = 2, SH_MAP_OLD_FORMAT = 3 };
int sh_map_old_shape(const char *json, size_t len);
int sh_map_old_shape_view(const char *json, size_t len, const sh_carrier_view *view);
#define SH_MAP_OLD_REFUSAL "This map was saved by an earlier Snapmap+; run the Snapmap+ installer to update it."

#endif /* SNAPMAP_PLUS_MAP_CARRIER_H */
