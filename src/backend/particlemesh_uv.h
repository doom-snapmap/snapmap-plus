#ifndef SNAPMAP_PLUS_PARTICLEMESH_UV_H
#define SNAPMAP_PLUS_PARTICLEMESH_UV_H

#include <stdint.h>

/* texAnimationGPU.startFrame is unused on CPU stages. The cooker opts in with INT16_MIN. */
#define SH_MESH_UV_MARKER_OFFSET 0x604
#define SH_MESH_UV_VERTEX_BYTES 48

int sh_mesh_uv_asked(const uint8_t *stage);
/* 1 on success, 2 if a UV exceeds the native draw format, 0 if the atlas is unavailable. */
int sh_mesh_uv_apply(const uint8_t *stage, const uint8_t *source, uint8_t *draw, int count,
                     const uint8_t *quad, const uint16_t texture_size[2]);

#endif
