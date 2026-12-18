/* The world borrows flare geometry for its combined draw surfaces. Delay
 * disposal until the renderer has destroyed both borrowers and owners. */
#include "vanilla_world.h"
#include "vanilla_fixes.h"
#include <windows.h>
#include <intrin.h>
#include <stdio.h>
#ifndef SH_VANILLA_WORLD_TEST
#include "backend_log.h"
#include "hook.h"
#endif

typedef unsigned char *flare_ptr;
typedef struct flare_models {
    flare_ptr *data;
    int count, capacity;
} flare_models;
typedef struct flare_array {
    flare_ptr data;
    size_t count;
} flare_array;
typedef struct flare_scope {
    flare_ptr world;
    flare_array *arrays;
    size_t expected, captured;
    int invalid;
} flare_scope;

typedef void (*flare_world_fn)(void *, uintptr_t, uintptr_t, uintptr_t);
typedef void *(*flare_model_fn)(void *, unsigned);
typedef void (*flare_element_fn)(void *);
typedef void (*flare_free_fn)(void *, size_t);
static struct {
    const void *world_type, *model_type, *borrower_type, *clear, *caller;
    const void *deleting;
    unsigned list, borrower, stride;
    flare_world_fn world;
    flare_model_fn model;
    flare_element_fn element;
    flare_free_fn release;
} flares;
static __declspec(thread) flare_scope *closing_world;

static size_t vf_flare_owners(flare_ptr world)
{
    flare_models *models = (flare_models *)(world + flares.list);
    flare_ptr borrower = *(flare_ptr *)(world + flares.borrower);
    int i, members = 0;
    size_t owners = 0;
    if (*(void **)world != flares.world_type || !borrower || !models->data ||
        models->count <= 0 || models->count > models->capacity) return 0;
    for (i = 0; i < models->count; ++i) {
        flare_ptr model = models->data[i];
        if (!model) continue;
        if (model == borrower) ++members;
        if (*(void **)model == flares.model_type) {
            if (*(flare_ptr *)(model + 0xc0) != world ||
                (*(void ***)model)[19] != flares.deleting) return 0;
            ++owners;
        }
    }
    if (members != 1 || *(void **)borrower != flares.borrower_type ||
        (*(void ***)borrower)[12] != flares.clear) return 0;
    return owners;
}

/* The array is allocated separately from the model. The base destructor
 * handles the model's own surface but never visits this count-prefixed vector. */
static void vf_capture_flare(flare_ptr model, unsigned flags, const void *caller)
{
    flare_scope *batch = closing_world;
    flare_ptr data;
    size_t count, i;
    if (!batch || batch->invalid || caller != flares.caller) return;
    if (flags != 1 || *(void **)model != flares.model_type ||
        *(flare_ptr *)(model + 0xc0) != batch->world ||
        batch->captured >= batch->expected) {
        batch->invalid = 1;
        return;
    }
    data = *(flare_ptr *)(model + 0xea8);
    if (!data) { batch->invalid = 1; return; }
    memcpy(&count, data - sizeof(size_t), sizeof count);
    if (count > INT_MAX || count > (SIZE_MAX - sizeof(size_t)) / flares.stride) {
        batch->invalid = 1;
        return;
    }
    for (i = 0; i < batch->captured; ++i) {
        if (batch->arrays[i].data == data) { batch->invalid = 1; return; }
    }
    batch->arrays[batch->captured].data = data;
    batch->arrays[batch->captured++].count = count;
}

static size_t vf_finish_flares(const flare_scope *batch)
{
    size_t i, j;
    if (batch->invalid || batch->captured != batch->expected ||
        *(void **)(batch->world + flares.borrower) ||
        ((flare_models *)(batch->world + flares.list))->count) return 0;
    for (i = 0; i < batch->captured; ++i) {
        const flare_array *a = batch->arrays + i;
        for (j = a->count; j; --j)
            flares.element(a->data + (j - 1) * flares.stride);
        flares.release(a->data - sizeof(size_t), a->count * flares.stride + sizeof(size_t));
    }
    return batch->captured;
}

