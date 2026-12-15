/* Apply installed builds only to confirmed local input. Published and lobby reads keep their pins. */
#ifndef SH_MODLOCAL_H
#define SH_MODLOCAL_H

#include "modmanifest.h"

/* Replace installed rows and their retired objects in a private copy. The caller owns
 * the mutable row list, the optional edited text and the optional notice (free).
 * On failure discard the list. A NULL prefab name identifies a map. */
int sh_modlocal_prepare(const char *text, size_t len, sh_modmanifest_list *rows, const char *prefab,
                        char **edited, size_t *size, char **notice, char *err, size_t cap);

#endif
