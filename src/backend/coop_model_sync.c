/* coop_model_sync.c -- general dual-renderer fix for co-op guest Error6:
 *   "idEntity::Serialize() Client and Server did not have the same render model
 *    for entity %s. Can't allocate new one on jobs. Run with gl_threadSerialize 0"
 *
 * When a networked weapon decl lacks weaponEntityDef (common on Campaign AI
 * weapons), the server spawns weapons/weaponent (no renderModelInfo.model) and
 * dynamically assigns thirdPersonMD6. On the guest, the first snapshot frame
 * arrives with *entity->GetModel() == NULL and triggers Error6 on worker jobs.
 *
 * Fix:
 *   1. Detour idGameLocal::DeserializeEntity: when a client entity slot exists
 *      and *entity->GetModel() == NULL, pass job_list = NULL so that entity's
 *      initial frame deserializes on the main thread (subsequent frames stay on
 *      worker jobs at full speed once the model is hydrated).
 *   2. Detour the cold Error6 branch of idEntity::Serialize (+0x80F, zero added
 *      instructions on the hot path): when on the main thread during client read,
 *      resolve the pending model name from [entity + 0x988/+0x98C/+0x990], call
 *      gameLocal->FindOrLoadRenderModel, call entity->OnModelChanged(model) so
 *      idTreeAnimator (+0x3DB0) and idAnimatorSerializer (+0xCF8) are bound,
 *      and resume at idEntity::Serialize's check continuation (+0x17). Any
 *      failure or worker-thread call falls straight into the original Error6
 *      with the exact original stack frame intact for SEH unwinding. */
#include "coop_model_sync.h"
#ifndef SH_COOP_MODEL_SYNC_TESTING
#include "backend_log.h"
#include "engine_globals.h"
#include "hook.h"
#include "signatures.h"
#endif
#include <windows.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CMS_ENTITY_NAME_OFF        0x388u
#define CMS_ENTITY_HAS_MODEL_OFF   0x985u
#define CMS_ENTITY_MODEL_TYPE_OFF  0x988u
#define CMS_ENTITY_MODEL_ID_OFF    0x98Cu
#define CMS_ENTITY_MODEL_NAME_OFF  0x990u
#define CMS_ENTITY_MODEL_NAME_CAP  256u

#define CMS_MODEL_TYPE_MD6         0xDu
#define CMS_MODEL_TYPE_PRT         0xEu

#define CMS_GAME_ENTITIES_OFF      0x453F8u
#define CMS_GAME_ENTITIES_MAX      0x4000

#define CMS_VT_ENTITY_GET_MODEL    0xE0u
#define CMS_VT_ENTITY_ON_MODEL     0x108u
#define CMS_VT_ENTITY_SET_MODEL    0x190u
#define CMS_VT_GAME_FIND_MODEL     0xA0u

#define CMS_POST_MD6_MGR_OFF       0xE1u
#define CMS_POST_MD6_FIND_OFF      0xE8u
#define CMS_POST_PRT_MGR_OFF       0x102u
#define CMS_POST_PRT_FIND_OFF      0x109u

#define CMS_CHECK_COLD_OFF         0x80Fu
#define CMS_CHECK_FMT_LEA_OFF      0x816u
#define CMS_CHECK_RESUME_OFF       0x17u
#define CMS_DESER_GAME_SLOT_OFF    0x2Bu
#define CMS_DESER_RESOLVE_ENT_OFF  0x42u

typedef void *(__fastcall *cms_find_res_fn)(void *mgr, uint32_t res_id);
typedef void *(__fastcall *cms_resolve_ent_fn)(void *handle);
typedef void **(__fastcall *cms_get_model_fn)(void *entity);
typedef void *(__fastcall *cms_find_model_fn)(void *game_local, const char *name, uint8_t load);
typedef void  (__fastcall *cms_set_model_fn)(void *entity, void *model, uint8_t force);
typedef void  (__fastcall *cms_on_model_fn)(void *entity, void *model);
typedef void  (__fastcall *cms_deserialize_fn)(void *game_local, void *p2, void *p3, void *p4,
                                               uint32_t p5, void *p6, uint32_t p7,
                                               int entity_idx, int spawn_id, void *job_list);

