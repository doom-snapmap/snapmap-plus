/* Reflection for mod scripts: walks a path such as "aiEditable.staggerEnabled" or "inventory[2].ammo" through the
 * game's own type tables, so no field offset is written into Snapmap+. The walk is pure: the host supplies the
 * types and reads memory; a path is dotted names with [n] after a list or array (the first element is [1]).
 *
 * Kinds of value a path can end in:
 *   BOOL INT UINT FLOAT DOUBLE   numbers (size bytes at addr; for a bit field, bit_width bits from bit_shift)
 *   ENUM      a named enum (int at addr); `type` is the enum
 *   STR       an idStr at addr
 *   STRUCT    a reflected class at addr; `type` is the class
 *   POINTER   a pointer at addr to `type` (a decl, an entity, another class)
 *   REF       an idManagedClassPtr < T > at addr (an entity by spawn id)
 *   LIST      an idList / idStaticList header at addr of `type` elements
 *   ARRAY     `count` elements of `type` in place (T x[N], idArray < T , N >)
 *   OPAQUE    a type the engine does not reflect (bytes only) */
#ifndef SH_SCRIPT_REFLECT_H
#define SH_SCRIPT_REFLECT_H

#include <stddef.h>
#include <stdint.h>

typedef struct sh_rf_field {
    const char *type;      /* "float", "idVec3", "idList < idStr , TAG_IDLIST , false >", "gameTeam_t" */
    const char *ops;       /* "", "*", "[4]" */
    const char *name;
    uint32_t offset;       /* from the start of the object */
    uint32_t size;         /* a bit field: minus its width in bits, with offset 0 */
    const void *getter;    /* a bit field's accessors (the record's +0x30 and +0x38): value get(object) and */
    const void *setter;    /* set(object, value), straight-line code over the object; NULL for any other field */
} sh_rf_field;

typedef struct sh_rf_host {
    void *ctx;
    /* 1 with the size when `type` is a reflected class. */
    int (*class_size)(void *ctx, const char *type, uint32_t *size);
    /* The class's superclass, NULL or "" at a root. */
    const char *(*class_super)(void *ctx, const char *type);
    /* The index-th field the class itself declares; 0 past the last. */
    int (*class_field)(void *ctx, const char *type, uint32_t index, sh_rf_field *out);
    /* 1 when `type` is an enum; with `member`, 1 and its value when it has that member. */
    int (*enum_value)(void *ctx, const char *type, const char *member, long long *value);
    /* The member of `type` with that value, NULL when none. */
    const char *(*enum_name)(void *ctx, const char *type, long long value);
    /* Copy n bytes at addr; 0 when unreadable. */
    int (*read)(void *ctx, const void *addr, void *out, size_t n);
    /* The object a reference at addr names and its own class (not the declared one); 0 when it names none. */
    int (*follow_ref)(void *ctx, const void *addr, const char *declared, const void **object, const char **cls);
    /* The own class of the object a pointer of declared type `declared` points at; NULL keeps the declared one. */
    const char *(*object_class)(void *ctx, const void *object, const char *declared);
    const void *(*body_clip)(void *ctx, const void *physics, uint32_t bounds_offset);
} sh_rf_host;

enum {
    SH_RF_NONE, SH_RF_BOOL, SH_RF_INT, SH_RF_UINT, SH_RF_FLOAT, SH_RF_DOUBLE, SH_RF_ENUM, SH_RF_STR,
    SH_RF_STRUCT, SH_RF_POINTER, SH_RF_REF, SH_RF_LIST, SH_RF_ARRAY, SH_RF_OPAQUE
};

/* Where a path ended. `type` and `elem_ops` are owned text (sh_rf_loc_free). */
typedef struct sh_rf_loc {
    int kind;
    const uint8_t *addr;
    uint32_t size;         /* bytes of the value; one element's for LIST and ARRAY (0 when unknown) */
    uint32_t count;        /* ARRAY: its elements */
    char *type;            /* the class, enum, pointee or element type */
    char *elem_ops;        /* LIST and ARRAY: the element's "*" when the elements are pointers */
    uint8_t bit_shift;     /* a bit field (BOOL, INT or UINT): its bits in the `size` bytes at addr */
    uint8_t bit_width;     /* 0 for any other value */
} sh_rf_loc;

