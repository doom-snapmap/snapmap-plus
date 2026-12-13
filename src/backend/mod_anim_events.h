/* Frame commands in authored decls bypass the Lua event policy. */
#pragma once
#include "md6_tokens.h"

static __inline const char *mb_forbidden_anim_event(const char *text, size_t len)
{
    static const char *const blocked[] = {
        "ae_cameraCVarFloat", "ae_cameraCVarString", "ae_setAchievement"
    };
    size_t pos = 0;
    for (;;) {
        md6_token token = md6_next(text, len, &pos);
        if (token.k == MD6_END) return NULL;
        if (token.k != MD6_STR && token.k != MD6_WORD) continue;
        if (token.n < 3 || _strnicmp(token.p, "ae_", 3)) continue;
        for (size_t i = 0; i < sizeof blocked / sizeof blocked[0]; i++)
            if (token.n == strlen(blocked[i]) && !_strnicmp(token.p, blocked[i], token.n))
                return blocked[i];
    }
}
