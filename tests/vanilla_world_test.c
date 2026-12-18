/* Exercise the actual cleanup callbacks with a moving removal queue. */
#define WIN32_LEAN_AND_MEAN
#define SH_VANILLA_WORLD_TEST
#include "../src/backend/vanilla_world.c"
#include "../src/backend/vanilla_widgets.c"
#include "../src/backend/vanilla_files.c"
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

static void test_image(const char *path)
{
    size_t size = 0, count = sig_db_count();
    static sig_result results[SIG_RESULTS_MAX];
    wchar_t wide[MAX_PATH];
    uint8_t *base = test_image_read(path, &size, NULL);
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
    for (i = 1; i < argc; ++i) test_image(argv[i]);
    printf("vanilla_world_test: %d of %d checks passed\n", checks - failed, checks);
    return failed ? 1 : 0;
}
