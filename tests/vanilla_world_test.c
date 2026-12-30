/* Exercise the actual cleanup callbacks with a moving removal queue. */
#define WIN32_LEAN_AND_MEAN
#define SH_VANILLA_WORLD_TEST
#include "../src/backend/vanilla_world.c"
#include "../src/backend/vanilla_widgets.c"
#include "../src/backend/vanilla_files.c"
#include "../src/backend/vanilla_audio.c"
#include "../src/backend/vanilla_flares.c"
#include "../src/backend/vanilla_hotbox.c"
#include "../src/backend/vanilla_vt.c"
#include "../src/backend/vanilla_suit.c"
#include "../src/backend/vanilla_collision.c"
#include "../src/backend/vanilla_spawn.c"
#include "../src/backend/vanilla_ik.c"
#include "../src/backend/vanilla_surface.c"
#include "../src/backend/host_image.h"
#include "image_map.h"

static int checks, failed, enabled = 1;
#define CHECK(test) do { ++checks; if (!(test)) { ++failed; \
    fprintf(stderr, "%d failed: %s\n", __LINE__, #test); } } while (0)

int sh_vanilla_fixes_enabled(void) { return enabled; }

static unsigned char world[0x51c000], destroy[0x1000], pool[0x68], group[0x68];
static unsigned char first[0xc60], second[0xc60], active[0xc60], other[0xc60];
static void *table[24], *different[24];
static vf_object game, regular[3], idle[2], shared[1], free_shared[1];
static vf_object pools[1], groups[1];
static vf_reference slots[12], moved[12];
static int called, bound, unbound;
enum { NORMAL, OMIT, FOREIGN, INVALIDATE, REENTER, BAD_SLOT, OVERFLOW, SAME_ROW, REUSE };
static int mode;

static void assign(vf_reference *ref, void *entity)
{
    if (!entity) { ++unbound; ref->entity = NULL; return; }
    CHECK(ref->entity == NULL);
    ref->id = ref->target = ID_NONE;
    ref->entity = entity;
    ++bound;
}

static void append(void *self, void *object)
{
    vf_removals *q = (vf_removals *)((vf_object)self + 8);
    vf_reference *entry;
    if (mode == OMIT && object == second) return;
    if (mode == REENTER && object == first) vf_enqueue(self, other);
    if (mode == SAME_ROW && object == first) --q->count;
    entry = &q->data[q->count++];
    entry->id = 123; /* recycled slot, cache not refreshed until vector growth */
    entry->target = object == active ? 42 : ID_NONE;
    *(unsigned *)((vf_object)object + ENTITY_FLAGS) |= REMOVE_PENDING;
}

static void clear(void *self)
{
    vf_removals *q = (vf_removals *)(world + WORLD_REMOVALS + 8);
    vf_object order[] = { second, active, other, first };
    int i;
    ++called;
    CHECK(self == world + WORLD_POOLS);
    for (i = 0; i < 4; ++i) {
        *(int *)(order[i] + ENTITY_POOLED) = 0;
        vf_enqueue(world + WORLD_REMOVALS, order[i]);
    }
    for (i = 0; i < q->count; ++i) {
        moved[i].id = ID_NONE;
        moved[i].target = q->data[i].target;
    }
    q->data = moved;
    if (mode == FOREIGN) game = NULL;
    if (mode == BAD_SLOT) moved[0].next = world;
    if (mode == OVERFLOW) q->capacity = 0;
    if (mode == REUSE) *(void **)second = different;
    if (mode == INVALIDATE && clearing)
        vf_find(clearing, first)->guard.entity = NULL;
}

static void list(vf_object start, vf_object *data, int count)
{
    vf_list *l = (vf_list *)start;
    l->data = data;
    l->count = l->capacity = count;
}

static void reset(int scenario)
{
    vf_object members[] = {first, second, active, other};
    vf_removals *q = (vf_removals *)(world + WORLD_REMOVALS + 8);
    int i;
    memset(world, 0, sizeof(world));
    memset(slots, 0, sizeof(slots));
    memset(moved, 0, sizeof(moved));
    memset(&native, 0, sizeof(native));
    mode = scenario;
    bound = unbound = called = 0;
    native.current = &game;
    game = world;
    native.destroy = destroy;
    native.remove = world;
    native.pools = clear;
    native.assign = assign;
    native.enqueue = append;
    table[11] = native.remove;
    for (i = 0; i < 4; ++i) {
        vf_object obj = members[i];
        *(void **)obj = obj == other ? different : table;
        *(int *)(obj + ENTITY_NUMBER) = obj == active ? 15 : ENTITY_NONE;
        *(unsigned *)(obj + ENTITY_FLAGS) = 0;
        *(int *)(obj + ENTITY_POOLED) = 1;
    }
    ((unsigned *)(world + WORLD_IDS))[ENTITY_NONE] = ID_NONE;
    pools[0] = pool;
    groups[0] = group;
    list(world + WORLD_POOLS, groups, 1);
    list(world + WORLD_POOLS + 0x18, pools, 1);
    regular[0] = idle[1] = first;
    regular[1] = active;
    regular[2] = idle[0] = other;
    shared[0] = free_shared[0] = second;
    list(pool + 0x10, regular, 3);
    list(pool + 0x28, idle, 2);
    list(group + 0x38, shared, 1);
    list(group + 0x50, free_shared, 1);
    q->data = slots;
    q->capacity = 12;
}

static size_t run(void)
{
    size_t n = vf_clear_pools(world + WORLD_POOLS, destroy + AFTER_POOL_CLEAR);
    CHECK(!clearing && called == 1);
    return n;
}

static void test_pools(void)
{
    int i;
    reset(NORMAL);
    CHECK(run() == 2);
    CHECK(bound == 4 && unbound == 2);
    CHECK(moved[0].entity == second && moved[3].entity == first);
    CHECK(!moved[1].entity && moved[1].target == 42 && !moved[2].entity);
    CHECK(!slots[0].entity && !slots[3].entity);
    for (i = OMIT; i <= REUSE; ++i) {
        reset(i);
        CHECK(run() == 0);
        CHECK(!moved[0].entity && !moved[3].entity);
        CHECK(bound == unbound + (i == INVALIDATE));
    }
    reset(NORMAL); enabled = 0;
    CHECK(run() == 0 && !bound);
    enabled = 1;
    reset(NORMAL);
    CHECK(vf_clear_pools(world + WORLD_POOLS, destroy) == 0 && !bound && called == 1);
    reset(NORMAL); regular[1] = first;
    CHECK(run() == 0 && !bound);
    reset(NORMAL); idle[0] = first;
    CHECK(run() == 0 && !bound);
    reset(NORMAL); free_shared[0] = first;
    CHECK(run() == 0 && !bound);
    reset(NORMAL); ((vf_list *)(pool + 0x10))->capacity = 0;
    CHECK(run() == 0 && !bound);
    reset(NORMAL); ((unsigned *)(world + WORLD_IDS))[ENTITY_NONE] = 0;
    CHECK(run() == 0 && !bound);
    reset(NORMAL); *(int *)(second + ENTITY_FLAGS) = REMOVE_PENDING;
    CHECK(run() == 1 && !moved[0].entity && moved[3].entity == first);
}

static int released, retired, deleted;
static int release(widget w)
{
    ++released;
    CHECK(*(int *)(w + 0x1ac) > 0);
    return --*(int *)(w + 0x1ac) == 0;
}

static void test_widgets(void)
{
    screen_controls kind = { table, different, 0x1d8, 3, NULL, NULL, 1 };
    widget *slots = (widget *)(world + kind.first);
    widget children[] = { first, second, other };
    int i;
    release_widget = release;
    *(void **)world = table;
    for (i = 0; i < 3; ++i) {
        slots[i] = children[i];
        *(void **)slots[i] = different;
        *(widget *)(slots[i] + 0x20) = NULL;
        *(int *)(slots[i] + 0x1ac) = 0;
    }
    CHECK(!vf_release_controls(&kind, world));
    enabled = 0;
    CHECK(!vf_hold_controls(&kind, world));
    enabled = 1;
    slots[1] = slots[0];
    CHECK(!vf_hold_controls(&kind, world));
    slots[1] = second;
    *(widget *)(first + 0x20) = second;
    CHECK(!vf_hold_controls(&kind, world));
    *(widget *)(first + 0x20) = NULL;
    CHECK(vf_hold_controls(&kind, world));
    CHECK(!vf_hold_controls(&kind, world));
    CHECK(*(int *)(first + 0x1ac) == 1);
    ++*(int *)(first + 0x1ac); /* show */
    release(first); /* hide */
    ++*(int *)(first + 0x1ac); /* show again */
    enabled = 0;
    CHECK(vf_release_controls(&kind, world) == 3);
    CHECK(*(int *)(first + 0x1ac) == 1 && *(int *)(second + 0x1ac) == 0);
    CHECK(!vf_release_controls(&kind, world) && !held && released == 4);
    enabled = 1;
    kind.count = 1;
    kind.first = 0x1e0;
    CHECK(vf_hold_controls(&kind, world));
    CHECK(vf_release_controls(&kind, world) == 1);
    CHECK(*(int *)(second + 0x1ac) == 0);
    kind.first = 0x230;
    kind.transfer = 1;
    *(widget *)(world + 0x230) = first;
    *(widget *)(first + 0x20) = world;
    list(world + 0x78, children, 1);
    CHECK(vf_hold_controls(&kind, world) && *(int *)(first + 0x1ac) == 1);
    CHECK(!vf_hold_controls(&kind, world));
    CHECK(!vf_release_controls(&kind, world)); /* initial vector still owns it */
    CHECK(vf_hold_controls(&kind, world));
    list(world + 0x78, children + 1, 2);
    CHECK(vf_release_controls(&kind, world) == 1);
    CHECK(!*(widget *)(world + 0x230) && !*(widget *)(first + 0x20));
    CHECK(!*(int *)(first + 0x1ac));
}

static void retire(void *model)
{
    CHECK(*(uint16_t *)((vf_object)model + 0x30) == 0x101);
    ++retired;
}

static void delete_pages(void *list_ptr)
{
    vf_list *l = list_ptr;
    deleted += l->count;
    l->count = 0;
}

static void transitions(void *factory)
{
    CHECK(factory == world + WORLD_TRANSITIONS);
    ((vf_list *)((vf_object)factory + 8))->count = 0;
}

static void test_world(void)
{
    vf_object sync = world + WORLD_SYNC_GUI, stats = world + WORLD_STATS_GUI;
    vf_object factory = world + WORLD_TRANSITIONS;
    unsigned char pages[7][128] = {0};
    vf_object elements[7];
    int i;
    reset(NORMAL);
    native.transitions = transitions;
    list(factory + 8, elements, 7);
    list(factory + 0x20, elements, 6);
    *(int *)(factory + 0x5c) = 126;
    CHECK(!vf_clear_transitions(world));
    list(factory + 0x20, elements, 7);
    CHECK(vf_clear_transitions(world) == 7);
    CHECK(!vf_clear_transitions(world));
    native.delete_pages = delete_pages;
    for (i = 0; i < 7; ++i) {
        elements[i] = pages[i];
        native.page_type[i] = *(void **)pages[i] = table + i;
        *(vf_object *)(pages[i] + (i ? 0x60 : 0x68)) = i < 3 ? sync : stats;
    }
    list(sync + 8, elements, 3);
    list(stats + 8, elements + 3, 4);
    elements[6] = pages[1];
    CHECK(!vf_clear_pages(world) && !deleted);
    elements[6] = pages[6];
    CHECK(vf_clear_pages(world) == 7 && deleted == 7);
    CHECK(!vf_clear_pages(world));
    native.gui_type = table;
    native.gui_delete = table[19] = world;
    native.retire = retire;
    *(void **)first = *(void **)second = table;
    *(vf_object *)sync = *(vf_object *)stats = first;
    CHECK(!vf_retire_models(world));
    *(vf_object *)stats = second;
    *(vf_object *)(world + 0x49d520) = second;
    CHECK(!vf_retire_models(world));
    *(vf_object *)(world + 0x49d520) = NULL;
    second[0x31] = 1;
    CHECK(!vf_retire_models(world));
    second[0x31] = 0;
    CHECK(vf_retire_models(world) == 2 && retired == 2);
    CHECK(!vf_retire_models(world));
}

static int closed;
static void *close_view(void *file, unsigned flag)
{
    ++closed;
    CHECK(file == first && flag == 1);
    return file;
}

static void test_views(void)
{
    vf_reader_scope scope = { destroy }, other_scope = { destroy + 8 };
    reset(NORMAL);
    file_type = table;
    table[0] = close_view;
    reader = &scope;
    vf_capture_view(destroy + 1, second);
    CHECK(!scope.seen);
    vf_capture_view(destroy, first);
    CHECK(scope.file == first);
    reader = &other_scope;
    vf_capture_view(destroy + 8, second);
    vf_capture_view(destroy + 8, first);
    CHECK(!other_scope.file && scope.file == first);
    reader = NULL;
    first[0x178] = 1;
    vf_finish_view(first);
    first[0x178] = 0;
    *(unsigned *)(first + 0x140) = 1;
    vf_finish_view(first);
    *(unsigned *)(first + 0x140) = 0;
    vf_finish_view(other);
    vf_finish_view(NULL);
    CHECK(!closed);
    vf_finish_view(scope.file);
    CHECK(closed == 1);
}

static int view_drops, model_purges;
static void *destroyed;
static void view_destroy(void *p)
{
    CHECK(p && !destroyed);
    destroyed = p;
}
static void view_release(void *p, size_t width)
{
    CHECK(p == destroyed && width == animation.width);
    destroyed = NULL;
    ++view_drops;
}
static void model_purge(void *model)
{
    CHECK(model != NULL);
    ++model_purges;
}

static void test_animation(void)
{
    unsigned char model[0xfc0] = {0};
    unsigned char *buffers = calloc(66, 0x48);
    vf_surface surfaces[33] = {0};
    vf_surface_list *list = (vf_surface_list *)(model + 0xae0);
    void *methods[20] = {0};
    int i;
    if (!buffers) { CHECK(0); return; }
    list->capacity = list->count = 33;
    list->data = surfaces;
    animation.type = methods;
    animation.clear = methods[12] = model_purge;
    animation.purge = model_purge;
    animation.destroy = view_destroy;
    animation.release = view_release;
    animation.width = 0x48;
    for (i = 0; i < 33; ++i) {
        surfaces[i].current = buffers + 2*i*0x48;
        surfaces[i].previous = surfaces[i].current + 0x48;
        surfaces[i].borrowed = 1;
    }
    CHECK(!vf_animation_views(model));
    *(void **)model = methods;
    enabled = 0;
    vf_animation_hook(model);
    CHECK(model_purges == 1 && !view_drops);
    enabled = 1;
    methods[12] = NULL;
    CHECK(!vf_animation_views(model));
    methods[12] = model_purge;
    list->capacity--;
    CHECK(!vf_animation_views(model));
    list->capacity++;
    surfaces[32].previous = surfaces[1].current;
    CHECK(!vf_animation_views(model));
    surfaces[32].previous = surfaces[0].previous;
    CHECK(!vf_animation_views(model));
    surfaces[32].previous = model + 0xea8;
    CHECK(!vf_animation_views(model));
    surfaces[32].previous = surfaces[32].current + 0x48;
    *(uint32_t *)(surfaces[0].previous + 4) = 0x80000000u;
    *(void **)(surfaces[0].previous + 8) = buffers;
    CHECK(!vf_animation_views(model));
    *(void **)(surfaces[0].previous + 8) = NULL;
    *(void **)(surfaces[1].previous + 8) = buffers;
    CHECK(!view_drops);
    vf_animation_hook(model);
    CHECK(view_drops == 33 && model_purges == 2);
    for (i = 0; i < 33; ++i)
        CHECK(!surfaces[i].previous && surfaces[i].current == buffers + 2*i*0x48);
    CHECK(!vf_animation_views(model));
    list->count = 1;
    animation.width = 0x28;
    surfaces[0].previous = buffers + 0x48;
    CHECK(vf_animation_views(model) == 1 && view_drops == 34);
    free(buffers);
}

static DWORD sound_worker;
static int sound_ticks, sound_drops, still_held;
static unsigned char emitter[0x2200];
static void sound_finish(void *data)
{
    sound_ptr p = data;
    unsigned head = *(unsigned *)(p + EM_HEAD);
    sound_ptr *done = (sound_ptr *)(p + EM_DONE);
    int second_list = *(int *)(p + EM_LIST_B + 8);
    CHECK(data == emitter);
    CHECK((*(unsigned *)(p + EM_TAIL) - head) % 64 == (second_list ? 2u : 1u));
    CHECK(done[head] == p + EM_COOKIE_BASE);
    if (second_list) CHECK(done[(head + 1) % 64] == p + EM_COOKIE_BASE + 63 * EM_COOKIE_SIZE);
    *(unsigned *)(p + EM_HEAD) = *(unsigned *)(p + EM_TAIL);
    *(int *)(p + EM_LIST_A + 8) = 0;
    *(int *)(p + EM_LIST_B + 8) = 0;
    ++sound_ticks;
}
static unsigned char sound_busy(void *p, unsigned char flag)
{
    CHECK(p == emitter && flag == 1);
    return (unsigned char)still_held;
}
static void sound_destroy(void *p)
{
    CHECK(p == emitter && !still_held);
    CHECK(!*(int *)(emitter + EM_LIST_A + 8));
    CHECK(!*(int *)(emitter + EM_LIST_B + 8));
    ++sound_drops;
}
static void sound_delete(void *p, size_t size)
{
    CHECK(p == emitter && size == sizeof emitter && sound_drops == 1);
}

static void test_sound(void)
{
    sound_ptr w = world, log = w + SW_LOG, slots[2] = {emitter, emitter};
    sound_list *a = (sound_list *)(w + SW_ACTIVE), *b = (sound_list *)(w + SW_PENDING);
    sound_list *l = (sound_list *)(emitter + EM_LIST_A), *r = (sound_list *)(emitter + EM_LIST_B);
    sound_ptr *queue = (sound_ptr *)(emitter + EM_DONE);
    sound_ptr cookie = emitter + EM_COOKIE_BASE;
    memset(w, 0, 0x2100);
    sounds.type = table;
    sounds.caller = destroy;
    sounds.worker = &sound_worker;
    sounds.tick = sound_finish;
    sounds.held = sound_busy;
    sounds.destroy = sound_destroy;
    sounds.release = sound_delete;
    *(void **)w = table;
    *(sound_ptr *)emitter = w;
    *(sound_ptr *)(emitter + EM_OWNER) = emitter;
    l->items = (sound_ptr *)((sound_ptr)l + 0x18);
    r->items = (sound_ptr *)((sound_ptr)r + 0x18);
    l->capacity = r->capacity = 64;
    l->count = 1;
    l->items[0] = cookie;
    b->items = slots;
    b->count = b->capacity = 2;
    queue[63] = queue[0] = cookie;
    *(unsigned *)(emitter + EM_HEAD) = 63;
    *(unsigned *)(emitter + EM_TAIL) = 1;
    CHECK(!vf_sound_world(log, destroy));
    b->count = 1;
    CHECK(!vf_sound_world(log, destroy + 1));
    enabled = 0;
    CHECK(!vf_sound_world(log, destroy));
    enabled = 1;
    a->items = slots + 1;
    a->count = a->capacity = 1;
    CHECK(!vf_sound_world(log, destroy));
    a->count = 0;
    sound_worker = GetCurrentThreadId();
    CHECK(!vf_sound_world(log, destroy));
    sound_worker = 0;
    *(sound_ptr *)emitter = other;
    CHECK(!vf_sound_world(log, destroy));
    *(sound_ptr *)emitter = w;
    *(unsigned short *)(emitter + 0x2142) = 2;
    CHECK(!vf_sound_world(log, destroy));
    *(unsigned short *)(emitter + 0x2142) = 0;
    *(void **)(cookie + 0x30) = other;
    CHECK(!vf_sound_world(log, destroy));
    *(void **)(cookie + 0x30) = NULL;
    queue[0] = cookie + EM_COOKIE_SIZE;
    CHECK(!vf_sound_world(log, destroy));
    queue[0] = cookie;
    *(unsigned *)(emitter + EM_TAIL) = 63;
    CHECK(!vf_sound_world(log, destroy));
    *(unsigned *)(emitter + EM_TAIL) = 1;
    CHECK(!sound_ticks && !sound_drops && slots[0] == emitter);
    still_held = 1;
    CHECK(!vf_sound_world(log, destroy));
    CHECK(sound_ticks == 1 && !sound_drops && slots[0] == emitter);
    still_held = 0;
    CHECK(vf_sound_world(log, destroy) == 1);
    CHECK(sound_ticks == 1 && sound_drops == 1 && !slots[0]);
    CHECK(!vf_sound_world(log, destroy));

    /* A second list can use the last cookie. Preserve delivery order when
     * duplicates straddle the wrap and reject any work queued after stop. */
    sound_ticks = sound_drops = 0;
    slots[0] = emitter;
    l->count = r->count = 1;
    r->items[0] = cookie + 63 * EM_COOKIE_SIZE;
    queue[62] = queue[0] = cookie;
    queue[63] = r->items[0];
    *(unsigned *)(emitter + EM_HEAD) = 62;
    *(unsigned *)(emitter + 0x200) = 1;
    CHECK(!vf_sound_world(log, destroy) && !sound_ticks);
    *(unsigned *)(emitter + 0x200) = 0;
    CHECK(vf_sound_world(log, destroy) == 1);
    CHECK(sound_ticks == 1 && sound_drops == 1 && !slots[0]);
}

enum { MANY_FLARES = 177 }; /* Flare records in the stock foundry module. */
static unsigned char flare_a[0xef0], flare_b[0xef0], combined[0xe90];
static unsigned char geos[MANY_FLARES][8 + 3*0x120];
static int elements, arrays, tearing, flare_mode;

static void element_destroy(void *p)
{
    /* All borrower surfaces must already be gone. */
    CHECK(!tearing && arrays < MANY_FLARES);
    CHECK(p == geos[arrays] + 8 + (2 - elements % 3) * flares.stride);
    ++elements;
}

static void array_release(void *p, size_t n)
{
    CHECK(!tearing && p == geos[arrays] && n == 8 + flares.stride*3);
    CHECK(elements == 3*(arrays + 1));
    ++arrays;
}

static void render_destroy(void *w, uintptr_t x, uintptr_t y, uintptr_t z)
{
    flare_models *models = (flare_models *)((flare_ptr)w + flares.list);
    CHECK(x == 2 && y == 3 && z == 4);
    tearing = 1;
    vf_capture_flare(flare_a, 1, destroy);
    vf_capture_flare(flare_b, flare_mode == 1 ? 0 : 1, flare_mode == 2 ? destroy + 1 : destroy);
    CHECK(!elements && !arrays);
    if (flare_mode != 3) *(void **)((flare_ptr)w + flares.borrower) = NULL;
    if (flare_mode != 4) models->count = 0;
    tearing = 0;
}

static size_t run_flares(int mode)
{
    flare_models *models = (flare_models *)(world + flares.list);
    flare_ptr entries[] = { flare_a, NULL, combined, flare_b };
    flare_mode = mode;
    models->data = entries;
    models->count = models->capacity = 4;
    *(void **)(world + flares.borrower) = combined;
    if (mode == 5) entries[2] = NULL;
    elements = arrays = 0;
    return vf_render_end(world, 2, 3, 4);
}

static void destroy_many(void *w, uintptr_t x, uintptr_t y, uintptr_t z)
{
    flare_models *models = (flare_models *)((flare_ptr)w + flares.list);
    int i;
    CHECK(x == 2 && y == 3 && z == 4);
    tearing = 1;
    for (i = 0; i < MANY_FLARES; ++i)
        vf_capture_flare(models->data[i], 1, destroy);
    CHECK(!elements && !arrays);
    *(void **)((flare_ptr)w + flares.borrower) = NULL;
    models->count = 0;
    tearing = 0;
}

static void test_many_flares(void)
{
    static unsigned char owners[MANY_FLARES][sizeof flare_a];
    flare_ptr entries[MANY_FLARES + 1];
    flare_models *models = (flare_models *)(world + flares.list);
    int i;
    for (i = 0; i < MANY_FLARES; ++i) {
        entries[i] = memcpy(owners[i], flare_a, sizeof flare_a);
        *(size_t *)geos[i] = 3;
        *(void **)(entries[i] + 0xea8) = geos[i] + 8;
    }
    entries[i] = combined;
    models->data = entries;
    models->count = models->capacity = MANY_FLARES + 1;
    *(void **)(world + flares.borrower) = combined;
    elements = arrays = 0;
    flares.world = destroy_many;
    CHECK(vf_render_end(world, 2, 3, 4) == MANY_FLARES);
    CHECK(!closing_world && arrays == MANY_FLARES && elements == 3 * MANY_FLARES);
    flares.world = render_destroy;
}

static void test_flares(void)
{
    int i;
    void *type[20] = {0}, *base_type[20] = {0};
    *(void **)world = table;
    *(void **)flare_a = *(void **)flare_b = type;
    *(void **)combined = base_type;
    *(void **)(flare_a + 0xc0) = *(void **)(flare_b + 0xc0) = world;
    *(void **)(flare_a + 0xea8) = geos[0] + 8;
    *(void **)(flare_b + 0xea8) = geos[1] + 8;
    *(size_t *)geos[0] = *(size_t *)geos[1] = 3;
    flares.world_type = table;
    flares.model_type = type;
    flares.borrower_type = base_type;
    flares.deleting = type[19] = destroy;
    flares.clear = base_type[12] = destroy + 16;
    flares.list = 0x9138;
    flares.borrower = 0x9120;
    flares.stride = 0x120;
    flares.world = render_destroy;
    flares.element = element_destroy;
    flares.release = array_release;
    flares.caller = destroy;
    enabled = 0;
    CHECK(!run_flares(0));
    enabled = 1;
    for (i = 1; i <= 5; ++i) CHECK(!run_flares(i) && !closing_world);
    *(void **)(flare_b + 0xc0) = other;
    CHECK(!run_flares(0));
    *(void **)(flare_b + 0xc0) = world;
    *(void **)(flare_b + 0xea8) = geos[0] + 8;
    CHECK(!run_flares(0));
    *(void **)(flare_b + 0xea8) = geos[1] + 8;
    *(size_t *)geos[1] = SIZE_MAX;
    CHECK(!run_flares(0));
    *(size_t *)geos[1] = 3;
    CHECK(run_flares(0) == 2 && arrays == 2 && elements == 6);
    test_many_flares();
    flares.list = 0x90f8;
    flares.borrower = 0x90e0;
    flares.stride = 0xe0;
    CHECK(run_flares(0) == 2 && arrays == 2 && elements == 6);
    test_many_flares();
}

static unsigned char cm_model[192], cm_clip[304];
static int cm_releases, cm_ended, cm_hold, cm_reject;

static void *cm_dispose(void *model, unsigned flags)
{
    CHECK(model == cm_model && flags == 1);
    CHECK(cm_reject || (cm_ended && !cm_at(world, CM_CLIP)));
    ++cm_releases;
    return model;
}

static void cm_shutdown(void *game_ptr, uintptr_t a, uintptr_t b, uintptr_t c)
{
    CHECK(game_ptr == world && a == 1 && b == 2 && c == 3);
    CHECK(!cm_ended && !cm_releases);
    if (!cm_hold) *(cm_ptr *)(world + CM_CLIP) = NULL;
    ++cm_ended;
}

static void test_collision(void)
{
    void *output[4] = {0};
    cm_delete_fn vt[] = {cm_dispose};
    int i;
    collision.end = cm_shutdown;
    collision.release = cm_dispose;
    collision.model_type = vt;
    collision.game_type = table;
    *(void **)world = table;
    *(void **)cm_model = vt;
    *(cm_ptr *)(cm_model + CM_ROWS) = other;
    *(cm_ptr *)(world + CM_FIRST) = *(cm_ptr *)(world + CM_INITIAL) = cm_model;
    *(cm_ptr *)(cm_clip + CM_CLIP_OWNER) = world + CM_CLIP;
    output[3] = cm_model;
    for (i = 0; i < 10; ++i) {
        cm_ended = cm_releases = 0;
        cm_hold = i == 1;
        *(cm_ptr *)(world + CM_CLIP) = i == 9 ? NULL : cm_clip;
        *(cm_ptr *)(cm_clip + CM_BORROWED) = i == 2 ? other : cm_model;
        *(cm_ptr *)(world + CM_NEXT) = i == 3 ? other : cm_model;
        *(cm_ptr *)(cm_model + CM_MANAGER) = i == 4 ? other : NULL;
        *(unsigned *)(cm_model + CM_LINK) = i == 5;
        enabled = i != 6;
        if (i) sh_vanilla_collision_built(output, 0);
        if (i == 7) *(cm_ptr *)(cm_model + CM_ROWS) = NULL;
        if (i == 8) sh_vanilla_collision_built(output, 0);
        CHECK(cm_end(world, 1, 2, 3) == (i >= 8));
        CHECK(cm_ended == 1 && cm_releases == (i >= 8) && !collision.builds);
        *(cm_ptr *)(cm_model + CM_ROWS) = other;
    }
    cm_reject = 1;
    cm_releases = 0;
    sh_vanilla_collision_built(output, 7);
    CHECK(!cm_releases && output[3] == cm_model);
    sh_vanilla_collision_built(output, CM_REJECTED);
    sh_vanilla_collision_built(output, CM_REJECTED);
    CHECK(cm_releases == 1 && !output[3] && !collision.builds);
}

static uint8_t suit_bytes[0xb98];
static suit_machine machine;
static suit_callbacks callbacks[SUIT_STATES];
static uint32_t suit_transitions[8];
static int suit_resized, suit_destroyed, suit_freed, suit_replaced;

static void suit_native_end(void *s, uintptr_t a, uintptr_t b, uintptr_t c)
{
    CHECK(s == suit_bytes && a == 1 && b == 2 && c == 3);
    CHECK(!suit_resized && !suit_freed);
    ++suit_destroyed;
    if (suit_replaced) *(suit_machine **)(suit_bytes + SUIT_MACHINE) = NULL;
}

static unsigned char suit_native_resize(void *list, int n)
{
    CHECK(suit_destroyed == 1 && !suit_freed);
    CHECK(list == &machine.transitions && n == 0);
    machine.transitions = NULL;
    machine.count = machine.capacity = 0;
    ++suit_resized;
    return 1;
}

static void suit_native_delete(void *ptr, size_t size)
{
    CHECK(suit_destroyed == 1 && suit_resized == 1);
    CHECK(!*(suit_machine **)(suit_bytes + SUIT_MACHINE));
    if (suit_freed < SUIT_STATES)
        CHECK(ptr == callbacks + SUIT_STATES - 1 - suit_freed && size == 24);
    else
        CHECK(ptr == &machine && size == 96);
    ++suit_freed;
}

static void test_suit(void)
{
    int i, variant;
    suit_machine **slot = (suit_machine **)(suit_bytes + SUIT_MACHINE);
    CHECK(sizeof(machine) == 96 && offsetof(suit_machine, owner) == 0x58);
    suits.type = table;
    suits.caller = destroy;
    suits.destroy = suit_native_end;
    suits.resize = suit_native_resize;
    suits.release = suit_native_delete;
    for (i = 0; i < SUIT_STATES; ++i)
        suits.expected[i].enter = destroy + i;
    for (variant = 0; variant <= 9; ++variant) {
        const void *caller = destroy;
        suit_resized = suit_destroyed = suit_freed = 0;
        enabled = variant != 0;
        *(void **)suit_bytes = variant == 1 ? different : table;
        *slot = &machine;
        machine.owner = variant == 2 ? other : suit_bytes;
        machine.transitions = suit_transitions;
        machine.count = 6;
        machine.capacity = variant == 3 ? 2 : 8;
        machine.flags = variant == 4 ? 0x2050000 : 0x50000;
        suit_replaced = variant == 5;
        for (i = 0; i < SUIT_STATES; ++i) {
            callbacks[i] = suits.expected[i];
            machine.callbacks[i] = callbacks + i;
        }
        if (variant == 6) machine.callbacks[4] = callbacks;
        if (variant == 7) callbacks[3].update = other;
        if (variant == 8) caller = other;
        vf_suit_end(suit_bytes, 1, 2, 3, caller);
        CHECK(suit_destroyed == 1);
        if (variant == 9) CHECK(suit_freed == 6 && suit_resized == 1 && !*slot);
        else CHECK(!suit_freed && !suit_resized);
    }
}

static __declspec(align(16)) uint8_t job_blocks[2][112];
static vf_page_queue page_queues[2];
static int resets, released_jobs, keep_old, bad_replacement;

static void page_reset(vf_page_queue *q, int capacity)
{
    CHECK(!released_jobs && capacity == 16);
    CHECK(q->job == job_blocks[0] + 16);
    ++resets;
    q->mask = capacity - 1;
    q->complete = 1;
    if (!keep_old) q->job = bad_replacement ? NULL : job_blocks[1] + 16;
}

static void page_release(void *allocator, void *p, int alignment)
{
    CHECK(allocator == *vt_jobs.allocator);
    CHECK(p == job_blocks[0] + 16 && alignment == 16);
    CHECK(resets == 1 && !released_jobs);
    ++released_jobs;
}

static void test_vt_jobs(void)
{
    static vf_vt_free_fn ops[3] = {NULL, NULL, page_release};
    static vf_vt_free_fn *table_ptr = ops;
    static void *allocator = &table_ptr;
    int i, variant;
    vt_jobs.init = page_reset;
    vt_jobs.allocator = &allocator;
    vt_jobs.caller[0] = destroy;
    vt_jobs.caller[1] = destroy + 1;
    CHECK(sizeof(vf_page_queue) == 0x28 && offsetof(vf_page_queue, job) == 0x20);
    for (variant = 0; variant < 11; ++variant) {
        vf_page_queue *q = &page_queues[variant & 1];
        vf_page_queue *peer = &page_queues[(variant & 1) ^ 1];
        const void *caller = vt_jobs.caller[variant & 1];
        for (i = 0; i < 2; ++i) {
            *(uint32_t *)job_blocks[i] = 0x00100027;
            *(uint64_t *)(job_blocks[i] + 8) = 72;
            *(uint32_t *)(job_blocks[i] + 4) = 0x12345;
            *(uint32_t *)(job_blocks[i] + 88) = 0x12345;
        }
        released_jobs = resets = 0;
        q->job = job_blocks[0] + 16;
        q->pages = table;
        q->complete = variant != 0;
        enabled = variant != 1;
        if (variant == 2) caller = other;
        if (variant == 3) job_blocks[0][0] = 0;
        if (variant == 4) job_blocks[0][8] = 71;
        if (variant == 5) job_blocks[0][88] = 0;
        peer->job = variant == 6 ? q->job : NULL;
        keep_old = variant == 7;
        bad_replacement = variant == 8;
        vf_vt_reset(q, 16, caller);
        CHECK(resets == 1 && released_jobs == (variant >= 9));
        if (!keep_old && !bad_replacement) CHECK(q->job == job_blocks[1] + 16);
    }
}

static unsigned char hot_model[0x1000], hot_geometry_a[0x120], hot_geometry_b[0x120];
static unsigned char hot_row[0x60];
static int hot_destroyed, hot_elements, hot_deleted, hot_replace;

static void hot_mock_build(void *self)
{
    CHECK(self == hot_model);
    if (hot_replace) *(hot_ptr *)(hot_row + 0x18) = hot_geometry_b;
}

static void hot_mock_end(void *self)
{
    CHECK(self == hot_model && !hot_deleted && !hot_elements);
    *(int *)(hot_model + 0xae8) = 0;
    ++hot_destroyed;
}

static void hot_mock_element(void *p)
{
    CHECK(hot_destroyed == 1 && !*(void **)((hot_ptr)p + 0x70));
    CHECK(p == hot_geometry_b || p == hot_geometry_a);
    ++hot_elements;
}

static void hot_mock_free(void *p, size_t bytes)
{
    CHECK(hot_elements == hot_deleted + 1 && bytes == hot.bytes);
    CHECK(p == hot_geometry_b || p == hot_geometry_a);
    ++hot_deleted;
}

static void test_hotbox(void)
{
    void *type[20] = {0};
    int gl, i;
    hot.type = type;
    hot.clear = type[12] = other;
    hot.destroy = hot_mock_end;
    hot.build = hot_mock_build;
    hot.element = hot_mock_element;
    hot.release = hot_mock_free;
    for (gl = 0; gl <= 1; ++gl) {
        hot.width = gl ? 0x28 : 0x48;
        hot.bytes = gl ? 0xe0 : 0x120;
        hot.index = gl ? 0xf10 : 0xf70;
        for (i = 0; i < 10; ++i) {
            int k;
            hot_ptr g = hot_geometry_a;
            memset(hot_model, 0, sizeof hot_model);
            memset(g, 0, hot.bytes);
            *(void **)hot_model = type;
            *(hot_ptr *)(hot_model + 0xae0) = hot_row;
            *(int *)(hot_model + 0xae8) = *(int *)(hot_model + 0xaec) = 1;
            *(hot_ptr *)(hot_row + 0x18) = g;
            hot_row[0x20] = i == 1 ? 0 : 1;
            *(unsigned *)(g + 0x20) = 36;
            *(unsigned *)(g + 0x24) = 24;
            *(void **)(g + 0x70) = other;
            for (k = 0; k < 2; ++k) {
                hot_ptr owner = hot_model + (k ? hot.index : 0xe90);
                hot_ptr view = g + 0x88 + k * hot.width;
                *(unsigned *)owner = *(unsigned *)view = k ? 72 : 1152;
                *(unsigned *)(owner + 4) = 0x80000000u;
                *(void **)(owner + 8) = *(void **)(view + 8) = destroy + k;
            }
            if (i == 2) *(int *)(hot_model + hot.index - 8) = 3;
            if (i == 3) *(void **)(g + 0x78) = other;
            if (i == 4) *(void **)(g + 0x90) = other;
            if (i == 5) *(int *)(g + 0x8c) = -1;
            if (i == 6) *(void **)(g + 0x70) = NULL;
            enabled = i != 0;
            hot_destroyed = hot_deleted = hot_elements = 0;
            hot_replace = i == 9;
            memcpy(hot_geometry_b, g, hot.bytes);
            if (i >= 8) hot_refresh(hot_model);
            CHECK(!hot_deleted && !hot_elements);
            hot_end(hot_model);
            CHECK(hot_destroyed == 1 && !hot.retired);
            CHECK(hot_deleted == (i < 7 ? 0 : i == 9 ? 2 : 1));
        }
    }
}

static int spawn_removed, spawn_ended, spawn_stuck;
static void fake_remove_source(void *command, unsigned id)
{
    spawn_sources *list = (spawn_sources *)((uint8_t *)command + 0x90);
    CHECK(id == 100 + (unsigned)list->count);
    ++spawn_removed;
    if (!spawn_stuck) --list->count;
}
static void fake_spawn_end(void *command)
{
    CHECK(command != NULL);
    ++spawn_ended;
}

static void test_spawn_sources(void)
{
    spawn_remove_fn methods[16] = {0};
    uint8_t command[0xf8] = {0}, a[16] = {0}, b[16] = {0};
    uint8_t *items[] = {a, b};
    spawn_sources *list = (spawn_sources *)(command + 0x90);
    *(unsigned *)(a + 8) = 101;
    *(unsigned *)(b + 8) = 102;
    *(void **)command = methods;
    *(void **)(command + 0xa8) = a;
    *(void **)(command + 0xb0) = b;
    scoring.type = methods;
    scoring.end = fake_spawn_end;
    scoring.remove = methods[15] = fake_remove_source;
    list->items = items;
    list->capacity = list->count = 2;
    enabled = 0;
    vf_spawn_end(command);
    enabled = 1;
    methods[15] = NULL;
    vf_spawn_end(command);
    methods[15] = fake_remove_source;
    list->capacity = 1;
    vf_spawn_end(command);
    CHECK(spawn_ended == 3 && !spawn_removed);
    list->capacity = 2;
    spawn_stuck = 1;
    vf_spawn_end(command);
    CHECK(spawn_removed == 1 && list->count == 2);
    spawn_stuck = 0;
    vf_spawn_end(command);
    vf_spawn_end(command);
    CHECK(spawn_ended == 6 && spawn_removed == 3 && list->count == 0);
    memset(&scoring, 0, sizeof scoring);
}

static ik_table rig_tables[3];
static int rig_count, rig_disposals, rig_removals, rig_drains;
static ik_table *fake_rig_new(void *owner)
{
    ik_table *t = &rig_tables[rig_count++];
    t->world = owner;
    return t;
}
static void fake_rig_end(ik_table *t)
{
    ++rig_disposals;
    t->world = NULL;
}
static void fake_rig_remove(ik_table *t, unsigned i)
{
    CHECK(i < 8 && t->slots[i].clip && *(void **)(t->slots[i].clip + 0x70) == t->world);
    CHECK(rig_drains == 1);
    t->slots[i].clip = NULL;
    ++rig_removals;
}
static void fake_rig_shutdown(void *owner)
{
    CHECK(owner == world);
    CHECK(rig_removals == (rig_drains ? 2 : 0));
    ++rig_drains;
}
static void test_rig_slots(void)
{
    uint8_t clips[6][0x130] = {0};
    ik.create = fake_rig_new;
    ik.end = fake_rig_end;
    ik.remove = fake_rig_remove;
    ik.shutdown = fake_rig_shutdown;
    ik_table *t = ik_create(world), *early = ik_create(world), *foreign = ik_create(other);
    for (int i = 0; i < 6; ++i) *(void **)(clips[i] + 0x70) = world;
    t->slots[0].clip = clips[0];
    t->slots[7].clip = clips[1];
    t->slots[1].clip = clips[2];
    clips[2][9] = 1;
    t->slots[2].clip = clips[3];
    *(void **)(clips[3] + 0x70) = other;
    early->slots[0].clip = clips[4];
    foreign->slots[0].clip = clips[5];
    ik_end(early);
    enabled = 0;
    ik_shutdown(world);
    enabled = 1;
    ik_shutdown(world);
    ik_shutdown(world);
    CHECK(!t->slots[0].clip && !t->slots[7].clip);
    CHECK(t->slots[1].clip == clips[2] && t->slots[2].clip == clips[3]);
    CHECK(early->slots[0].clip == clips[4] && foreign->slots[0].clip == clips[5]);
    ik_end(t);
    ik_end(foreign);
    CHECK(!ik.tables && rig_drains == 3 && rig_disposals == 3 && rig_removals == 2);
}

static uint8_t surface_model[0xb00], surface_proxy[0xd10], surface_old[18][0x930];
static int proxy_closed, surface_cleared, surface_freed, surface_keep;
static void fake_commit(void *model)
{
    surface_list *src = (surface_list *)(surface_model + 0xae0);
    surface_list *dst = (surface_list *)(surface_proxy + 0xa40);
    CHECK(model == surface_model);
    if (!surface_keep) memcpy(dst->rows, src->rows, src->count * sizeof(surface_row));
}
static void fake_proxy_end(void *proxy)
{
    CHECK(proxy == surface_proxy || proxy == other);
    if (proxy == surface_proxy) proxy_closed++;
}
static void fake_parameter_clear(void *copy)
{
    CHECK(proxy_closed == 1 && copy && surface_inline(copy));
    ++surface_cleared;
}
static void fake_parameter_free(void *copy, size_t bytes)
{
    CHECK(surface_cleared == surface_freed + 1 && bytes == 0x30);
    CHECK(copy >= (void *)surface_old && copy < (void *)(surface_old + _countof(surface_old)));
    ++surface_freed;
}
static void test_surface_transfer(void)
{
    uint8_t source[18][0x30] = {0};
    surface_row rows[18] = {0}, committed[18] = {0};
    surface_list *src = (surface_list *)(surface_model + 0xae0);
    surface_list *dst = (surface_list *)(surface_proxy + 0xa40);
    *(void **)(surface_model + 0x28) = surface_proxy;
    src->rows = rows;
    dst->rows = committed;
    src->capacity = src->count = dst->capacity = dst->count = 18;
    surface.commit = fake_commit;
    surface.destroy = fake_proxy_end;
    surface.clear = fake_parameter_clear;
    surface.release = fake_parameter_free;
    for (int i = 0; i < 18; ++i) {
        uint8_t *p = surface_old[i];
        *(void **)p = p + 0x30;
        *(void **)(p + 0x18) = p + 0x330;
        *(unsigned *)(p + 0xc) = *(unsigned *)(p + 0x24) = 96;
        rows[i].parameters = source[i];
        committed[i].parameters = p;
    }
    surface_keep = 1;
    vf_surface_commit(surface_model);
    CHECK(!surface.retired);
    surface_keep = 0;
    enabled = 0;
    vf_surface_commit(surface_model);
    CHECK(!surface.retired);
    enabled = 1;
    for (int i = 0; i < 18; ++i) committed[i].parameters = surface_old[i];
    committed[1].parameters = surface_old[0];   /* duplicate destination */
    rows[3].parameters = surface_old[2];        /* borrowed in another source row */
    *(unsigned *)(surface_old[4] + 0xc) = 0;   /* foreign layout */
    rows[5].parameters = NULL;
    vf_surface_commit(surface_model);
    CHECK(surface.retired && !surface_freed && !memcmp(committed, rows, sizeof rows));
    vf_surface_commit(surface_model);
    vf_surface_end(other);
    CHECK(!surface_freed);
    enabled = 0; /* an already displaced copy still needs to retire */
    vf_surface_end(surface_proxy);
    CHECK(surface_freed == 13 && surface_cleared == 13 && !surface.retired);
    enabled = 1;
}

static int pool_resize_calls, pool_resize_last_force, pool_acquire_calls;
static void fake_pool_resize(void *g, void *d, int force)
{
    CHECK(g == world && d != NULL);
    ++pool_resize_calls;
    pool_resize_last_force = force;
}
static void *fake_pool_acquire(void *g, void *d)
{
    CHECK(g == world && d != NULL);
    ++pool_acquire_calls;
    return first;
}
static void test_decl_pool_sync(void)
{
    uint8_t decl_a[0x130] = {0}, decl_b[0x130] = {0}, decl_c[0x130] = {0};
    uint8_t pool_0[0x48] = {0}, pool_1[0x48] = {0};
    vf_object per_def[2] = { pool_0, pool_1 };
    vf_list *l = (vf_list *)(world + WORLD_POOLS + 0x18);
    memset(world, 0, sizeof world);
    *(vf_object *)pool_0 = decl_b;
    *(vf_object *)pool_1 = decl_a;
    list(world + WORLD_POOLS + 0x18, per_def, 2);
    pool_sync.resize = fake_pool_resize;
    pool_sync.acquire = fake_pool_acquire;

    /* Fast path: already bound to this world's matching pool or unpooled (-1). */
    *(int *)(decl_a + DECL_POOL_INDEX) = 1;
    CHECK(vf_sync_decl_pool(world, decl_a) == 0 && *(int *)(decl_a + DECL_POOL_INDEX) == 1);
    *(int *)(decl_c + DECL_POOL_INDEX) = -1;
    CHECK(vf_sync_decl_pool(world, decl_c) == 0 && *(int *)(decl_c + DECL_POOL_INDEX) == -1);

    /* Stale cross-world index pointing at decl_b's slot rebounds to decl_a's real slot (1). */
    *(int *)(decl_a + DECL_POOL_INDEX) = 0;
    CHECK(vf_sync_decl_pool(world, decl_a) == 1 && *(int *)(decl_a + DECL_POOL_INDEX) == 1);

    /* Stale cross-world index for a decl not yet pooled in this world resets to -1. */
    *(int *)(decl_c + DECL_POOL_INDEX) = 0;
    vf_pool_resize_hook(world, decl_c, 5);
    CHECK(pool_resize_calls == 1 && pool_resize_last_force == 5 && *(int *)(decl_c + DECL_POOL_INDEX) == -1);

    /* Out-of-range index on acquire resets to -1 before native GetOrCreatePool runs. */
    *(int *)(decl_c + DECL_POOL_INDEX) = 19;
    CHECK(vf_pool_acquire_hook(world, decl_c) == first && pool_acquire_calls == 1);
    CHECK(*(int *)(decl_c + DECL_POOL_INDEX) == -1);

    /* Disabled gate and malformed list guard leave poolIdx untouched. */
    *(int *)(decl_c + DECL_POOL_INDEX) = 0;
    enabled = 0;
    CHECK(vf_sync_decl_pool(world, decl_c) == 0 && *(int *)(decl_c + DECL_POOL_INDEX) == 0);
    enabled = 1;
    l->capacity = 1;
    CHECK(vf_sync_decl_pool(world, decl_c) == 0 && *(int *)(decl_c + DECL_POOL_INDEX) == 0);
    memset(&pool_sync, 0, sizeof pool_sync);
}

static int breakable_spawns;
static uintptr_t breakable_last_a9;
static const uint8_t *fake_decl_type_info(void *decl)
{
    return *(const uint8_t **)((const uint8_t *)decl + 0x120);
}
static void *fake_breakable_spawn(void *mgr, void *decl, void *pos, void *axis,
                                  void *a5, void *a6, void *a7, void *a8, uintptr_t a9)
{
    CHECK(mgr == world && pos == first && axis == second);
    CHECK(a5 == active && a6 == other && a7 == pool && a8 == group);
    (void)decl;
    ++breakable_spawns;
    breakable_last_a9 = a9;
    return first;
}
static void test_breakable_guard(void)
{
    int bounds[2] = { 140, 148 };
    uint8_t ti_low[0x70] = {0}, ti_ok[0x70] = {0}, ti_high[0x70] = {0};
    uint8_t decl_null_ti[0x130] = {0}, decl_low[0x130] = {0}, decl_ok[0x130] = {0}, decl_high[0x130] = {0};
    *(int *)(ti_low + 0x68) = 139;
    *(int *)(ti_ok + 0x68) = 144;
    *(int *)(ti_high + 0x68) = 149;
    *(void **)(decl_low + 0x120) = ti_low;
    *(void **)(decl_ok + 0x120) = ti_ok;
    *(void **)(decl_high + 0x120) = ti_high;
    breakable.spawn = fake_breakable_spawn;
    breakable.type_info = fake_decl_type_info;
    breakable.type_min = &bounds[0];
    breakable.type_max = &bounds[1];

    CHECK(vf_spawn_breakable(world, NULL, first, second, active, other, pool, group, 0x1234u) == NULL);
    CHECK(vf_spawn_breakable(world, decl_null_ti, first, second, active, other, pool, group, 0x1234u) == NULL);
    CHECK(vf_spawn_breakable(world, decl_low, first, second, active, other, pool, group, 0x1234u) == NULL);
    CHECK(vf_spawn_breakable(world, decl_high, first, second, active, other, pool, group, 0x1234u) == NULL);
    CHECK(breakable_spawns == 0);

    CHECK(vf_spawn_breakable(world, decl_ok, first, second, active, other, pool, group, 0x5678u) == first);
    CHECK(breakable_spawns == 1 && breakable_last_a9 == 0x5678u);

    enabled = 0;
    CHECK(vf_spawn_breakable(world, decl_low, first, second, active, other, pool, group, 0x9abcu) == first);
    CHECK(breakable_spawns == 2 && breakable_last_a9 == 0x9abcu);
    enabled = 1;
    memset(&breakable, 0, sizeof breakable);
}

static void test_image(const char *path)
{
    size_t size = 0, count = sig_db_count();
    static sig_result results[SIG_RESULTS_MAX];
    wchar_t wide[MAX_PATH];
    uint64_t preferred = 0;
    uint8_t *base = test_image_read(path, &size, &preferred);
    const uint8_t *dtor;
    int i;
    CHECK(base != NULL);
    if (!base) return;
    MultiByteToWideChar(CP_ACP, 0, path, -1, wide, MAX_PATH);
    CHECK(sh_host_test_bind_image(base, wide) != NULL);
    sig_resolve_all(base, results, SIG_RESULTS_MAX);
    memset(&native, 0, sizeof(native));
    vf_gui_types(results, count);
    CHECK(vf_animation_bind(results, count));
    CHECK(vf_sound_bind(results, count));
    CHECK(vf_flare_bind(results, count));
    CHECK(vf_hotbox_bind(results, count));
    CHECK(vf_vt_bind(results, count));
    CHECK(vf_suit_bind(results, count));
    CHECK(cm_bind(results, count));
    CHECK(vf_spawn_bind(results, count));
    CHECK(vf_ik_bind(results, count));
    CHECK(vf_surface_bind(results, count));
    memset(&breakable, 0, sizeof breakable);
    CHECK(vf_breakable_bind(results, count));
    CHECK(breakable.type_info && breakable.type_min && breakable.type_max == breakable.type_min + 1);
    CHECK(sig_pointer(results, count, "VfPoolResize") && sig_pointer(results, count, "VfPoolAcquire"));
    CHECK(((uint64_t *)scoring.type)[15] == preferred + ((const uint8_t *)scoring.remove - base));
    CHECK(collision.model_type && *(uint64_t *)collision.model_type ==
          preferred + ((const uint8_t *)collision.release - base));
    CHECK(flares.stride == sh_host_image_rva(base, 0x120, 0xe0));
    CHECK(flares.list == sh_host_image_rva(base, 0x9138, 0x90f8));
    CHECK(animation.width == sh_host_image_rva(base, 0x48, 0x28));
    CHECK(native.gui_type && native.delete_pages);
    for (i = 0; i < 7; ++i) CHECK(native.page_type[i] != NULL);
    dtor = sig_pointer(results, count, "VfWorldDestroy");
    CHECK(dtor && vf_call(dtor, AFTER_POOL_CLEAR - 5) == sig_pointer(results, count, "VfPoolClear"));
    CHECK(dtor && vf_call(dtor, AFTER_STATE_CLEAR - 5) == sig_pointer(results, count, "VfStateClear"));
    CHECK(vf_vtable(sig_pointer(results, count, "VfEndLevelDestroy"), 0x17, 0));
    CHECK(vf_vtable(sig_pointer(results, count, "VfWidgetListCtor"), 0x18, 0));
    CHECK(vf_vtable(sig_pointer(results, count, "VfArcadeDestroy"), 0x12, 0));
    CHECK(vf_vtable(sig_pointer(results, count, "VfArcadeInit"), 0x1a3, 1));
    CHECK(vf_vtable(sig_pointer(results, count, "VfLeaderboardDestroy"), 0x17, 0));
    CHECK(vf_vtable(sig_pointer(results, count, "VfBaseWidget"), 0x1b, 0));
    CHECK(vf_vtable(vf_call(sig_pointer(results, count, "VfFileView"), 0x32), 0x3d, 0));
    free(base);
}

int main(int argc, char **argv)
{
    int i;
    test_pools();
    test_world();
    test_widgets();
    test_views();
    test_animation();
    test_sound();
    test_flares();
    test_hotbox();
    test_vt_jobs();
    test_suit();
    test_collision();
    test_spawn_sources();
    test_rig_slots();
    test_surface_transfer();
    test_decl_pool_sync();
    test_breakable_guard();
    for (i = 1; i < argc; ++i) test_image(argv[i]);
    printf("vanilla_world_test: %d of %d checks passed\n", checks - failed, checks);
    return failed ? 1 : 0;
}
