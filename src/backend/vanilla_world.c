/* SnapMap world teardown for build 13954591. No mod, declaration or map names
 * participate in ownership. All temporary references expire inside PoolClear. */
#include "vanilla_world.h"
#include "vanilla_fixes.h"
#include <windows.h>
#include <intrin.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdio.h>
#ifndef SH_VANILLA_WORLD_TEST
#include "backend_log.h"
#include "engine_globals.h"
#include "hook.h"
#endif

enum {
    WORLD_POOLS = 0x51bcb8, WORLD_REMOVALS = 0xa5520, WORLD_IDS = 0x653f8,
    WORLD_STATES = 0x47e6c8, WORLD_TRANSITIONS = 0x47e6e8,
    WORLD_SYNC_GUI = 0x49c948, WORLD_STATS_GUI = 0x49c988,
    ENTITY_NUMBER = 8, ENTITY_FLAGS = 0x728, ENTITY_POOLED = 0xc50,
    ENTITY_NONE = 0x3fff, ID_NONE = 0x1fffffe, REMOVE_PENDING = 4,
    AFTER_POOL_CLEAR = 0x26a, AFTER_STATE_CLEAR = 0x7d5
};

typedef unsigned char *vf_object;
typedef struct vf_reference {
    unsigned id, target;
    vf_object entity;
    void *next, *prev;
} vf_reference;
typedef struct vf_list {
    vf_object *data;
    int count, capacity;
} vf_list;
typedef struct vf_removals {
    vf_reference *data;
    int count, capacity;
} vf_removals;

typedef void (*vf_clear_fn)(void *);
typedef void (*vf_enqueue_fn)(void *, void *);
typedef void (*vf_assign_fn)(vf_reference *, void *);
typedef struct vf_world_api {
    vf_object *current;
    const unsigned char *destroy;
    void *remove;
    vf_clear_fn pools, states, transitions, retire;
    vf_enqueue_fn enqueue;
    vf_assign_fn assign;
    void *gui_delete;
    vf_clear_fn delete_pages;
    const void *gui_type, *page_type[7];
} vf_world_api;
static vf_world_api native;

static int vf_list_ok(const vf_list *list)
{
    return list->count >= 0 && list->count <= list->capacity && (!list->count || list->data);
}

static void *vf_method(vf_object obj, unsigned offset)
{
    return (*(void ***)obj)[offset / sizeof(void *)];
}

/* Pool entries are not registered world entities. Queue growth copies only the
 * target id, which is the null id for an idle entry. Keep a native weak link
 * until the vector stops moving, then let the original reverse drain own it. */
typedef struct vf_member {
    vf_object object, pool;
    void *type;
    vf_reference guard;
    int idle, row;
} vf_member;

typedef struct vf_batch {
    vf_object game;
    vf_removals *queue;
    vf_member *members;
    size_t count, eligible, captured;
    int invalid, in_append;
} vf_batch;
static __declspec(thread) vf_batch *clearing;

static int vf_by_object(const void *a, const void *b)
{
    uintptr_t left = (uintptr_t)((const vf_member *)a)->object;
    uintptr_t right = (uintptr_t)((const vf_member *)b)->object;
    return (left > right) - (left < right);
}

static vf_member *vf_find(vf_batch *batch, vf_object object)
{
    vf_member key = { object };
    return bsearch(&key, batch->members, batch->count, sizeof(key), vf_by_object);
}

static int vf_queue_ok(const vf_removals *q)
{
    return q->count >= 0 && q->count <= q->capacity && (!q->count || q->data);
}

static int vf_unregistered(vf_object obj, int pending)
{
    return *(int *)(obj + ENTITY_NUMBER) == ENTITY_NONE &&
           *(int *)(obj + ENTITY_POOLED) == !pending &&
           (*(unsigned *)(obj + ENTITY_FLAGS) & REMOVE_PENDING) == (pending ? REMOVE_PENDING : 0);
}

/* Individual and shared pools use different array offsets. Prototypes are
 * separate from the owning array. Checked-out entities never qualify. */
