/* A HotBox surface borrows two GPU buffer views. Its geometry wrapper is
 * separately allocated. Keep replaced wrappers until this model retires. */
#include "vanilla_world.h"
#include "vanilla_fixes.h"
#include <windows.h>
#ifndef SH_VANILLA_WORLD_TEST
#include "backend_log.h"
#include "hook.h"
#endif

typedef unsigned char *hot_ptr;
typedef void (*hot_op)(void *);
typedef struct hot_retired {
    hot_ptr model, geometry;
    struct hot_retired *next;
} hot_retired;
static struct {
    const void *type, *clear;
    unsigned width, index, bytes;
    hot_op destroy, build, element;
    void (*release)(void *, size_t);
    SRWLOCK lock;
    hot_retired *retired;
} hot;

static int hot_view(hot_ptr view, hot_ptr owner)
{
    unsigned source = *(unsigned *)(owner + 4);
    return (source & 0x80000000u) && *(unsigned *)(view + 4) == (source & 0x7fffffffu) &&
           *(unsigned *)view == *(unsigned *)owner && *(void **)(owner + 8) &&
           *(void **)(view + 8) == *(void **)(owner + 8);
}

/* Verify ownership against the active vertex slot and index buffer. The
 * sign bit belongs only to the backing buffer. The view cannot own either. */
static hot_ptr hot_geometry(hot_ptr model)
{
    hot_ptr row, g;
    unsigned slot;
    if (!hot.type || *(void **)model != hot.type || (*(void ***)model)[12] != hot.clear ||
        *(int *)(model + 0xae8) != 1 || *(int *)(model + 0xaec) < 1) return NULL;
    row = *(hot_ptr *)(model + 0xae0);
    if (!row || row[0x20] != 1) return NULL;
    g = *(hot_ptr *)(row + 0x18);
    slot = *(unsigned *)(model + hot.index - 8);
    if (!g || slot >= 3 || !*(void **)(g + 0x70) || *(void **)(g + 0x78) ||
        *(unsigned *)(g + 0x20) != 36 || *(unsigned *)(g + 0x24) != 24 ||
        !hot_view(g + 0x88, model + 0xe90 + slot * hot.width) ||
        !hot_view(g + 0x88 + hot.width, model + hot.index)) return NULL;
    return g;
}

static void hot_refresh(void *self)
{
    hot_ptr old = sh_vanilla_fixes_enabled() ? hot_geometry(self) : NULL;
    hot_retired *item;
    hot_ptr next;
    hot.build(self);
    if (!old) return;
    next = hot_geometry(self);
    if (!next || next == old) return;
    /* Resizing overwrites the sole row. Earlier frames can still reference
     * its geometry until the model and all three buffers are torn down. */
    item = HeapAlloc(GetProcessHeap(), 0, sizeof *item);
    if (!item) return;
    item->model = self;
    item->geometry = old;
    AcquireSRWLockExclusive(&hot.lock);
    item->next = hot.retired;
    hot.retired = item;
    ReleaseSRWLockExclusive(&hot.lock);
}

static void hot_drop(hot_ptr g)
{
    /* The mapped vertex address belongs to the model. The ordinary geometry
     * destructor would otherwise treat it as a separate CPU allocation. */
    *(void **)(g + 0x70) = NULL;
    hot.element(g);
    hot.release(g, hot.bytes);
}

static void hot_end(void *self)
{
    hot_ptr current = sh_vanilla_fixes_enabled() ? hot_geometry(self) : NULL;
    hot_retired *item, **link, *list = NULL;
    int cleared;
    AcquireSRWLockExclusive(&hot.lock);
    link = &hot.retired;
    while (*link) {
        item = *link;
        if (item->model != self) { link = &item->next; continue; }
        *link = item->next;
        item->next = list;
        list = item;
    }
    ReleaseSRWLockExclusive(&hot.lock);
    hot.destroy(self);
    cleared = *(int *)((hot_ptr)self + 0xae8) == 0;
    if (cleared && current) hot_drop(current);
    while (list) {
        item = list;
        list = list->next;
        if (cleared && item->geometry != current) hot_drop(item->geometry);
        HeapFree(GetProcessHeap(), 0, item);
    }
}

static int vf_hotbox_bind(const sig_result *results, size_t count)
{
    const uint8_t *end = sig_pointer(results, count, "VfHotBoxDestroy");
    const uint8_t *clear = sig_pointer(results, count, "VfSurfaceClear");
    const uint8_t *element = sig_pointer(results, count, "VfGeometryDestroy");
    if (!end || !clear || !element || !sig_pointer(results, count, "VfHotBoxBuild") ||
        end[0x5d] != end[0x61] || vf_call(clear, 0x5b) != element ||
        clear[0x60] != 0xba) return 0;
    hot.type = vf_vtable(end, 0x26, 0);
    hot.clear = clear;
    hot.element = (hot_op)element;
    hot.release = (void (*)(void *, size_t))vf_call(clear, 0x68);
    hot.width = end[0x5d];
    memcpy(&hot.index, end + 0x6b, 4);
    memcpy(&hot.bytes, clear + 0x61, 4);
    return hot.type && hot.release &&
        ((hot.width == 0x48 && hot.index == 0xf70 && hot.bytes == 0x120) ||
         (hot.width == 0x28 && hot.index == 0xf10 && hot.bytes == 0xe0));
}

#ifndef SH_VANILLA_WORLD_TEST
void sh_vanilla_hotbox_install(const sig_result *results, size_t count)
{
    if (vf_hotbox_bind(results, count)) {
        void *end = sig_pointer(results, count, "VfHotBoxDestroy");
        void *build = sig_pointer(results, count, "VfHotBoxBuild");
        hot.destroy = (hot_op)hook_prepare(end, hot_end, 15);
        if (hot.destroy && hook_commit(hot.destroy) == B2_PATCH_OK) {
            hot.build = (hot_op)hook_prepare(build, hot_refresh, 19);
            if (hot.build && hook_commit(hot.build) == B2_PATCH_OK) return;
        }
    }
    backend_log("VANILLA_FIXES: HotBox cleanup unavailable");
}
#endif
