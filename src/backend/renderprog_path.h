#pragma once
#include <string.h>

static const char *const MP_HEADS[] = {
    "generated/spirv/generated/renderprogs/permutations/", "generated/renderprogs/permutations/",
    "generated/decls/renderprog/", "generated/renderprogs/", "generated/spirv/",
};
#define MP_NHEADS (sizeof MP_HEADS / sizeof MP_HEADS[0])

static inline const char *sh_renderprog_name(const char *path)
{
    for (size_t i = 0; i < MP_NHEADS; ++i) {
        size_t len = strlen(MP_HEADS[i]);
        if (!_strnicmp(path, MP_HEADS[i], len)) return path + len;
    }
    return NULL;
}