static int vf_collect(vf_batch *batch, vf_object manager)
{
    size_t total = 0, n;
    int pass, group, i, j;
    if (!vf_queue_ok(batch->queue) ||
        ((unsigned *)(batch->game + WORLD_IDS))[ENTITY_NONE] != ID_NONE) return 0;
    for (pass = 0; pass < 3; ++pass) {
        for (group = 0; group < 2; ++group) {
            vf_list *pools = (vf_list *)(manager + (group ? 0 : 0x18));
            if (!vf_list_ok(pools)) return 0;
            for (i = 0; i < pools->count; ++i) {
                vf_object pool = pools->data[i];
                vf_list *owned, *idle;
                if (!pool) continue;
                owned = (vf_list *)(pool + (group ? 0x38 : 0x10));
                idle = (vf_list *)(pool + (group ? 0x50 : 0x28));
                if (!vf_list_ok(owned) || !vf_list_ok(idle) || idle->count > owned->count) return 0;
                if (pass == 0) {
                    if ((size_t)owned->count > SIZE_MAX / sizeof(vf_member) - total) return 0;
                    total += owned->count;
                } else if (pass == 1) {
                    for (j = 0; j < owned->count; ++j) {
                        vf_member *m;
                        if (!owned->data[j]) continue;
                        if (batch->count >= total) return 0;
                        m = batch->members + batch->count++;
                        m->object = owned->data[j];
                        m->pool = pool;
                        m->row = -1;
                    }
                } else {
                    for (j = 0; j < idle->count; ++j) {
                        vf_member *m = vf_find(batch, idle->data[j]);
                        if (!m || m->pool != pool || m->idle) return 0;
                        m->idle = 1;
                        if (!vf_unregistered(m->object, 0) ||
                            vf_method(m->object, 0x58) != native.remove) continue;
                        m->type = *(void **)m->object;
                        ++batch->eligible;
                    }
                }
            }
        }
        if (pass == 0) {
            if (!total) return 0;
            batch->members = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, total * sizeof(vf_member));
            if (!batch->members) return 0;
        } else if (pass == 1) {
            if (!batch->count) return 0;
            qsort(batch->members, batch->count, sizeof(vf_member), vf_by_object);
            for (n = 1; n < batch->count; ++n)
                if (batch->members[n - 1].object == batch->members[n].object) return 0;
        }
    }
    return batch->eligible != 0;
}

static int vf_empty(const vf_reference *ref)
{
    return ref->id == ID_NONE && ref->target == ID_NONE && !ref->entity && !ref->next && !ref->prev;
}

static void vf_enqueue(void *self, void *entity)
{
    vf_batch *batch = clearing;
    vf_member *m;
    vf_removals *q;
    int row;
    if (!batch || batch->invalid || self != batch->game + WORLD_REMOVALS) {
        native.enqueue(self, entity);
        return;
    }
    m = vf_find(batch, entity);
    if (batch->in_append || *native.current != batch->game) batch->invalid = 1;
    if (batch->invalid || !m || !m->type) {
        native.enqueue(self, entity);
        return;
    }
    q = batch->queue;
    row = q->count;
    batch->in_append = 1;
    native.enqueue(self, entity);
    /* Appending updates only the target. The cached id can still belong
     * to a previous occupant until the list grows or resolves the row. */
    if (batch->invalid || m->row >= 0 || !vf_queue_ok(q) || q->count - 1 != row ||
        q->data[row].target != ID_NONE || *native.current != batch->game ||
        !vf_unregistered(entity, 1) || *(void **)entity != m->type) {
        batch->invalid = 1;
    } else {
        m->row = row;
        m->guard.id = m->guard.target = ID_NONE;
        native.assign(&m->guard, entity);
        ++batch->captured;
    }
    batch->in_append = 0;
}

static int vf_validate(vf_batch *batch)
{
    vf_removals *q = batch->queue;
    size_t i;
    if (batch->invalid || batch->captured != batch->eligible || !vf_queue_ok(q) ||
        *native.current != batch->game ||
        ((unsigned *)(batch->game + WORLD_IDS))[ENTITY_NONE] != ID_NONE) return 0;
    for (i = 0; i < batch->count; ++i) {
        const vf_member *m = batch->members + i;
        if (!m->type) continue;
        if (m->row < 0 || m->row >= q->count || !vf_empty(q->data + m->row) ||
            m->guard.entity != m->object || m->guard.id != ID_NONE || m->guard.target != ID_NONE ||
            *(void **)m->object != m->type || !vf_unregistered(m->object, 1)) return 0;
    }
    return 1;
}

