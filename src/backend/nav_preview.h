/* nav_preview.h -- editor-only presentation of accepted navigation surfaces. */
#ifndef SH_NAV_PREVIEW_H
#define SH_NAV_PREVIEW_H
#include "signatures.h"

int sh_nav_preview_install(const sig_result *results, size_t count);
/* The editor thread assembles a complete frame, then publishes it atomically. */
void sh_nav_preview_begin(void *render_world);
void sh_nav_preview_add_line(const float start[3], const float end[3], void *unused);
void sh_nav_preview_publish(void);
void sh_nav_preview_clear(void);

/* 1 while a published set of lines is still being drawn for `world`. A caller
 * that would rebuild the same lines can skip the work while this holds. */
int  sh_nav_preview_published(const void *world);

/* Colour for every line added after this call, until the next one. Each
 * sh_nav_preview_begin resets it to the walkable green. */
void sh_nav_preview_colour(float r, float g, float b);

/* Extended line helper with explicit RGBA and depth-test flag. */
void sh_nav_preview_add_line_ex(const float start[3], const float end[3], const float rgba[4], int depth_test);

/* Play-mode 3D line overlay (isolated from the editor nav preview list).
 * Drained on the Play idRenderWorld through native NavRenderLines with true
 * per-line hardware depth testing on Vulkan and OpenGL. */
int  sh_nav_preview_ready(void);
/* Actual height of the renderer target for the particle job's camera, or 0 when unknown. */
int sh_nav_render_height(const float eye[3]);
void sh_nav_preview_play_begin(void *render_world);
void sh_nav_preview_play_add_line(const float start[3], const float end[3], const float rgba[4], int depth_test);
void sh_nav_preview_play_publish(void);
void sh_nav_preview_play_clear(void);
#endif