static volatile LONG     g_installed = 0;
static void             *g_tramp_deserialize = NULL;
static void             *g_tramp_cold = NULL;
static uint8_t          *g_cold_thunk = NULL;
static cms_deserialize_fn g_orig_deserialize = NULL;

static void            **g_game_local_slot = NULL;
static cms_resolve_ent_fn g_resolve_ent = NULL;
static const uint32_t   *g_main_thread_at = NULL;
static void             *g_md6_mgr = NULL;
static cms_find_res_fn   g_find_md6 = NULL;
static void             *g_prt_mgr = NULL;
static cms_find_res_fn   g_find_prt = NULL;
static volatile LONG     g_hydrated_log_count = 0;

static void *cms_rip_target(const uint8_t *insn, size_t disp_off, size_t insn_len)
{
    int32_t disp = 0;
    memcpy(&disp, insn + disp_off, 4);
    return (void *)(insn + insn_len + (int64_t)disp);
}

static int cms_copy_cstr(char *dst, size_t cap, const char *src)
{
    size_t n;
    if (!dst || cap == 0 || !src || !src[0]) return 0;
    n = strnlen(src, cap);
    if (n == 0 || n >= cap) return 0;
    memcpy(dst, src, n);
    dst[n] = '\0';
    return 1;
}

static int cms_hydrate_entity_model(void *entity, const uint8_t *serializer,
                                    uint32_t main_tid, void *game_local,
                                    void *md6_mgr, cms_find_res_fn find_md6,
                                    void *prt_mgr, cms_find_res_fn find_prt,
                                    cms_find_model_fn find_model_override)
{
    uint8_t *ent = (uint8_t *)entity;
    uint32_t model_type;
    uint32_t res_id;
    char *name_buf;
    void **ent_vt;
    void **model_slot;
    void *model = NULL;
    cms_find_model_fn find_model;

    if (!ent || !serializer || *serializer != 0u) return 0;
    if (!main_tid || GetCurrentThreadId() != main_tid) return 0;
    if (!game_local) return 0;
    if (ent[CMS_ENTITY_HAS_MODEL_OFF] == 0u) return 0;

    model_type = *(const uint32_t *)(ent + CMS_ENTITY_MODEL_TYPE_OFF);
    res_id = *(const uint32_t *)(ent + CMS_ENTITY_MODEL_ID_OFF);
    name_buf = (char *)(ent + CMS_ENTITY_MODEL_NAME_OFF);

    if (model_type == CMS_MODEL_TYPE_MD6) {
        void *res;
        if (!md6_mgr || !find_md6) return 0;
        res = find_md6(md6_mgr, res_id);
        if (!res) return 0;
        if (!cms_copy_cstr(name_buf, CMS_ENTITY_MODEL_NAME_CAP, *(const char *const *)((const uint8_t *)res + 8)))
            return 0;
    } else if (model_type == CMS_MODEL_TYPE_PRT) {
        void *res;
        if (!prt_mgr || !find_prt) return 0;
        res = find_prt(prt_mgr, res_id);
        if (!res) return 0;
        if (!cms_copy_cstr(name_buf, CMS_ENTITY_MODEL_NAME_CAP, *(const char *const *)((const uint8_t *)res + 8)))
            return 0;
    } else {
        if (strnlen(name_buf, CMS_ENTITY_MODEL_NAME_CAP) == 0u ||
            strnlen(name_buf, CMS_ENTITY_MODEL_NAME_CAP) >= CMS_ENTITY_MODEL_NAME_CAP)
            return 0;
    }

    find_model = find_model_override;
    if (!find_model) {
        void **game_vt = *(void ***)game_local;
        if (!game_vt) return 0;
        find_model = (cms_find_model_fn)game_vt[CMS_VT_GAME_FIND_MODEL / sizeof(void *)];
    }
    if (!find_model) return 0;

    model = find_model(game_local, name_buf, 1u);
    if (!model) return 0;

    ent_vt = *(void ***)ent;
    if (!ent_vt) return 0;

    /* Call OnModelChanged(entity, model) first so animated subclasses
     * (idPresentableAnimatedEntity / idWeaponEntity / idAI2) allocate
     * idTreeAnimator (+0x3DB0) and bind idAnimatorSerializer (+0xCF8). */
    if (ent_vt[CMS_VT_ENTITY_ON_MODEL / sizeof(void *)]) {
        ((cms_on_model_fn)ent_vt[CMS_VT_ENTITY_ON_MODEL / sizeof(void *)])(ent, model);
    }

    model_slot = ent_vt[CMS_VT_ENTITY_GET_MODEL / sizeof(void *)]
        ? ((cms_get_model_fn)ent_vt[CMS_VT_ENTITY_GET_MODEL / sizeof(void *)])(ent)
        : NULL;
    if (!model_slot || *model_slot == NULL) {
        if (ent_vt[CMS_VT_ENTITY_SET_MODEL / sizeof(void *)]) {
            ((cms_set_model_fn)ent_vt[CMS_VT_ENTITY_SET_MODEL / sizeof(void *)])(ent, model, 0u);
        }
        if (!model_slot || *model_slot == NULL) return 0;
    }

#ifndef SH_COOP_MODEL_SYNC_TESTING
    {
        LONG c = InterlockedIncrement(&g_hydrated_log_count);
        if (c <= 16 || (c % 64) == 0) {
            const char *ent_name = *(const char *const *)(ent + CMS_ENTITY_NAME_OFF);
            char msg[384];
            _snprintf_s(msg, sizeof msg, _TRUNCATE,
                        "COOP: hydrated dynamic render model '%s' on client entity '%s' (#%ld)",
                        name_buf, ent_name ? ent_name : "?", c);
            backend_log(msg);
        }
    }
#endif
    return 1;
}

