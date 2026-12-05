/* mp_json.h -- shared JSON DOM tree, canonical serializer, and zero-allocation span cursor.
 *
 * Raw mode (mpj_parse / mpj_dump): members, escaped strings and number text round-trip byte for byte;
 * new values use the engine's map spelling.
 * Decoded mode (mpj_parse_decoded / mpj_dump_canonical): strings and object keys are decoded to UTF-8
 * bytes with exact byte lengths (preserving embedded NULs); canonical output sorts keys lexicographically
 * and validates plain integer or fixed-decimal numbers.
 * Span cursor (mpj_cursor): zero-allocation streaming walker over pre-validated JSON text.
 * Pure C; no Windows or engine dependencies. */
#ifndef SH_MP_JSON_H
#define SH_MP_JSON_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MPJ_MAX_DEPTH 96

typedef enum mpj_type { MPJ_NULL, MPJ_BOOL, MPJ_NUM, MPJ_STR, MPJ_ARR, MPJ_OBJ } mpj_type;

typedef struct mpj {
    mpj_type     type;
    int          b;          /* MPJ_BOOL */
    char        *text;       /* MPJ_NUM: number text; MPJ_STR: escaped body (mpj_parse) or decoded UTF-8 (mpj_parse_decoded) */
    size_t       len;        /* byte length of text (exact even with embedded NUL in decoded strings) */
    struct mpj **items;      /* MPJ_ARR / MPJ_OBJ values */
    char       **keys;       /* MPJ_OBJ: key bodies, parallel to items */
    size_t      *klens;      /* MPJ_OBJ: byte lengths of keys[i], parallel to keys */
    int          n, cap;
} mpj;

/* Parse len bytes preserving escaped string/key bodies verbatim. NULL on any syntax error, trailing data or OOM. */
mpj  *mpj_parse(const char *s, size_t len);
/* Parse len bytes decoding strings and keys to UTF-8 (handles \uXXXX and UTF-16 surrogate pairs, rejects lone
 * surrogates and unescaped control chars, preserves embedded NULs in len/klens). Nesting past max_depth (0 uses
 * MPJ_MAX_DEPTH) is refused. NULL on any syntax error, trailing data or OOM. */
mpj  *mpj_parse_decoded(const char *s, size_t len, unsigned max_depth);
void  mpj_free(mpj *v);
mpj  *mpj_clone(const mpj *v);

/* Compact text from a raw (escaped) tree, NUL-terminated, malloc-owned; *len excludes the NUL. NULL on failure. */
char *mpj_dump(const mpj *v, size_t *len);

/* Canonical compact text from a decoded tree: keys sorted lexicographically by raw bytes, no whitespace,
 * strings escaped, integer or fixed-decimal numbers verbatim ("-0" -> "0"). On a non-plain number, copies the
 * offending number text into bad_num[bad_cap] (if non-NULL) and returns NULL. Caller frees result with free(). */
char *mpj_dump_canonical(const mpj *v, size_t *len, char *bad_num, size_t bad_cap);

/* 1 when s[0..n) is -?(0|[1-9][0-9]*) with 1..15 digits (exact in a double). */
int   mpj_is_plain_int(const char *s, size_t n);
/* 1 when s[0..n) is a plain integer followed by '.' and 1..17 fraction digits (no exponent). */
int   mpj_is_plain_decimal(const char *s, size_t n);

mpj  *mpj_new(mpj_type t);
mpj  *mpj_new_int(long long v);
mpj  *mpj_new_float(double v);
/* raw is an already escaped string body (no quotes). */
mpj  *mpj_new_str(const char *raw);

/* Object member by key (exact byte match; NUL-safe against klens), or NULL. */
mpj  *mpj_get(const mpj *obj, const char *key);
/* Replace a member's value in place (freeing the old one) or append it. Takes
 * ownership of v. 0 on allocation failure (v is freed). */
int   mpj_set(mpj *obj, const char *key, mpj *v);
/* Remove a member by key (freeing its key and value); returns 1 when present. */
int   mpj_drop(mpj *obj, const char *key);
/* Append to an array; takes ownership. 0 on failure (v is freed). */
int   mpj_push(mpj *arr, mpj *v);
/* Append (key, klen, v) directly to an object without duplicating key or checking for duplicates.
 * Does not free key or v on allocation failure. Returns 1 on success, 0 on failure. */
int   mpj_obj_append(mpj *obj, char *key, size_t klen, mpj *v);

/* Numeric value; 0 for a non-number. */
double    mpj_num(const mpj *v);
long long mpj_int(const mpj *v);
int       mpj_is_num(const mpj *v);
/* 1 when v is a string whose text equals s (NUL-safe). */
int       mpj_str_is(const mpj *v, const char *s);

/* ------------------------------------------------------------------ streaming span cursor */

/* Zero-allocation cursor over pre-validated JSON bytes [p, e). */
typedef struct mpj_cursor { const char *p, *e; } mpj_cursor;

const char *mpj_ws(const char *p, const char *e);
const char *mpj_skip_string(const char *p, const char *e);
const char *mpj_skip_value(const char *p, const char *e);
/* Enter container at c->p ('{' or '['). Returns 1 if entered. */
int         mpj_enter(mpj_cursor *c, char open);
/* Advance to the next element; returns 0 at the container's end (closing delimiter consumed). */
int         mpj_next(mpj_cursor *c, char close);
/* Decode a quoted JSON string token s[0..len) into UTF-8 bytes in out[cap] (NUL-terminated when out && cap > len).
 * Sets *out_len to decoded byte length. Returns 1 on valid string, 0 on syntax/surrogate error. */
int         mpj_decode_str(const char *s, size_t len, char *out, size_t cap, size_t *out_len);
/* Read an object member: decoded key into key[cap] (key[0] = 0 when key does not fit) and raw value span [v, ve). */
int         mpj_member(mpj_cursor *c, char *key, size_t cap, const char **v, const char **ve);
/* Parse a JSON number span [v, ve) into *out; returns 1 on exact parse. */
int         mpj_parse_num(const char *v, const char *ve, double *out);

#ifdef __cplusplus
}
#endif

#endif
