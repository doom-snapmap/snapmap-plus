/* Observer meshes keep the movement rig's complete joint-group table. */
#ifndef SH_PLAYER_SKIN_GROUPS_H
#define SH_PLAYER_SKIN_GROUPS_H
#include <string.h>

/* The stock MD6 text is a bounded resource, with no terminating NUL.
 * Accept its jointGroups section only, never append events or aliases. */
static inline const char *sh_skin_groups(const unsigned char *data, size_t n, int *len)
{
    const char *fallback = "jointGroups { }";
    *len = (int)strlen(fallback);
    if (!data) return fallback;
    for (size_t i = 0; i + 11 < n; i++) {
        if (memcmp(data+i, "jointGroups", 11)) continue;
        size_t j = i + 11;
        while (j < n && strchr(" \t\r\n", data[j]) && data[j]) j++;
        if (j == n || data[j] != '{') break;
        int depth = 0, quoted = 0;
        for (; j < n && data[j] && j-i < 65536; j++) {
            if (quoted && data[j] == '\\') { j++; continue; }
            if (data[j] == '"') quoted = !quoted;
            if (quoted) continue;
            if (data[j] == '{') depth++;
            if (data[j] == '}' && --depth == 0) {
                *len = (int)(j-i+1);
                return (const char *)data+i;
            }
        }
        break;
    }
    return fallback;
}
#endif