static size_t vf_clear_pools(void *self, const void *caller)
{
    vf_batch batch = {0};
    size_t i, linked = 0;
    int ready = 0;
    if (clearing) clearing->invalid = 1;
    if (clearing || caller != native.destroy + AFTER_POOL_CLEAR || !sh_vanilla_fixes_enabled() ||
        !(batch.game = *native.current) || self != batch.game + WORLD_POOLS) {
        native.pools(self);
        return 0;
    }
    batch.queue = (vf_removals *)(batch.game + WORLD_REMOVALS + 8);
    __try {
        __try { ready = vf_collect(&batch, self); }
        __except (EXCEPTION_EXECUTE_HANDLER) { ready = 0; }
        if (ready) clearing = &batch;
        native.pools(self);
        clearing = NULL;
        if (ready && vf_validate(&batch)) {
            for (i = 0; i < batch.count; ++i) {
                vf_member *m = batch.members + i;
                if (m->row < 0) continue;
                native.assign(batch.queue->data + m->row, m->guard.entity);
                ++linked;
            }
        }
#ifndef SH_VANILLA_WORLD_TEST
        if (batch.eligible && !linked)
            backend_log("VANILLA_FIXES: pooled removal batch left unchanged");
#endif
    } __finally {
        clearing = NULL;
        if (batch.members) {
            for (i = 0; i < batch.count; ++i) {
                vf_reference *ref = &batch.members[i].guard;
                if (ref->entity) native.assign(ref, NULL);
            }
            HeapFree(GetProcessHeap(), 0, batch.members);
        }
    }
    return linked;
}

/* The regular AI reload clears states first and their shared transition
 * factory second. World destruction omits the second step, then releases the
 * factory's pointer arrays without destroying the objects. */
static int vf_clear_transitions(vf_object game)
{
    vf_object factory = game + WORLD_TRANSITIONS;
    vf_list *items = (vf_list *)(factory + 8);
    vf_list *names = (vf_list *)(factory + 0x20);
    int count;
    if (!native.transitions || !vf_list_ok(items) || !vf_list_ok(names) ||
        items->count != names->count || *(int *)(factory + 0x5c) != 126) return 0;
    count = items->count;
    if (count) native.transitions(factory);
    return count;
}

/* Each diagnostic controller also owns a list of pages. Like idDevGui,
 * destroy the contents before the normal list destructor drops the array.
 * Only the seven built-in pages have this verified ownership contract. */
static int vf_clear_pages(vf_object game)
{
    vf_object sync = game + WORLD_SYNC_GUI, stats = game + WORLD_STATS_GUI;
    vf_list *a = (vf_list *)(sync + 8), *b = (vf_list *)(stats + 8);
    vf_object pages[7];
    int i, j;
    if (!native.delete_pages || !vf_list_ok(a) || !vf_list_ok(b) ||
        a->count != 3 || b->count != 4 || a->data == b->data) return 0;
    for (i = 0; i < 7; ++i) {
        vf_object page = i < 3 ? a->data[i] : b->data[i - 3];
        if (!page || !native.page_type[i] || *(void **)page != native.page_type[i] ||
            *(vf_object *)(page + (i ? 0x60 : 0x68)) != (i < 3 ? sync : stats)) return 0;
        for (j = 0; j < i; ++j) if (pages[j] == page) return 0;
        pages[i] = page;
    }
    native.delete_pages(a);
    native.delete_pages(b);
    return 7;
}

static void vf_gui_types(const sig_result *results, size_t count)
{
    const uint8_t *sync = sig_pointer(results, count, "VfInitSyncGui");
    const uint8_t *stats = sig_pointer(results, count, "VfInitStatsGui");
    const uint8_t *ctor = sig_pointer(results, count, "VfGuiCtor");
    static const unsigned call[] = { 0x3d, 0x90, 0xe3, 0x36, 0x88, 0xda, 0x12c };
    static const unsigned lea[] = { 0x53, 0x53, 0x53, 0x6c, 0x64, 0x64, 0x60 };
    int i;
    if (!sync || !stats || !ctor || vf_call(sync, 0x133) != ctor ||
        vf_call(stats, 0x17b) != ctor) return;
    native.gui_type = vf_vtable(ctor, 0x2d, 0);
    for (i = 0; i < 7; ++i)
        native.page_type[i] = vf_vtable(vf_call(i < 3 ? sync : stats, call[i]), lea[i], 0);
    native.delete_pages = (vf_clear_fn)sig_pointer(results, count, "VfDeleteGuiPages");
}

/* The renderer can still own a frame referencing these GUI models. Use
 * the same deferred retirement as the other world-owned debug displays. */
