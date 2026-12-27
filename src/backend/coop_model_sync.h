/* coop_model_sync.h -- main-thread hydration for co-op entities whose server
 * instance dynamically received a render model not declared on its entityDef
 * (for example, weapons/weaponent spawned for Campaign AI weapons lacking a
 * weaponEntityDef wrapper). Zero overhead for entities with a matching model. */
#ifndef BACKEND_COOP_MODEL_SYNC_H
#define BACKEND_COOP_MODEL_SYNC_H

#include <stdint.h>

/* Install the DeserializeEntity router and idEntity::Serialize cold-block
 * hydration thunk. Returns 1 when installed cleanly, 0 otherwise. */
int sh_coop_model_sync_install(const uint8_t *module_base);

/* Remove installed detours and release the executable thunk. */
void sh_coop_model_sync_remove(void);

#ifdef SH_COOP_MODEL_SYNC_TESTING
/* Pure helper exposed for unit tests with fake entity/serializer objects. */
typedef void *(__fastcall *sh_cms_find_res_fn)(void *mgr, uint32_t res_id);
typedef void *(__fastcall *sh_cms_find_model_fn)(void *game_local, const char *name, uint8_t load);
typedef void  (__fastcall *sh_cms_set_model_fn)(void *entity, void *model, uint8_t force);
typedef void  (__fastcall *sh_cms_on_model_changed_fn)(void *entity, void *model);

int sh_coop_model_sync_recover_test(void *entity, const uint8_t *serializer,
                                    uint32_t main_tid, void *game_local,
                                    void *md6_mgr, sh_cms_find_res_fn find_md6,
                                    void *prt_mgr, sh_cms_find_res_fn find_prt,
                                    sh_cms_find_model_fn find_model);
#endif

#endif /* BACKEND_COOP_MODEL_SYNC_H */
