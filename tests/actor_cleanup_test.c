/* Exercise the real wrappers against synthetic engine objects. */
#define SH_ACTOR_CLEANUP_TEST
#include "../src/backend/actor_cleanup.c"
#include <stdio.h>

static int failures, queries, bindings, resolves, selects, shutdowns;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%d: %s\n", __LINE__, #x); failures++; } } while (0)
static int actor, decl;
static void *bound;

void backend_log(const char *line) { (void)line; }

static unsigned char is_tree(void *model, int kind)
{
    CHECK(model && kind == 13);
    queries++;
    return 1;
}

static unsigned char is_static(void *model, int kind)
{
    CHECK(model && kind == 13);
    queries++;
    return 0;
}

static void bind_model(void *fx, void *model)
{
    CHECK(fx == &bound);
    bindings++;
    bound = model;
}

static void test_model(void)
{
    void *tree_vt[] = { NULL, (void *)is_tree }, *static_vt[] = { NULL, (void *)is_static };
    void *model[0xe90 / sizeof(void *) + 1] = { tree_vt };
    original_fx_model = bind_model;
    model[0xe90 / sizeof(void *)] = &decl;
    set_fx_model(&bound, model);
    CHECK(bound == model);
    model[0] = static_vt;  /* same non-null backing field, incompatible type */
    set_fx_model(&bound, model);
    CHECK(!bound);
    model[0] = tree_vt;
    model[0xe90 / sizeof(void *)] = NULL;
    set_fx_model(&bound, model);
    CHECK(!bound);
    set_fx_model(&bound, NULL);
    CHECK(!bound && bindings == 4 && queries == 3);
}

static void *resolve(void *handle)
{
    resolves++;
    return *(uint8_t *)handle ? &actor : NULL;
}

static void activate(wave_manager *mgr, void *owner)
{
    CHECK(owner == &actor);
    selects++;
    mgr->actor = owner;
    mgr->decl = &decl;
    mgr->value = 23;
    mgr->index = 7;
    mgr->flag = 1;
}

static void drain(wave_manager *mgr)
{
    shutdowns++;
    CHECK(mgr->actor == &actor && mgr->decl == &decl);
    if (shutdowns == 1) {
        select_actor(mgr, NULL);
        CHECK(!mgr->actor && mgr->decl == &decl);  /* the fade still runs */
    }
    mgr->records = NULL;
    mgr->count = 0;
}

static void test_waves(void)
{
    wave_manager mgr = {0};
    wave_record rows[3] = {0};
    resolve_entity = resolve;
    original_select = activate;
    original_shutdown = drain;
    select_actor(&mgr, &actor);
    select_actor(&mgr, NULL);  /* stale selection, already empty list */
    CHECK(!mgr.actor && mgr.decl == &decl && !mgr.records && !mgr.count);
    CHECK(!mgr.value && mgr.index == -1 && !mgr.flag && !resolves);
    mgr.records = rows;
    mgr.count = 3;
    rows[1].handle[0] = rows[2].handle[0] = 1;
    select_actor(&mgr, &actor);
    select_actor(&mgr, NULL);
    CHECK(resolves == 2 && mgr.count == 3 && mgr.decl == &decl);
    CHECK(rows[1].value == 23 && rows[1].index == 7 && rows[1].flag == 1);
    CHECK(!rows[0].value && !rows[2].value && !rows[1].decl);
    select_actor(&mgr, NULL);
    CHECK(resolves == 2 && !mgr.actor && mgr.decl == &decl);
    memset(rows, 0, sizeof rows);  /* every handle expired */
    for (int play = 0; play < 2; ++play) {
        select_actor(&mgr, &actor);
        shutdown_waves(&mgr);
        CHECK(!mgr.actor && !mgr.decl && !mgr.value && mgr.index == -1 && !mgr.flag);
        CHECK(!mgr.records && !mgr.count && !rows[0].value);
    }
    CHECK(resolves == 5 && selects == 4 && shutdowns == 2);
}

int main(void)
{
    test_model();
    test_waves();
    return failures != 0;
}
