/* A second model commit transfers the source's material list to the proxy.
 * Keep displaced proxy copies alive until native renderer teardown finishes. */
#include "vanilla_world.h"
#include "vanilla_fixes.h"
#include <windows.h>
#ifndef SH_VANILLA_WORLD_TEST
#include "hook.h"
#include "backend_log.h"
#endif

typedef struct surface_row {
    uint8_t prefix[0x48];
    uint8_t *parameters;
    uint8_t suffix[0x10];
} surface_row;
C_ASSERT(sizeof(surface_row) == 0x60);
typedef struct surface_list {
    surface_row *rows;
    int count, capacity;
} surface_list;
typedef struct surface_copy {
    uint8_t *proxy, *data;
    struct surface_copy *next;
} surface_copy;
typedef void (*surface_fn)(void *);
static struct {
    SRWLOCK lock;
    surface_copy *retired;
    surface_fn commit, destroy, clear;
    void (*release)(void *, size_t);
} surface;

/* The native 0x930 copy contains two 96-element inline stores. */
static int surface_inline(const uint8_t *p)
{
    return p && *(uint8_t **)p == p + 0x30 && *(uint8_t **)(p + 0x18) == p + 0x330 &&
        *(unsigned *)(p + 0xc) == 96 && *(unsigned *)(p + 0x24) == 96 &&
        *(unsigned *)(p + 8) <= 96 && *(unsigned *)(p + 8) == *(unsigned *)(p + 0x20);
}

static int surface_present(const surface_list *list, const void *p)
{
    for (int i = 0; i < list->count; ++i)
        if (list->rows[i].parameters == p) return 1;
    return 0;
}

static surface_copy *surface_capture(uint8_t *model, uint8_t *proxy,
                                     const surface_list *src, const surface_list *dst)
{
    surface_copy *copies = NULL;
    if (!src->rows || !dst->rows || src->rows == dst->rows ||
        src->count <= 0 || src->count > src->capacity ||
        dst->count <= 0 || dst->count > dst->capacity) return NULL;
    for (int i = 0; i < dst->count && i < src->count; ++i) {
        uint8_t *old = dst->rows[i].parameters;
        uint8_t *from = src->rows[i].parameters;
        if (!from || !old || old == from || old == model + 0x1b0 || old == proxy + 0x110 ||
            !surface_inline(old) || surface_present(src, old)) continue;
        int j = 0;
        while (j < dst->count && (j == i || dst->rows[j].parameters != old)) ++j;
        if (j != dst->count) continue;
        surface_copy *copy = HeapAlloc(GetProcessHeap(), 0, sizeof *copy);
        if (!copy) break;
        copy->proxy = proxy;
        copy->data = old;
        copy->next = copies;
        copies = copy;
    }
    return copies;
}

static void vf_surface_commit(void *self)
{
    uint8_t *model = self, *proxy = *(uint8_t **)(model + 0x28);
    surface_list *src = (surface_list *)(model + 0xae0);
    surface_list *dst = proxy ? (surface_list *)(proxy + 0xa40) : NULL;
    surface_copy *copies = NULL;
    if (dst && sh_vanilla_fixes_enabled()) copies = surface_capture(model, proxy, src, dst);
    /* Preserve the engine's transfer. Reusing the old list instead would
     * leave the source without its final owner. The commit copies whole
     * rows and never destroys the pointer it overwrites. */
    __try {
        surface.commit(self);
        while (copies && *(uint8_t **)(model + 0x28) == proxy &&
               src->rows && dst->rows && dst->count == src->count &&
               dst->count > 0 && dst->count <= dst->capacity && src->count <= src->capacity) {
            surface_copy *copy = copies;
            copies = copy->next;
            if (surface_present(dst, copy->data) || surface_present(src, copy->data)) {
                HeapFree(GetProcessHeap(), 0, copy);
                continue;
            }
            AcquireSRWLockExclusive(&surface.lock);
            copy->next = surface.retired;
            surface.retired = copy;
            ReleaseSRWLockExclusive(&surface.lock);
        }
    } __finally {
        while (copies) {
            surface_copy *next = copies->next;
            HeapFree(GetProcessHeap(), 0, copies);
            copies = next;
        }
    }
}

static void vf_surface_end(void *proxy)
{
    surface_copy *batch = NULL, **link;
    AcquireSRWLockExclusive(&surface.lock);
    link = &surface.retired;
    while (*link) {
        surface_copy *copy = *link;
        if (copy->proxy != proxy) { link = &copy->next; continue; }
        *link = copy->next;
        copy->next = batch;
        batch = copy;
    }
    ReleaseSRWLockExclusive(&surface.lock);

    /* The proxy body unlinks the renderer and releases all current rows.
     * Only the copies previously removed from both lists remain ours. */
    surface.destroy(proxy);
    while (batch) {
        surface_copy *copy = batch;
        batch = copy->next;
        surface.clear(copy->data);
        surface.release(copy->data, 0x30);
        HeapFree(GetProcessHeap(), 0, copy);
    }
}

static int vf_surface_bind(const sig_result *results, size_t count)
{
    const uint8_t *copy = sig_pointer(results, count, "VfSurfaceCommit");
    const uint8_t *end = sig_pointer(results, count, "VfSurfaceProxyDestroy");
    const uint8_t *assign = sig_pointer(results, count, "VfSurfaceAssign");
    if (!copy || !end || !assign || vf_call(copy, 0x121) != assign ||
        memcmp(copy + 0xba, "\x0f\x11\x44\x19\x40", 5) ||
        memcmp(end + 0xea, "\xba\x30\x00\x00\x00", 5)) return 0;
    /* Native teardown deletes through the 0x30 list base on both builds. */
    surface.clear = (surface_fn)vf_call(end, 0xe4);
    surface.release = (void (*)(void *, size_t))vf_call(end, 0xf2);
    return surface.clear && surface.release;
}

#ifndef SH_VANILLA_WORLD_TEST
void sh_vanilla_surface_install(const sig_result *results, size_t count)
{
    if (vf_surface_bind(results, count)) {
        void *end = sig_pointer(results, count, "VfSurfaceProxyDestroy");
        void *target = sig_pointer(results, count, "VfSurfaceCommit");
        surface.destroy = (surface_fn)hook_prepare(end, vf_surface_end, 15);
        if (surface.destroy && hook_commit(surface.destroy) == B2_PATCH_OK) {
            surface.commit = (surface_fn)hook_prepare(target, vf_surface_commit, 15);
            if (surface.commit && hook_commit(surface.commit) == B2_PATCH_OK) return;
        }
    }
    backend_log("VANILLA_FIXES: material parameter copy repair unavailable");
}
#endif