static int vf_retire_models(vf_object game)
{
    const unsigned offset[] = { WORLD_SYNC_GUI, WORLD_STATS_GUI };
    vf_object model[2];
    int i;
    if (!native.retire || !native.gui_delete || !native.gui_type) return 0;
    for (i = 0; i < 2; ++i) {
        int j;
        model[i] = *(vf_object *)(game + offset[i]);
        if (!model[i] || model[i][0x31] || *(void **)model[i] != native.gui_type ||
            vf_method(model[i], 0x98) != native.gui_delete)
            return 0;
        for (j = 0; j < 13; ++j)
            if (model[i] == ((vf_object *)(game + 0x49d520))[j]) return 0;
        if (model[i] == *(vf_object *)(game + 0x49ca08) ||
            model[i] == *(vf_object *)(game + 0x47e780) ||
            model[i] == *(vf_object *)(game + 0x47e7c8)) return 0;
    }
    if (model[0] == model[1]) return 0;
    for (i = 0; i < 2; ++i) {
        *(vf_object *)(game + offset[i]) = NULL;
        *(uint16_t *)(model[i] + 0x30) = 0x101;
        native.retire(model[i]);
    }
    return 2;
}

/* Discrete animation owns a current and previous vertex view per surface.
 * Its ordinary clear releases only +0x30. The +0x38 view has the same
 * constructor, but may still be in use until this model starts its purge. */
typedef struct vf_surface {
    void *material, *flags, *aux, *geometry;
    unsigned char borrowed, pad[15];
    vf_object current, previous, indices, other;
    void *reserved[2];
} vf_surface;
typedef struct vf_surface_list {
    vf_surface *data;
    int count, capacity;
} vf_surface_list;
typedef void (*vf_sized_free_fn)(void *, size_t);
static struct {
    const void *type, *clear;
    vf_clear_fn purge, destroy;
    vf_sized_free_fn release;
    unsigned width;
} animation;
C_ASSERT(sizeof(vf_surface) == 0x60);
C_ASSERT(offsetof(vf_surface, previous) == 0x38);

static int vf_pointer_compare(const void *a, const void *b)
{
    uintptr_t l = (uintptr_t)*(const vf_object *)a, r = (uintptr_t)*(const vf_object *)b;
    return (l > r) - (l < r);
}

static int vf_animation_views(vf_object model)
{
    vf_surface_list *list;
    vf_object local[64], *views = local;
    size_t i, n;
    int cleaned = 0;
    if (!model || !animation.type || *(void **)model != animation.type ||
        vf_method(model, 0x60) != animation.clear ||
        !sh_vanilla_fixes_enabled()) return 0;
    list = (vf_surface_list *)(model + 0xae0);
    if (!list->data || list->count <= 0 || list->count > list->capacity) return 0;
    n = (size_t)list->count;
    if (n > 32) {
        views = HeapAlloc(GetProcessHeap(), 0, 2 * n * sizeof(*views));
        if (!views) return 0;
    }
    /* Only this constructor's paired views. A negative offset marks an
     * owning buffer, except for the empty sentinel before the first update. */
    for (i = 0; i < n; ++i) {
        vf_surface *s = list->data + i;
        vf_object p = s->previous;
        if (s->borrowed != 1 || !s->current || !p || s->indices || s->other ||
            (uintptr_t)p - (uintptr_t)model < (animation.width == 0x48 ? 0xfc0u : 0xf60u) ||
            (*(int *)(p + 4) < 0 && (*(unsigned *)(p + 4) != 0x80000000u ||
                                    *(unsigned *)p || *(void **)(p + 8)))) goto done;
        views[2*i] = s->current;
        views[2*i+1] = p;
    }
    qsort(views, 2*n, sizeof(*views), vf_pointer_compare);
    for (i = 1; i < 2*n; ++i) if (views[i] == views[i-1]) goto done;
    for (i = 0; i < n; ++i) {
        vf_object p = list->data[i].previous;
        list->data[i].previous = NULL;
        animation.destroy(p);
        animation.release(p, animation.width);
        ++cleaned;
    }
done:
    if (views != local) HeapFree(GetProcessHeap(), 0, views);
    return cleaned;
}

