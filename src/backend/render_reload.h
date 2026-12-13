/* Synchronize a main-thread batch of in-place resource changes with the render backend. */
#ifndef SH_RENDER_RELOAD_H
#define SH_RENDER_RELOAD_H
#include <stddef.h>

typedef struct sh_render_system sh_render_system;
typedef void (*sh_render_sync_fn)(sh_render_system *, unsigned char, unsigned char, unsigned char);
struct sh_render_system { const sh_render_sync_fn *vtable; };

/* Each synchronous pass starts with state 0. A missing renderer leaves the work for a later pass. */
static inline int sh_render_reload_ready(int *state, int on_main, sh_render_system *const *slot)
{
    sh_render_system *renderer;
    if (on_main != 1) return 0;
    if (*state) return *state > 0;
    renderer = slot ? *slot : NULL;
    if (!renderer || !renderer->vtable || !renderer->vtable[16]) {
        *state = -1;
        return 0;
    }
    renderer->vtable[16](renderer, 0, 0, 0);
    *state = 1;
    return 1;
}

#endif