#ifndef SH_COOP_MODEL_SYNC_TESTING

static void cms_logf(const char *fmt, ...)
{
    char buf[384];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(buf, sizeof buf, _TRUNCATE, fmt, ap);
    va_end(ap);
    backend_log(buf);
}

static int __fastcall cms_recover_callback(void *entity, const uint8_t *serializer)
{
    void *game_local = g_game_local_slot ? *g_game_local_slot : NULL;
    uint32_t main_tid = g_main_thread_at ? *g_main_thread_at : 0u;
    return cms_hydrate_entity_model(entity, serializer, main_tid, game_local,
                                    g_md6_mgr, g_find_md6, g_prt_mgr, g_find_prt, NULL);
}

static void __fastcall cms_deserialize_detour(void *game_local, void *p2, void *p3, void *p4,
                                              uint32_t p5, void *p6, uint32_t p7,
                                              int entity_idx, int spawn_id, void *job_list)
{
    if (job_list && game_local && entity_idx >= 0 && entity_idx < CMS_GAME_ENTITIES_MAX) {
        void *gl = (g_game_local_slot && *g_game_local_slot) ? *g_game_local_slot : game_local;
        void *handle = *(void *const *)((const uint8_t *)gl + CMS_GAME_ENTITIES_OFF +
                                        (size_t)entity_idx * sizeof(void *));
        void *ent = (g_resolve_ent && handle) ? g_resolve_ent(handle) : NULL;
        if (ent) {
            void **ent_vt = *(void ***)ent;
            if (ent_vt && ent_vt[CMS_VT_ENTITY_GET_MODEL / sizeof(void *)]) {
                void **model_slot = ((cms_get_model_fn)ent_vt[CMS_VT_ENTITY_GET_MODEL / sizeof(void *)])(ent);
                if (model_slot && *model_slot == NULL) {
                    /* First snapshot for a model-less client entity: deserialize on
                     * the main thread so the cold-path thunk can allocate the model. */
                    job_list = NULL;
                }
            }
        }
    }
    g_orig_deserialize(game_local, p2, p3, p4, p5, p6, p7, entity_idx, spawn_id, job_list);
}

