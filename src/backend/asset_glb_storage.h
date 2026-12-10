/* Storage for model exports. Resolved PNGs are staged one at a time and the
 * finished GLB is published only after all its referenced bytes are available. */
#pragma once
#include <windows.h>
#include <stdint.h>
#include "sha256.h"

typedef struct sh_glb_images {
    wchar_t target[4096], staging[4096];
    char companion[96];
    size_t *lengths;
    unsigned count, capacity;
    uint64_t padded_size;
    sh_sha256 digest;
} sh_glb_images;

int sh_glb_images_init(sh_glb_images *s, const wchar_t *target, unsigned capacity);
int sh_glb_stage_png(sh_glb_images *s, const void *png, size_t n);
int sh_glb_companion_name(sh_glb_images *s);
int sh_glb_publish(sh_glb_images *s, const char *json, size_t json_len,
                   const void *geometry, size_t geometry_len, int embed_images);
void sh_glb_images_free(sh_glb_images *s);