static size_t vf_render_end(flare_ptr world, uintptr_t a, uintptr_t b, uintptr_t c)
{
    flare_scope batch = {0}, *outer = closing_world;
    flare_array local[32];
    size_t n = 0;
    batch.world = world;
    if (sh_vanilla_fixes_enabled()) batch.expected = vf_flare_owners(world);
    if (batch.expected)
        batch.arrays = batch.expected <= 32 ? local :
            HeapAlloc(GetProcessHeap(), 0, batch.expected * sizeof(*local));
    closing_world = batch.arrays ? &batch : NULL;
    __try {
        flares.world(world, a, b, c);
        closing_world = outer;
        if (batch.arrays) n = vf_finish_flares(&batch);
    }
    __finally {
        closing_world = outer;
        if (batch.arrays && batch.arrays != local) HeapFree(GetProcessHeap(), 0, batch.arrays);
    }
    return n;
}

static int vf_flare_bind(const sig_result *results, size_t count)
{
    const uint8_t *world = sig_pointer(results, count, "VfRenderWorldDestroy");
    const uint8_t *build = sig_pointer(results, count, "VfFlareBuild");
    const uint8_t *end = sig_pointer(results, count, "VfFlareDestroy");
    const uint8_t *clear = sig_pointer(results, count, "VfSurfaceClear");
    const uint8_t *element = sig_pointer(results, count, "VfGeometryDestroy");
    if (!world || !build || !end || !element || !clear ||
        memcmp(world + 0xd0, "\x48\x8b\x83", 3) ||
        memcmp(world + 0xec, "\xff\x90\x98\x00\x00\x00", 6) ||
        memcmp(world + 0x240, "\x48\x89\xab", 3) ||
        build[0x12b] != 0xba || vf_vtable(build, 0x115, 0) != element ||
        vf_call(clear, 0x5b) != element || vf_call(clear, 0x68) != vf_call(end, 0x21)) return 0;
    memcpy(&flares.list, world + 0xd3, 4);
    memcpy(&flares.borrower, world + 0x243, 4);
    memcpy(&flares.stride, build + 0x12c, 4);
    if (!((flares.list == 0x9138 && flares.borrower == 0x9120 && flares.stride == 0x120) ||
          (flares.list == 0x90f8 && flares.borrower == 0x90e0 && flares.stride == 0xe0))) return 0;
    flares.world_type = vf_vtable(world, 0x29, 0);
    flares.model_type = vf_vtable(build, 0x37, 0);
    flares.borrower_type = vf_vtable(vf_call(end, 0xf), 0x25, 0);
    flares.clear = clear;
    flares.caller = world + 0xf2;
    flares.deleting = end;
    flares.element = (flare_element_fn)element;
    flares.release = (flare_free_fn)vf_call(end, 0x21);
    return flares.world_type && flares.model_type && flares.borrower_type && flares.release;
}

#ifndef SH_VANILLA_WORLD_TEST
static void *vf_flare_model(void *self, unsigned flags)
{
    vf_capture_flare(self, flags, _ReturnAddress());
    return flares.model(self, flags);
}

static void vf_flare_world(void *self, uintptr_t a, uintptr_t b, uintptr_t c)
{
    size_t released = vf_render_end(self, a, b, c);
    if (released) {
        char line[92];
        _snprintf_s(line, sizeof line, _TRUNCATE, "VANILLA_FIXES: retired %zu flare arrays", released);
        backend_log(line);
    }
}

void sh_vanilla_flares_install(const sig_result *results, size_t count)
{
    if (vf_flare_bind(results, count)) {
        void *model = sig_pointer(results, count, "VfFlareDestroy");
        void *world = sig_pointer(results, count, "VfRenderWorldDestroy");
        flares.model = (flare_model_fn)hook_prepare(model, vf_flare_model, 15);
        if (flares.model && hook_commit(flares.model) == B2_PATCH_OK) {
            flares.world = (flare_world_fn)hook_prepare(world, vf_flare_world, 14);
            if (flares.world && hook_commit(flares.world) == B2_PATCH_OK) return;
        }
    }
    backend_log("VANILLA_FIXES: flare cleanup unavailable");
}
#endif
