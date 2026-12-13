/* Build 13954591, both renderers. Only copied values cross the Lua boundary. */
#ifndef SH_SCRIPT_PHYSICS_H
#define SH_SCRIPT_PHYSICS_H
#include <windows.h>
#include <math.h>
#include <string.h>
#include "../../script_api_common.h"
#include "../../script_internal.h"

typedef struct ph_contact {
    int type;
    float point[3], normal[3], distance, separation;
    uint32_t contents, surface_flags;
    int surface_type, feature, trace_feature;
    uint32_t spawn_id;
    int physics_id, body, self;
    unsigned char flags, color[3];
} ph_contact;

typedef struct ph_trace {
    float fraction, end[3], axis[9];
    ph_contact contact;
} ph_trace;
typedef char ph_trace_layout[sizeof(ph_trace) == 128 && sizeof(ph_contact) == 76 ? 1 : -1];

typedef struct ph_rotation {
    float origin[3], axis[3], degrees, matrix[9];
    int valid;
} ph_rotation;

typedef struct ph_query {
    float start[3], end[3], bounds[6], axis[9];
    ph_rotation rotation;
    uint32_t mask;
    const uint32_t *ignore;
    int count, box, rotate, contents;
} ph_query;

typedef struct ph_surface {
    int type;
    uint32_t flags, contents;
} ph_surface;

/* The adapter is replaceable by the offline suites. */
typedef struct ph_engine {
    void *(*physics)(void *entity, const char **type);
    int (*trace)(const ph_query *q, ph_trace *out);
    int (*material)(const char *name, ph_surface *surface);
    int (*pvs)(const float *point);
    int (*world)(lua_State *L, const char *path);
    void (*feature)(lua_State *L, const ph_contact *c, void *entity);
} ph_engine;

extern const ph_engine *ph_host;
void ph_register_math(void);
void ph_register_body(void);
void ph_register_clip(void);
int ph_push_physics_update(lua_State *L, void *raw);
int ph_push_collide(lua_State *L, void *raw);
void ph_angles(lua_State *L, int arg, const char *call, float angles[3]);
void ph_axis(const float angles[3], float axis[9]);
void ph_push_angles(lua_State *L, const float axis[9]);
void ph_read_rotation(lua_State *L, int arg, const char *call, ph_rotation *rot);
int ph_push_trace(lua_State *L, const ph_trace *hit);
void ph_push_contact(lua_State *L, const ph_contact *c);
void ph_push_model(lua_State *L, void *clip);
void *ph_clip(void *phys, int body);
void ph_query_options(lua_State *L, int idx, const char *call, ph_query *q);
int ph_ignored(const ph_query *q, uint32_t spawn_id);
uint32_t ph_mask(lua_State *L, int index, const char *call);
void ph_options(lua_State *L, int index, const char *call, const char *allowed);
#ifndef SH_SCRIPT_PURE
extern const ph_engine ph_native;
#endif
#define PH_VIRTUAL(p,slot,ret,...) ((ret (*)(void *, __VA_ARGS__))(*(void ***)(p))[slot])
#define PH_SIMPLE(p,slot,ret) ((ret (*)(void *))(*(void ***)(p))[slot])
#define PH_AT(t,p,off) (*(t *)((unsigned char *)(p) + (off)))
#define PH_FAULT (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH)
#endif
