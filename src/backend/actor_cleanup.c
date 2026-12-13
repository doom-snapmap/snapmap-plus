/* Stock actor transitions during model replacement and level teardown. */
#include "actor_cleanup.h"
#include "backend_log.h"
#include "patch.h"
#include "script/script_api_ai.h"

typedef void (*fx_model_fn)(void *fx, void *model);
typedef unsigned char (*model_is_fn)(void *model, int kind);
static fx_model_fn original_fx_model;

static void set_fx_model(void *fx, void *model)
{
    /* idRenderModel virtual slot 1 tests the kind. At +0xe90 a static model has
     * its backing mesh, not the MD6 decl that idFXManager uses to enumerate tags.
     * The native null path releases the old binding and refreshes tag lists. */
    if (model) {
        void **vt = *(void ***)model;
        enum { RENDERMODEL_TREEANIMATOR = 13 };
        if (!((model_is_fn)vt[1])(model, RENDERMODEL_TREEANIMATOR) ||
            !*(void **)((uint8_t *)model + 0xe90))
            model = NULL;
    }
    original_fx_model(fx, model);
}

typedef struct wave_record {
    uint8_t handle[0x18];
    void *decl;
    int32_t value, index;
    uint8_t flag;
} wave_record;

typedef struct wave_manager {
    wave_record *records;
    int32_t count;
    uint8_t lists[0x6050 - 0xc];
    void *actor, *decl;
    int32_t value, index;
    uint8_t flag;
} wave_manager;

C_ASSERT(sizeof(wave_record) == 0x30 && offsetof(wave_record, flag) == 0x28);
C_ASSERT(offsetof(wave_manager, actor) == 0x6050 && offsetof(wave_manager, flag) == 0x6068);

typedef void *(*resolve_fn)(void *handle);
typedef void (*select_fn)(wave_manager *mgr, void *actor);
typedef void (*shutdown_fn)(wave_manager *mgr);
static resolve_fn resolve_entity;
static select_fn original_select;
static shutdown_fn original_shutdown;

static void reset_selection(wave_manager *mgr)
{
    mgr->actor = NULL;
    mgr->value = 0;
    mgr->index = -1;
    mgr->flag = 0;
}

static void select_actor(wave_manager *mgr, void *actor)
{
    if (actor) {
        original_select(mgr, actor);
        return;
    }
    /* An expired handle can resolve to NULL after the spawn table is cleared.
     * Save a surviving previous owner just as a normal switch would. Never
     * select another expired handle or create a row for a missing owner. */
    if (mgr->actor) {
        for (int32_t i = 0; mgr->records && i < mgr->count; ++i) {
            wave_record *row = &mgr->records[i];
            if (resolve_entity(row->handle) != mgr->actor) continue;
            row->value = mgr->value;
            row->index = mgr->index;
            row->flag = mgr->flag;
            break;
        }
    }
    /* Wave removal still reads the second emitter group's fade from decl +0xe4. */
    reset_selection(mgr);
}

static void shutdown_waves(wave_manager *mgr)
{
    int active = mgr->count > 0 || mgr->actor != NULL;
    original_shutdown(mgr);
    reset_selection(mgr);
    mgr->decl = NULL;
    if (active) backend_log("Waveblast: cleared actor state after level shutdown");
}

#ifndef SH_ACTOR_CLEANUP_TEST
static int install_waves(const sig_result *results, size_t count, const uint8_t *base)
{
    sig_result get;
    if (sig_resolve_one(base, &SH_AI_SIGNATURES[SH_AI_SIG_ENTITY_PTR_GET], &get) != SIG_OK || !get.addr)
        return 0;
    resolve_entity = (resolve_fn)get.addr;
    original_select = (select_fn)sh_prepare_detour_sig(sig_lookup(results, count, "WaveblastSelectActor"),
                                                        (void *)select_actor, 14);
    original_shutdown = (shutdown_fn)sh_prepare_detour_sig(sig_lookup(results, count, "WaveblastShutdown"),
                                                           (void *)shutdown_waves, 16);
    if (original_select && original_shutdown &&
        sh_commit_detour((void *)original_select) == B2_PATCH_OK &&
        sh_commit_detour((void *)original_shutdown) == B2_PATCH_OK) return 1;
    if (original_shutdown && sh_uninstall_detour((void *)original_shutdown)) original_shutdown = NULL;
    if (original_select && sh_uninstall_detour((void *)original_select)) original_select = NULL;
    return 0;
}

int sh_actor_cleanup_install(const sig_result *results, size_t count, const uint8_t *base)
{
    int waves = install_waves(results, count, base);
    original_fx_model = (fx_model_fn)sh_prepare_detour_sig(sig_lookup(results, count, "FxSetAnimatorModel"),
                                                          (void *)set_fx_model, 17);
    if (original_fx_model && sh_commit_detour((void *)original_fx_model) == B2_PATCH_OK) return waves;
    if (original_fx_model && sh_uninstall_detour((void *)original_fx_model)) original_fx_model = NULL;
    return 0;
}
#endif