static void emit_u8(uint8_t **p, uint8_t v)  { *(*p)++ = v; }
static void emit_u32(uint8_t **p, uint32_t v){ memcpy(*p, &v, 4); *p += 4; }
static void emit_u64(uint8_t **p, uint64_t v){ memcpy(*p, &v, 8); *p += 8; }

static uint8_t *cms_build_cold_thunk(uintptr_t recover_fn, uintptr_t resume_addr,
                                     uintptr_t fmt_addr, uintptr_t error6_addr)
{
    uint8_t *buf = (uint8_t *)VirtualAlloc(NULL, 128, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    uint8_t *p = buf;
    uint8_t *jz_disp;
    DWORD old_prot = 0;

    if (!buf) return NULL;

    /* sub rsp, 0x30 (32B shadow space + 16B alignment, preserves caller outgoing area) */
    emit_u8(&p, 0x48); emit_u8(&p, 0x83); emit_u8(&p, 0xEC); emit_u8(&p, 0x30);
    /* mov rcx, r15 (entity) */
    emit_u8(&p, 0x49); emit_u8(&p, 0x8B); emit_u8(&p, 0xCF);
    /* mov rdx, r14 (serializer) */
    emit_u8(&p, 0x49); emit_u8(&p, 0x8B); emit_u8(&p, 0xD6);
    /* mov rax, recover_fn; call rax */
    emit_u8(&p, 0x48); emit_u8(&p, 0xB8); emit_u64(&p, (uint64_t)recover_fn);
    emit_u8(&p, 0xFF); emit_u8(&p, 0xD0);
    /* add rsp, 0x30 */
    emit_u8(&p, 0x48); emit_u8(&p, 0x83); emit_u8(&p, 0xC4); emit_u8(&p, 0x30);
    /* test eax, eax; jz fail_path */
    emit_u8(&p, 0x85); emit_u8(&p, 0xC0);
    emit_u8(&p, 0x74); jz_disp = p; emit_u8(&p, 0x00);
    /* mov rax, resume_addr; jmp rax */
    emit_u8(&p, 0x48); emit_u8(&p, 0xB8); emit_u64(&p, (uint64_t)resume_addr);
    emit_u8(&p, 0xFF); emit_u8(&p, 0xE0);

    /* fail_path: RSP matches original idEntity::Serialize frame for SEH unwind. */
    *jz_disp = (uint8_t)(p - (jz_disp + 1));
    /* mov rdx, [r15 + 0x388] */
    emit_u8(&p, 0x49); emit_u8(&p, 0x8B); emit_u8(&p, 0x97); emit_u32(&p, CMS_ENTITY_NAME_OFF);
    /* mov rcx, fmt_addr */
    emit_u8(&p, 0x48); emit_u8(&p, 0xB9); emit_u64(&p, (uint64_t)fmt_addr);
    /* mov rax, error6_addr; call rax; int3 */
    emit_u8(&p, 0x48); emit_u8(&p, 0xB8); emit_u64(&p, (uint64_t)error6_addr);
    emit_u8(&p, 0xFF); emit_u8(&p, 0xD0);
    emit_u8(&p, 0xCC);

    if (!VirtualProtect(buf, 128, PAGE_EXECUTE_READ, &old_prot)) {
        VirtualFree(buf, 0, MEM_RELEASE);
        return NULL;
    }
    FlushInstructionCache(GetCurrentProcess(), buf, (SIZE_T)(p - buf));
    return buf;
}

int sh_coop_model_sync_install(const uint8_t *module_base)
{
    const uint8_t *deser_site;
    const uint8_t *check_site;
    const uint8_t *post_site;
    const uint8_t *cold_site;
    const uint8_t *fmt_lea;
    uintptr_t error6_addr;
    uintptr_t fmt_addr;

    if (InterlockedCompareExchange(&g_installed, 0, 0) != 0) return 1;
    if (!module_base) return 0;

    if (!sh_sig_available(SH_SIG_CoopDeserializeEntity) ||
        !sh_sig_available(SH_SIG_CoopEntitySerializeModelCheck) ||
        !sh_sig_available(SH_SIG_CoopEntitySerializeColdError) ||
        !sh_sig_available(SH_SIG_CoopEntityPostSerializeRead) ||
        !sh_sig_available(SH_SIG_Error6)) {
        backend_log("COOP: model-sync unavailable (required signature missing)");
        return 0;
    }

    deser_site = (const uint8_t *)sh_sig_address(SH_SIG_CoopDeserializeEntity);
    check_site = (const uint8_t *)sh_sig_address(SH_SIG_CoopEntitySerializeModelCheck);
    cold_site  = (const uint8_t *)sh_sig_address(SH_SIG_CoopEntitySerializeColdError);
    post_site  = (const uint8_t *)sh_sig_address(SH_SIG_CoopEntityPostSerializeRead);
    error6_addr = sh_sig_address(SH_SIG_Error6);
    if ((uintptr_t)(cold_site - check_site) != CMS_CHECK_COLD_OFF) {
        backend_log("COOP: model-sync cold Error6 offset mismatch");
        return 0;
    }
    fmt_lea    = cold_site + 7;

    /* Verify exact instruction anchors before decoding RIP-relative operands. */
    if (deser_site[CMS_DESER_GAME_SLOT_OFF] != 0x48 ||
        deser_site[CMS_DESER_GAME_SLOT_OFF + 1] != 0x8B ||
        deser_site[CMS_DESER_GAME_SLOT_OFF + 2] != 0x05 ||
        deser_site[CMS_DESER_RESOLVE_ENT_OFF] != 0xE8) {
        backend_log("COOP: model-sync DeserializeEntity anchor mismatch");
        return 0;
    }
    if (post_site[CMS_POST_MD6_MGR_OFF] != 0x48 || post_site[CMS_POST_MD6_MGR_OFF + 1] != 0x8D ||
        post_site[CMS_POST_MD6_MGR_OFF + 2] != 0x0D || post_site[CMS_POST_MD6_FIND_OFF] != 0xE8 ||
        post_site[CMS_POST_PRT_MGR_OFF] != 0x48 || post_site[CMS_POST_PRT_MGR_OFF + 1] != 0x8D ||
        post_site[CMS_POST_PRT_MGR_OFF + 2] != 0x0D || post_site[CMS_POST_PRT_FIND_OFF] != 0xE8) {
        backend_log("COOP: model-sync PostSerializeRead anchor mismatch");
        return 0;
    }
    if (cold_site[0] != 0x49 || cold_site[1] != 0x8B || cold_site[2] != 0x97 ||
        fmt_lea[0] != 0x48 || fmt_lea[1] != 0x8D || fmt_lea[2] != 0x0D) {
        backend_log("COOP: model-sync cold block anchor mismatch");
        return 0;
    }

    g_main_thread_at = (const uint32_t *)glb_resolve(module_base, "main_thread_id", NULL);
    if (!g_main_thread_at) {
        backend_log("COOP: model-sync unavailable (main_thread_id unresolved)");
        return 0;
    }

    g_game_local_slot = (void **)cms_rip_target(deser_site + CMS_DESER_GAME_SLOT_OFF, 3, 7);
    g_resolve_ent = (cms_resolve_ent_fn)cms_rip_target(deser_site + CMS_DESER_RESOLVE_ENT_OFF, 1, 5);
    g_md6_mgr  = cms_rip_target(post_site + CMS_POST_MD6_MGR_OFF, 3, 7);
    g_find_md6 = (cms_find_res_fn)cms_rip_target(post_site + CMS_POST_MD6_FIND_OFF, 1, 5);
    g_prt_mgr  = cms_rip_target(post_site + CMS_POST_PRT_MGR_OFF, 3, 7);
    g_find_prt = (cms_find_res_fn)cms_rip_target(post_site + CMS_POST_PRT_FIND_OFF, 1, 5);
    fmt_addr   = (uintptr_t)cms_rip_target(fmt_lea, 3, 7);

    g_cold_thunk = cms_build_cold_thunk((uintptr_t)&cms_recover_callback,
                                        (uintptr_t)(check_site + CMS_CHECK_RESUME_OFF),
                                        fmt_addr, error6_addr);
    if (!g_cold_thunk) {
        backend_log("COOP: model-sync failed to allocate cold thunk");
        return 0;
    }

    g_tramp_deserialize = hook_prepare((void *)deser_site, (void *)&cms_deserialize_detour,
                                       SH_SIG_STEAL_CoopDeserializeEntity);
    if (!g_tramp_deserialize) {
        cms_logf("COOP: model-sync DeserializeEntity hook_prepare failed: %s", hook_last_failure());
        VirtualFree(g_cold_thunk, 0, MEM_RELEASE);
        g_cold_thunk = NULL;
        return 0;
    }
    g_orig_deserialize = (cms_deserialize_fn)g_tramp_deserialize;

    g_tramp_cold = hook_prepare((void *)cold_site, (void *)g_cold_thunk,
                                SH_SIG_STEAL_CoopEntitySerializeColdError);
    if (!g_tramp_cold) {
        cms_logf("COOP: model-sync cold-block hook_prepare failed: %s", hook_last_failure());
        (void)hook_unpatch(g_tramp_deserialize);
        g_tramp_deserialize = NULL;
        g_orig_deserialize = NULL;
        VirtualFree(g_cold_thunk, 0, MEM_RELEASE);
        g_cold_thunk = NULL;
        return 0;
    }

    if (hook_commit(g_tramp_cold) != B2_PATCH_OK) {
        backend_log("COOP: model-sync cold-block hook_commit failed");
        (void)hook_unpatch(g_tramp_cold);
        (void)hook_unpatch(g_tramp_deserialize);
        g_tramp_cold = NULL;
        g_tramp_deserialize = NULL;
        g_orig_deserialize = NULL;
        VirtualFree(g_cold_thunk, 0, MEM_RELEASE);
        g_cold_thunk = NULL;
        return 0;
    }
    if (hook_commit(g_tramp_deserialize) != B2_PATCH_OK) {
        backend_log("COOP: model-sync DeserializeEntity hook_commit failed");
        (void)hook_unpatch(g_tramp_deserialize);
        (void)hook_unpatch(g_tramp_cold);
        g_tramp_deserialize = NULL;
        g_tramp_cold = NULL;
        g_orig_deserialize = NULL;
        VirtualFree(g_cold_thunk, 0, MEM_RELEASE);
        g_cold_thunk = NULL;
        return 0;
    }

    InterlockedExchange(&g_installed, 1);
    backend_log("COOP: model-sync installed (main-thread hydration active for dynamic co-op render models)");
    return 1;
}

void sh_coop_model_sync_remove(void)
{
    if (InterlockedExchange(&g_installed, 0) == 0) return;
    if (g_tramp_deserialize) {
        (void)hook_unpatch(g_tramp_deserialize);
        g_tramp_deserialize = NULL;
        g_orig_deserialize = NULL;
    }
    if (g_tramp_cold) {
        (void)hook_unpatch(g_tramp_cold);
        g_tramp_cold = NULL;
    }
    if (g_cold_thunk) {
        VirtualFree(g_cold_thunk, 0, MEM_RELEASE);
        g_cold_thunk = NULL;
    }
}

#else /* SH_COOP_MODEL_SYNC_TESTING */

int sh_coop_model_sync_recover_test(void *entity, const uint8_t *serializer,
                                    uint32_t main_tid, void *game_local,
                                    void *md6_mgr, sh_cms_find_res_fn find_md6,
                                    void *prt_mgr, sh_cms_find_res_fn find_prt,
                                    sh_cms_find_model_fn find_model)
{
    return cms_hydrate_entity_model(entity, serializer, main_tid, game_local,
                                    md6_mgr, find_md6, prt_mgr, find_prt, find_model);
}

#endif
