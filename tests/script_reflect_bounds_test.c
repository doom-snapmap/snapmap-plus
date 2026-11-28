/* Bounds follow the active physics and its body clip across a stance or physics change. */
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "../src/backend/script/script_reflect.h"

typedef struct { float world[6], local[6]; } clip_model;
typedef struct { unsigned count; clip_model *body, *secondary; } physics;
typedef struct { physics inactive; const physics *active; } entity;

static int failures, checks, field_reads;
#define CHECK(expr) do { ++checks; if (!(expr)) { ++failures; printf("FAIL line %d: %s\n", __LINE__, #expr); } } while (0)

static int field(void *ctx, const char *cls, uint32_t index, sh_rf_field *out)
{
    const sh_rf_field active = {"idPhysics", "*", "physics", offsetof(entity, active), sizeof(void *)};
    const sh_rf_field bounds = {"idBounds", "", "bounds", offsetof(clip_model, local), 6 * sizeof(float)};
    (void)ctx;
    ++field_reads;
    if (index) return 0;
    if (!strcmp(cls, "idEntity")) *out = active;
    else if (!strcmp(cls, "idClipModel")) *out = bounds;
    else return 0;
    return 1;
}

static int read_bytes(void *ctx, const void *ptr, void *out, size_t n)
{
    (void)ctx;
    if (!ptr) return 0;
    memcpy(out, ptr, n);
    return 1;
}

static const void *body_clip(void *ctx, const void *ptr, uint32_t bounds_offset)
{
    const physics *p = (const physics *)ptr;
    (void)ctx;
    return p->count && bounds_offset == offsetof(clip_model, local) ? p->body : NULL;
}

int main(void)
{
    clip_model standing = {{100, 100, 100, 148, 148, 192}, {-24, -24, 0, 24, 24, 92}};
    clip_model crouching = {{0}, {-24, -24, 0, 24, 24, 50}};
    clip_model alternate = {{0}, {-15, -8, -13, 15, 8, 13}};
    clip_model monster = {{0}, {-48, -48, -32, 48, 48, 180}};
    physics player = {2, &standing, &alternate}, demon = {1, &monster, NULL};
    entity actor = {{1, &alternate, NULL}, &player};
    sh_rf_host host = {0};
    sh_rf_bounds_layout layout = {0};
    float mins[3], maxs[3];
    host.class_field = field;
    host.read = read_bytes;
    host.body_clip = body_clip;
    CHECK(sh_rf_bounds(&host, &layout, &actor, mins, maxs) && mins[0] == -24 && maxs[2] == 92);
    player.body = &crouching;
    CHECK(sh_rf_bounds(&host, &layout, &actor, mins, maxs) && maxs[2] == 50);
    actor.active = &demon;
    CHECK(sh_rf_bounds(&host, &layout, &actor, mins, maxs) && mins[2] == -32 && maxs[2] == 180);
    actor.active = &player;
    player.body = NULL;
    CHECK(!sh_rf_bounds(&host, &layout, &actor, mins, maxs)); /* A secondary clip alone is not the body. */
    player.count = 0;
    player.body = &standing;
    CHECK(!sh_rf_bounds(&host, &layout, &actor, mins, maxs)); /* Some physics return a fallback clip when empty. */
    actor.active = &actor.inactive;
    CHECK(sh_rf_bounds(&host, &layout, &actor, mins, maxs) && maxs[2] == 13);
    alternate.local[3] = -100;
    CHECK(!sh_rf_bounds(&host, &layout, &actor, mins, maxs));
    actor.active = NULL;
    CHECK(!sh_rf_bounds(&host, &layout, &actor, mins, maxs));
    CHECK(!sh_rf_bounds(&host, &layout, NULL, mins, maxs));
    CHECK(field_reads == 2);
    printf("script_reflect_bounds_test: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
