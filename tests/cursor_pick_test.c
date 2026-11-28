#include "image_sites.h"
#include "../src/backend/cursor_pick.c"

static void *common, *current_world, *hit;
static int traces, commits, rollbacks, refuse_patch;

static void *world(void *owner)
{
    IMG_CHECK(owner == common);
    return current_world;
}

static void trace(unsigned char *cursor, void *selected)
{
    IMG_CHECK(selected == current_world);
    traces++;
    cursor[1] = 0;
    *(void **)(cursor + 0x70) = hit;
}

uintptr_t glb_resolve(const uint8_t *base, const char *name, glb_status *status)
{
    (void)base; (void)status;
    IMG_CHECK(!strcmp(name, "validator_manager"));
    return (uintptr_t)&common;
}

void *sh_prepare_detour_sig(const sig_result *r, void *callback, size_t stolen)
{
    IMG_CHECK(r->status == SIG_OK && callback == world_matches && stolen == 16);
    return (void *)r;
}

sh_patch_status sh_commit_detour(void *trampoline)
{
    IMG_CHECK(trampoline != NULL);
    commits++;
    return B2_PATCH_OK;
}

int sh_uninstall_detour(void *trampoline)
{
    IMG_CHECK(trampoline == g_match_hook);
    rollbacks++;
    return 1;
}

sh_patch_status code_patch_sig(const sig_result *r, const uint8_t *original, const uint8_t *bytes,
                              size_t size, sh_patch_handle *handle)
{
    IMG_CHECK(commits && size == 5 && original[0] == 0xe8 && !memcmp((void *)r->addr, original, 5));
    IMG_CHECK(!memcmp(bytes, "\x90\x90\x90\x90\x90", 5));
    if (refuse_patch) return B2_PATCH_REFUSED_VERIFY;
    handle->live = 1;
    return B2_PATCH_OK;
}

static void demand_test(void)
{
    void *methods[0x280 / sizeof(void *) + 1] = {0};
    void **table = methods;
    void *storage[0x78 / sizeof(void *)] = {0};
    unsigned char *cursor = (unsigned char *)storage;
    int models[2];
    methods[0x280 / sizeof(void *)] = world;
    common = &table;
    g_common = &common;
    g_trace = trace;
    cursor[1] = 1;
    IMG_CHECK(!world_matches(cursor, models) && traces == 0);
    cursor[0] = 1;
    IMG_CHECK(!world_matches(cursor, NULL) && traces == 0);
    current_world = models;
    hit = &models[0];
    IMG_CHECK(world_matches(cursor, &models[0]) && traces == 1 && !cursor[1]);
    IMG_CHECK(!world_matches(cursor, &models[1]) && traces == 1);
    current_world = &models[1];
    hit = &models[1];
    cursor[1] = 1;
    IMG_CHECK(world_matches(cursor, &models[1]) && traces == 2);
}

static void image_test(const char *path)
{
    const sh_build_identity *identity;
    uint8_t *base = image_open(path, &identity);
    sig_result results[SIG_RESULTS_MAX];
    size_t count = sig_db_count();
    if (!base) return;
    sig_resolve_all(base, results, SIG_RESULTS_MAX);
    g_eager_call.live = 0;
    commits = rollbacks = 0;
    refuse_patch = 1;
    IMG_CHECK(!sh_cursor_pick_install(results, count, base) && rollbacks == 1 && !g_match_hook);
    refuse_patch = 0;
    IMG_CHECK(sh_cursor_pick_install(results, count, base) && commits == 2);
    IMG_CHECK(g_trace == (trace_fn)sig_pointer(results, count, "CursorWorldTrace"));
    IMG_CHECK(sh_cursor_pick_install(results, count, base) && commits == 2);
    free(base);
}

int main(int argc, char **argv)
{
    demand_test();
    for (int i = 1; i < argc; i++) image_test(argv[i]);
    return g_image_fail;
}
