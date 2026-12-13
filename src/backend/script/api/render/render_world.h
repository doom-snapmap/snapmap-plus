#ifndef SH_RENDER_WORLD_H
#define SH_RENDER_WORLD_H
#include <stdint.h>

typedef struct sh_render_engine {
    void *(*game)(void);
    unsigned area_offset;
    void *(*decl_list)(const char *, void **);
    unsigned char ***store;
    void (*global_set)(void *, void *, const float *);
    void (*active)(void *, int);
    void (*snap_on)(void *, unsigned char);
    void (*snap_intensity)(void *, float);
    void (*light_enable)(void *);
    void (*light_disable)(void *);
    void (*light_power)(void *, float);
    void (*poi_set)(void *, int *, void *);
} sh_render_engine;

void sh_render_register(const sh_render_engine *engine);
#ifndef SH_SCRIPT_PURE
void sh_render_install(const uint8_t *base);
#endif
#endif
