/* Exact source geometry for a focused Assets viewer. All work runs off the game thread. */
#ifndef SH_ASSET_EXPLORER_SCENE_H
#define SH_ASSET_EXPLORER_SCENE_H

#include "asset_inspect.h"

#ifdef __cplusplus
extern "C" {
#endif

int sh_explorer_scene(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap);
void sh_explorer_shutdown(void);

/* Visits the Isolate result, including reconstructed faces. Vertices are
 * borrowed 48-byte cooked records, clockwise, valid during this call only.
 * Use offset 12 or 32 for the material UV. Return zero to stop. Do not reenter the scene. */
typedef int (*sh_explorer_face_fn)(void *ctx, const char *material, const unsigned char *a,
                                  const unsigned char *b, const unsigned char *c, unsigned uv_offset);
int sh_explorer_faces(const sh_asset_request *req, sh_explorer_face_fn fn, void *ctx,
                      char *why, size_t why_cap);

#ifdef __cplusplus
}
#endif
#endif