static int vf_animation_bind(const sig_result *results, size_t count)
{
    const uint8_t *clear = sig_pointer(results, count, "VfSurfaceClear");
    const uint8_t *dtor = sig_pointer(results, count, "VfAnimationDestroy");
    const uint8_t *purge = sig_pointer(results, count, "VfAnimationPurge");
    const void *type = vf_vtable(dtor, 0x17, 0);
    unsigned width;
    if (!clear || !type || !purge || vf_call(dtor, 0x21) != purge ||
        clear[0xc4] != 0xba || !vf_call(clear, 0xbf) || !vf_call(clear, 0xcc) ||
        vf_call(clear, 0xcc) != vf_call(clear, 0x9a)) return 0;
    memcpy(&width, clear + 0xc5, sizeof width);
    if (width != 0x28 && width != 0x48) return 0;
    animation.type = type;
    animation.clear = clear;
    animation.destroy = (vf_clear_fn)vf_call(clear, 0xbf);
    animation.release = (vf_sized_free_fn)vf_call(clear, 0xcc);
    animation.width = width;
    return 1;
}

static void vf_animation_hook(void *self)
{
    vf_animation_views(self);
    animation.purge(self);
}

#ifndef SH_VANILLA_WORLD_TEST
static void vf_pool_hook(void *self)
{
    size_t linked = vf_clear_pools(self, _ReturnAddress());
    if (linked) {
        char line[96];
        _snprintf_s(line, sizeof line, _TRUNCATE, "VANILLA_FIXES: restored %zu pooled removal references", linked);
        backend_log(line);
    }
}

static void vf_state_hook(void *self)
{
    const void *caller = _ReturnAddress();
    vf_object game = *native.current;
    native.states(self);
    if (caller == native.destroy + AFTER_STATE_CLEAR && game && game == *native.current &&
        self == game + WORLD_STATES && sh_vanilla_fixes_enabled()) {
        int transitions = vf_clear_transitions(game);
        int pages = vf_clear_pages(game);
        int models = vf_retire_models(game);
        char line[96];
        _snprintf_s(line, sizeof line, _TRUNCATE, "VANILLA_FIXES: cleared %d transitions, %d pages, retired %d GUI models",
                    transitions, pages, models);
        backend_log(line);
    }
}

void sh_vanilla_world_install(const sig_result *results, size_t count, const uint8_t *base)
{
    void *pools = sig_pointer(results, count, "VfPoolClear");
    void *enqueue = sig_pointer(results, count, "VfQueueRemoval");
    void *states = sig_pointer(results, count, "VfStateClear");
    int pool_ok = 0, state_ok = 0;
    char line[128];
    native.current = (vf_object *)glb_resolve(base, "game_manager_slot", NULL);
    native.destroy = sig_pointer(results, count, "VfWorldDestroy");
    native.assign = (vf_assign_fn)sig_pointer(results, count, "BossManagedAssign");
    native.remove = sig_pointer(results, count, "VfEntityRemove");
    native.transitions = (vf_clear_fn)sig_pointer(results, count, "VfTransitionClear");
    native.retire = (vf_clear_fn)sig_pointer(results, count, "RenderEntityUpdate");
    native.gui_delete = sig_pointer(results, count, "VfGuiModelDelete");
    vf_gui_types(results, count);
    if (vf_animation_bind(results, count)) {
        void *purge = sig_pointer(results, count, "VfAnimationPurge");
        animation.purge = (vf_clear_fn)hook_prepare(purge, vf_animation_hook, 15);
        if (!animation.purge || hook_commit(animation.purge) != B2_PATCH_OK)
            backend_log("VANILLA_FIXES: animation view cleanup unavailable");
    }
    if (native.current && native.destroy) {
        /* The enqueue observer is inert without the scoped pool callback. */
        if (native.assign && native.remove && pools && enqueue) {
            native.enqueue = (vf_enqueue_fn)hook_prepare(enqueue, vf_enqueue, 17);
            if (native.enqueue && hook_commit(native.enqueue) == B2_PATCH_OK) {
                native.pools = (vf_clear_fn)hook_prepare(pools, vf_pool_hook, 16);
                pool_ok = native.pools && hook_commit(native.pools) == B2_PATCH_OK;
            }
        }
        if (states && (native.transitions || (native.retire && native.gui_delete))) {
            native.states = (vf_clear_fn)hook_prepare(states, vf_state_hook, 17);
            state_ok = native.states && hook_commit(native.states) == B2_PATCH_OK;
        }
    }
    _snprintf_s(line, sizeof line, _TRUNCATE, "VANILLA_FIXES: world cleanup pools=%d transitions=%d gui=%d",
                pool_ok, state_ok && native.transitions, state_ok && native.retire && native.gui_delete);
    backend_log(line);
}
#endif
