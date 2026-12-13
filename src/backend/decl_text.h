/* decl_text.h -- bounded structural validation shared by decl file consumers. */
#ifndef BACKEND_DECL_TEXT_H
#define BACKEND_DECL_TEXT_H

#include <stddef.h>

/* Return 1 when `text` is non-empty, contains no embedded NUL, and has balanced
 * braces, quotes, and comments. This is deliberately structural only; DOOM's
 * own decl parser remains the semantic authority. */
int sh_decl_text_well_formed(const unsigned char *text, size_t length);

/* Caller-owned effective edit block from a complete declaration chain, leaf first.
 * Accepts native prepared edit text and source declarations in the same chain. */
char *sh_decl_text_effective_edit(const char *const *layers, const size_t *lengths, size_t count, size_t *length);

/* A placed entity's own decl text from its `prepared` text and its inherit's `inherited` text (may be
 * empty): leaves equal to the inherit's and blocks left empty are dropped, the first statement is kept.
 * Writes tab-indented `key = value;` lines; returns 0 with `out` empty for malformed text or a full `out`. */
int sh_decl_text_own_state(const unsigned char *prepared, size_t prepared_length,
                           const unsigned char *inherited, size_t inherited_length,
                           char *out, size_t capacity, size_t *out_length);

/* 1 when `text` holds at least one value inside its top-level `edit` block: a definition that gives the
 * entities inheriting it state of their own. Malformed or empty text is 0. */
int sh_decl_text_has_edit_state(const unsigned char *text, size_t length);

/* A placed entity's own text after its inherit moves from the definition whose prepared text is `previous`
 * to the one whose text is `next` (either may be empty). Moving to a definition with edit state drops the
 * leaves the entity still shares with `previous`, so the new definition's defaults take their place. Moving
 * to a definition without edit state detaches the entity: everything it held stays, as its own. Leaves equal
 * to `next` are then dropped as in sh_decl_text_own_state, whose result rules apply. */
int sh_decl_text_rebase(const unsigned char *prepared, size_t prepared_length,
                        const unsigned char *previous, size_t previous_length,
                        const unsigned char *next, size_t next_length,
                        char *out, size_t capacity, size_t *out_length);

#endif /* BACKEND_DECL_TEXT_H */