void sh_rf_loc_free(sh_rf_loc *loc);

/* Where a field of the object at `object` is: classify for an ordinary field; for a bit field, the place its
 * accessors' code reads and writes (sh_rf_bits_decode, over code bytes read through the host). 1 with it, 0 with
 * err; a bit field whose place cannot be shown is refused, never read at its record's offset. */
int sh_rf_field_place(const sh_rf_host *h, const uint8_t *object, const sh_rf_field *f, sh_rf_loc *out, char *err,
                      size_t err_cap);

/* A bit field's place, read from its accessors: both are run on a model of the object's memory (never in the game),
 * the getter for which bits of which bytes it reads and whether it sign-extends, the setter for which bits it
 * changes. They must agree, the field must be `width` contiguous bits in one 1, 2, 4 or 8 byte unit at a
 * non-negative displacement, and the code may use only registers and [rcx + d]. `result_bytes` is the size of the
 * declared type (the getter's result). 1 with the place. */
typedef struct sh_rf_bits { uint32_t at; uint8_t unit, shift, width, is_signed; } sh_rf_bits;
int sh_rf_bits_decode(const uint8_t *getter, size_t getter_len, const uint8_t *setter, size_t setter_len,
                      uint32_t width, uint32_t result_bytes, sh_rf_bits *out);

/* A bit field's value in its unit (the `size` bytes at addr, little-endian), the unit holding a new value, and
 * whether a value fits the field. */
long long sh_rf_bits_value(const sh_rf_loc *loc, uint64_t unit);
uint64_t sh_rf_bits_with(const sh_rf_loc *loc, uint64_t unit, long long value);
int sh_rf_bits_fits(const sh_rf_loc *loc, long long value);

/* What a field of type `type` with qualifier `ops` and size `size` is, at addr. 1, or 0 when memory ran out. */
int sh_rf_classify(const sh_rf_host *h, const char *type, const char *ops, uint32_t size, const uint8_t *addr,
                   sh_rf_loc *out);

/* The field `name` of class `cls` (its own or an ancestor's): 1 with it. */
int sh_rf_find_field(const sh_rf_host *h, const char *cls, const char *name, sh_rf_field *out);

/* Walk `path` from the object at `object` of class `cls`: 1 with where it ends, 0 with err naming the failed
 * part. An empty path ends at the object itself (STRUCT). */
int sh_rf_resolve(const sh_rf_host *h, const void *object, const char *cls, const char *path, sh_rf_loc *out,
                  char *err, size_t err_cap);

/* The same walk, also reporting the last pointer step into an object `is_anchor` accepts (one that outlives the
 * map, such as a decl): that object, its class (owned text), and `at`, the offset in `path` where the rest
 * begins. With no such step `anchor->object` is NULL. */
typedef struct sh_rf_anchor { const void *object; char *cls; size_t at; } sh_rf_anchor;
int sh_rf_resolve_anchored(const sh_rf_host *h, const void *object, const char *cls, const char *path,
                           int (*is_anchor)(const char *cls), sh_rf_loc *out, sh_rf_anchor *anchor, char *err,
                           size_t err_cap);

/* The element `index` of a LIST or ARRAY: 1 with its place, 0 with err. */
int sh_rf_element(const sh_rf_host *h, const sh_rf_loc *list, uint32_t index, sh_rf_loc *out, char *err, size_t err_cap);

/* How many elements a LIST or ARRAY holds; -1 when unreadable. */
long long sh_rf_count(const sh_rf_host *h, const sh_rf_loc *list);

typedef struct sh_rf_bounds_layout {
    uint32_t physics, bounds;
    int ready;
} sh_rf_bounds_layout;

/* The active primary collision model's local box. The layout belongs to this type table. */
int sh_rf_bounds(const sh_rf_host *h, sh_rf_bounds_layout *layout, const void *entity, float mins[3], float maxs[3]);

/* idList / idStaticList header and idManagedClassPtr layout (both renderers). */
#define SH_RF_LIST_PTR     0x00u
#define SH_RF_LIST_NUM     0x08u
#define SH_RF_REF_SPAWN_ID 0x00u

#endif
