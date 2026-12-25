/* Entity reflection, decl commits, and prefab staging for the shared interface. Deferred work runs through
 * clone_bss_apply on the engine command drain; apply_sync marshals off-main callers and refuses a missing transport.
 * Engine-owned strings and prefab arrays need process-heap lifetime across Play and map teardown. */
#include "script/script_runtime.h"
#include "image_view.h"
#include "safe_read.h"
#include <windows.h>
#include <stdint.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "snapmap_plus_iface.h"
#include "../common/text.h"
#include "apply_engine.h"
#ifndef SH_APPLY_ENGINE_TESTING
#include "entity_properties.h"
#endif
#include "modpublished.h"
#include "modlobby.h"
#include "modpublish.h"
#include "modscope.h"
#include "modworkshop.h"
#include "prefab_mods.h"
#include "editor_toast.h"
#include "typeinfo.h"
#include "ui_bridge.h"
#include "iface_engine.h"
#include <float.h>
#include "signatures.h"
#include "process_heap_scope.h"
#include "fly_to.h"
#include "patch.h"
#include "engine_globals.h"
#include "host_image.h"
#include "overrides.h"
#include "config.h"
#include "backend_log.h"
#include "../common/wide_path.h"
#include "../fault_shield/shield_module.h"
#include "rawmap.h"
#include "editor_frame.h"
#ifndef SH_APPLY_ENGINE_TESTING
#include "asset_stage_model.h"
#include "editor_undo.h"
#include "modcache.h"
#include "modmanifest.h"
#include "modserve.h"
#endif
#include "nav_bake.h"
#include "nav_entitydef.h"
#include "nav_snapshot.h"
#include "perf.h"
#include "nav_preview.h"
#include "grid_room_native.h"
#include "engine_build.h"
#include "prefab_grab.h"
#include "entity_bounds.h"
#include "prefab_pairs.h"
#include "script/script_api_game.h"
#include <math.h>

/* Editor and entity offsets shared with iface_engine; globals use signed code anchors. */
/* Extraction-build editor RVA, kept for diagnostics. */
#define EDITOR_SINGLETON_PINNED_RVA   SH_RVA(0x2F6AD18u, 0x2FB2C08u)
#define ED_MAP_OBJ_OFF         0x204c8      /* editor+0x204c8 -> loaded-map object ptr (null off-editor) */
#define ARR_ENT_ARRAY_OFF      0x6a0        /* arrObj+0x6a0 -> entity-ptr array (8-byte entries) */
#define ARR_ENT_COUNT_OFF      0x6a8        /* arrObj+0x6a8 -> entity count (u32) */
#define ENT_VALID_OFF          0x8          /* entity[id]+8 != 0 => valid; ALSO the clone base (ent+8) */
#define ENT_CLONE_DEFSUB_OFF   0x150        /* cloneBase+0x150 = ent+0x158 = the defsub EntityClone derefs */
#define ENT_TRANSFORM_OFF      0x288        /* cloneBase+0x288: origin (3 floats) then the 3x3, module space */
/* The only volume bytes navigation reads: origin +0x288, the 3x3 at +0x294 and clipModelInfo.size at +0x2b8
 * (GridApplyEntityTree writes them contiguously). The rest of the block is scratch the engine rewrites every frame. */
#define ENT_NAV_FIELDS_OFF     0x288
#define ENT_NAV_FIELDS_LEN     0x3c
#define DECL_NAV_PATH_OFF      0x1a0        /* decl+0x1a0: nonzero only on a Blocking Volume */
#define MAP_MODULES_OFF        0x750        /* mapObj+0x750 -> module record array */
#define MAP_ENT_INSTANCE_OFF   0x6f0        /* mapObj+0x6f0 -> int per entity: its module */
/* mapObj+0x6d0 -> 64-bit words, one bit per entity id; the paste path sets the bit for each entity it creates.
 * Only folded into a fingerprint, so a wrong guess at its meaning cannot place a box wrongly. */
#define MAP_ENT_STATE_OFF      0x6d0
#define MAP_MODULE_STRIDE      0x98         /* one record, mostly scratch */
#define MOD_ORIGIN_OFF         0x0c         /* three floats */
#define MOD_ORIENT_OFF         0x18
#define MAP_MODULE_MAX         4096
#define NAV_VOLUME_MAX         4096         /* volumes the navigation can know about */
/* CommitEdit pushes the undo snapshot through *(editor+0x10). Undo and redo restore into the map object in place,
 * so the stack's cursor is what says one happened. */
#define ED_UNDO_STACK_OFF      0x10
#define UNDO_COUNT_OFF         0x08
#define UNDO_CURSOR_OFF        0x18
#define ENT_DEFSUB_OFF         0x158        /* entity[id]+0x158 -> def sub-object (commit target) */

#define DEFSUB_CLASS_OFF       0x60         /* defsub+0x60 -> classname idStr (commit dst) */
#define DEFSUB_INHERIT_OFF     0x58         /* defsub+0x58 -> inherit idStr (commit dst) */
#define DECL_BLOB_OFF          0x38         /* Decl source blob; can lag one commit */
#define ENT_COUNT_CAP         1000000u      /* sanity cap on the entity array count */

/* Pending idSnapEntityPrefab. Re-derive from the native copy/populate callers. */
#define PASTE_STAGING_OFF      0x209a8

/* Native paste requires a nonempty staged prefab and an empty selection for ID remapping. */
#define PASTE_PREFAB_ENTCOUNT_OFF 0x209e0   /* = editor+0x209a8+0x38 -> staged prefab entity count (s32) */
/* Teardown visits list capacity, not just count. */
#define PASTE_PREFAB_ENTCAP_OFF   0x209e4   /* = editor+0x209a8+0x3c -> that idList's capacity (s32) */
#define PASTE_PREFAB_ENTPTR_OFF   0x209d8   /* = editor+0x209a8+0x30 -> that idList's buffer ptr */

#define PREFAB_BLOB_STRIDE        0x1b0     /* per-entity blob stride inside that buffer */
/* Prefab blob teardown reads the idStr at +0x168. */
#define PREFAB_BLOB_NAMESTR_OFF   0x168
#define ED_MODE_OBJ_OFF           0x22330   /* editor+0x22330 -> inline EntityMode object */
#define ED_ENTITY_MODE_OFF        0x23618   /* editor+0x23618 -> active editor state id (2 == EntityMode) */
#define ED_SEL_OBJ_OFF            0x204d0   /* editor+0x204d0 -> selection object ptr */
#define SEL_COUNT_OFF             0x88      /* selObj+0x88 -> selected count (s32) */
#define SEL_HOVERED_OFF           0x2c      /* selObj+0x2c -> hovered entity id (-1 == hovering nothing) */
/* Selection +0x80 is an ID-list pointer, not inline IDs; native paste fills it as the old-to-new map. */
#define SEL_ID_ARRAY_PTR_OFF      0x80
#define PREFAB_MAX_ENTITIES       100000    /* stale-slot sanity guard on the staged entity count */

/* Native paste is queued as action 0x5C for a later engine frame, because calling the paste worker directly
 * bypasses dispatcher state. The action ID is written before arming, the engine resets it, and the idle
 * substate's paste-available bit at +0x41 also gates dispatch. */
#define MODE_IDLE_SUBSTATE_OFF    0x1B0      /* mode+0x1B0 -> the idle sub-state object (active when +0x1ac==1) */
#define SUBSTATE_FLAGS1_OFF       0x41       /* substate+0x41 -> capability byte; bit 0x40 = paste available */
#define SUBSTATE_PASTE_AVAIL_BIT  0x40
/* A dirty capability cache consumes the idle tick before action dispatch, so paste injection sets only the paste bit. */
#define SUBSTATE_FLAGS2_OFF       0x42
#define SUBSTATE_RECOMPUTE_BIT    0x01
#define MODE_ACTION_ARM_OFF       0x420      /* mode+0x420 -> descriptor arming word (-1 == empty) */
#define MODE_ACTION_ID_OFF        0x424      /* mode+0x424 -> the queued action id the dispatcher reads */
#define EDITOR_ACTION_PASTE       0x5C       /* the abstract action id the paste branch matches on */
#define MODE_ACTION_ARMED         0          /* any value != -1 arms it; 0 is the menu's own first slot */

/* Prefab construction needs at least 0x590 bytes (0x2000 reserved). Populate takes (prefab, editor, writable
 * status) and requires a usable selection; the constructed scratch is destroyed on every exit. */
#define PREFAB_CTOR_RVA        SH_RVA(0x11AC8D0u, 0x11AB9E0u)   /* build RVAs behind the signature-first prefab helpers */
#define PREFAB_POPULATE_RVA    SH_RVA(0x11ADB30u, 0x11ACD30u)
#define PREFAB_DTOR_RVA        SH_RVA(0x117DC40u, 0x117CCC0u)
#define PREFAB_TEMP_SIZE       0x2000      /* Headroom above the constructor/populate write range. */
#define ENT_DESHARE_RVA        SH_RVA(0x118C2C0u, 0x118B420u)   /* Optional copy-on-write helper (ae_deshare_slot). */

/* Scratch objects must fit engine constructor and parser writes. */
#define LEXER_SIZE             0xC0         /* the constructor initializes 0xB8 bytes */
#define LEXER_IDSTR0_OFF       0x30         /* idLexer embedded idStr #1 (ctor FUN_1419fd040 @ self+0x30) */
#define LEXER_IDSTR1_OFF       0x88         /* idLexer embedded idStr #2 (ctor FUN_1419fd040 @ self+0x88) */
#define PARSE_NODE_SIZE        0x28         /* parse-node alloc (object 0x18; frame slot spacing 0x28) */
#define TEMP_DEF_SIZE          0x1B0        /* the constructor writes through +0x1AE */
#define IDSTR_SIZE             0x30         /* sizeof(idStr) -- the SSO size */
#define IDSTR_LEN_OFF          0x8          /* idStr: int len */
#define IDSTR_DATA_OFF         0x10         /* always a pointer: the inline buffer at +0x1C or heap storage */
#define IDSTR_FLAGS_OFF        0x18         /* capacity mask 0x3FFFFFFF; bit 31 dynamic, bit 30 heap-owned */
#define IDSTR_SSO_OFF          0x1c         /* inline SSO buffer; data == self+0x1C means self-owned */
#define TDEF_INHERIT_OFF       0x58         /* normalized inherit string pointer */
#define TDEF_CLASS_OFF         0x60         /* normalized class string pointer */
#define TDEF_SOURCE_OFF        0x140        /* temp-def normalized decl-source idStr data-ptr (tmp+0x140) */
#define VSLOT_REFLECT_ACCESSOR 0x80         /* declMgr vtable +0x80 -> reflection mgr */
#define SER_TREE_KIND          7            /* the out parse-tree is built with parse-node kind 7 */
#define SER_TAG_KIND           7            /* the {tag} arg5 node is also kind 7 */

#define CLONE_BSS_CMD          SH_APPLY_DRAIN_COMMAND

/* Engine call signatures. */
typedef void  (*entity_clone_fn)(void *cloneBase, void *tmpDef, int one);
typedef void  (*entity_def_ctor_fn)(void *self);
typedef void  (*entity_def_dtor_fn)(void *self);
typedef char  (*struct_serialize_fn)(void *reflect, const char *typeName, void *srcObj,
                                     void *outTree, void *arg5, void *flags);
typedef char  (*struct_deser_fn)(void *reflect, const char *typeName, void *dstObj,
                                 void *parseNode, void *arg5, void *flags);
typedef void  (*tree_render_fn)(void *outTree, void *outIdStr);
typedef char  (*lexer_fn)(void *lexer, void *srcIdStr, void *parseNode, int one);
typedef void  (*lexctx_ctor_fn)(void *lexer);
typedef void  (*parse_node_ctor_fn)(void *node, int kind);
typedef void  (*parse_node_dtor_fn)(void *node);
typedef void *(*idstr_ctor_fn)(void *self, const char *cstr);
typedef void  (*idstr_dtor_fn)(void *self);
typedef void  (*idstr_assign_fn)(void *dstField, const char *cstr);
typedef void  (*idstr_cstr_assign_fn)(void *idStr, const char *cstr);
typedef void  (*decl_src_rebuild_fn)(void *defsub, const char *srcText, int rebuild);
typedef void *(*ent_deshare_fn)(void *slot);
typedef void  (*buffer_cmd_fn)(void *cmdSys, const char *text);
typedef void  (*add_command_fn)(void *cmdSys, const char *name, void *cb, void *p3,
                                const char *help, unsigned int flags);
typedef void  (*prefab_ctor_fn)(void *self);
typedef char  (*prefab_populate_fn)(void *self, void *editor, int *outStatus);
typedef void  (*prefab_dtor_fn)(void *self);
typedef void  (*refresh_entity_fn)(void *se, void *optional_map);
typedef void  (*ae_entity_bounds_fn)(void *se, void *tree);

/* Resolved engine state. */
static const uint8_t      *g_doom_base   = NULL;
static const uint8_t      *g_editor      = NULL;
static void *g_editor_map_to_json;
static void               *g_cmdsys      = NULL;
static entity_clone_fn     g_entity_clone = NULL;
static entity_def_ctor_fn  g_def_ctor    = NULL;
static entity_def_dtor_fn  g_def_dtor    = NULL;
static struct_serialize_fn g_ser         = NULL;
static struct_deser_fn     g_deser       = NULL;
static tree_render_fn      g_render       = NULL;
static lexer_fn            g_lexer       = NULL;
static lexctx_ctor_fn      g_lex_ctor    = NULL;
static parse_node_ctor_fn  g_node_ctor   = NULL;
static parse_node_dtor_fn  g_node_dtor   = NULL;
static idstr_ctor_fn       g_idstr_ctor  = NULL;
static idstr_dtor_fn       g_idstr_dtor  = NULL;
static idstr_assign_fn     g_idstr_assign= NULL;
static idstr_cstr_assign_fn g_idstr_cstr_assign = NULL;
static decl_src_rebuild_fn g_decl_rebuild= NULL;
static ent_deshare_fn      g_deshare     = NULL;   /* optional COW helper; see ae_deshare_slot */
static buffer_cmd_fn       g_buffer_cmd  = NULL;
static add_command_fn      g_add_command = NULL;
static prefab_ctor_fn      g_prefab_ctor     = NULL;
static prefab_populate_fn  g_prefab_populate = NULL;
static prefab_dtor_fn      g_prefab_dtor     = NULL;
static refresh_entity_fn   g_refresh_entity_from_def = NULL;
static ae_entity_bounds_fn g_entity_bounds_tramp     = NULL;
static void * const       *g_render_model_mgr_slot   = NULL;
/* Load-state transitions drive the staged-prefab lifetime check. */
#define LOAD_STATE_RUNNING    3

/* An unresolved thread identity refuses engine edits and maintenance. */
static const uint8_t       *g_load_state_at = NULL;
static const uint8_t       *g_main_thread_at = NULL;
static volatile LONG        g_last_load_state = -1;
/* Staging ownership heuristic: our marker plus entity count. An equal-sized
 * native clipboard replacement cannot be distinguished by this check. */
static volatile LONG        g_we_staged      = 0;
static volatile LONG        g_we_staged_count = 0;
/* Load / Place's paste as the Prefabs tab sees it (sh_apply_engine_place_watch). The game thread writes each
 * decision's reason and result, then bumps the sequence; a queued paste is watched until EntityMode +0x1AC reads 4
 * (the grab; 1 idle, 2 selection) and then until it leaves 4. */
#define AE_MODE_STATE_OFF     0x1ac
#define AE_MODE_STATE_HELD    4
#define AE_PASTE_HOLD_WAIT_MS 3000ULL
static volatile LONG        g_place_seq;
static volatile LONG        g_place_decided;
static const char *volatile  g_place_reason = "";  /* one of the g_place_why phrases, or "" */
static const char          *g_place_why;          /* game thread: the staged-only cause */
static int                  g_paste_finishing;
static char *g_paste_notice;
static void *g_paste_cursor;
static int g_paste_count, g_paste_context;
static int ae_undo_mark(const uint8_t *ed, void **cursor, int *count);
static volatile LONG        g_paste_watch;        /* 0 none, 1 queued, 2 held */
static volatile ULONGLONG   g_paste_queued_at;
/* A Load/Place armed the native paste. When its boxes arrive and one carries the AI Navigation tick, the same update
 * the View menu asks for is requested once; a placement nobody drops expires instead of claiming a later arrival. */
#define NAV_PLACE_WINDOW_MS  120000ULL
static volatile LONG       g_nav_place_pending;
static volatile ULONGLONG  g_nav_place_tick;
/* The placement's update is owed until a read measures every box: a just-pasted box may not be measurable on the
 * tick it arrives, and its live fields do not change when the engine resolves its size. */
static int                 g_nav_place_owed;
static int                 g_nav_place_tries;
static volatile LONG       g_installed   = 0;
static volatile LONG       g_cmd_registered = 0;

/* One pending batch, protected while ownership moves to the main-thread drain. */
typedef struct apply_item_copy {
    int   kind;     /* 0 decl edit, 1 prefab stage, 2 stage and queue paste, 3 native target write. */
    int   id;
    char *text;     /* owned text copy */
} apply_item_copy;

static CRITICAL_SECTION  g_pending_lock;
static int               g_pending_lock_init = 0;
static apply_item_copy  *g_pending_items = NULL;
static int               g_pending_count = 0;
static char              g_pending_op[32] = {0};
static unsigned long long g_pending_serial;

/* One blocking cross-thread request. Deep copies outlive the waiter when a drain is already running. */
#define AE_SYNC_EMPTY       0   /* no request */
#define AE_SYNC_PUBLISHED   1   /* posted, not yet picked up by the drain */
#define AE_SYNC_RUNNING     2   /* the drain is executing it on the main thread */
#define AE_SYNC_DONE        3   /* finished; `applied` is valid until the waiter collects it */
#define AE_SYNC_ABANDONED   4   /* the waiter gave up mid-run; the drain resets to EMPTY when done */
typedef struct ae_sync_request {
    int              state;     /* AE_SYNC_* */
    apply_item_copy *items;     /* drain-owned once RUNNING */
    int              count;
    char             op[32];
    int              applied;
} ae_sync_request;
static ae_sync_request g_sync_req;              /* guarded by g_pending_lock */
static HANDLE          g_sync_ev = NULL;        /* manual-reset; created once at install */
/* First wait: the drain normally comes the next frame, so this expires only when the main thread is parked
 * (load screen, modal error) and the request is withdrawn un-run. Grace wait: a picked-up batch gets time to finish. */
#ifndef AE_MARSHAL_WAIT_MS
#define AE_MARSHAL_WAIT_MS   3000
#define AE_MARSHAL_GRACE_MS 10000
#endif
/* ae_marshal_publish_and_wait outcomes. */
#define AE_MARSHAL_UNAVAILABLE (-1)  /* Missing transport or busy slot: refuse execution. */
#define AE_MARSHAL_DONE          0   /* executed on the main thread; *out_applied is the real count */
#define AE_MARSHAL_NOT_RUN       1   /* never drained; withdrawn -- the batch DEFINITELY did not run */
#define AE_MARSHAL_LOST          2   /* picked up but no completion in time -- outcome unknown */

/* Guarded diagnostic scalar reads. */
static int ae_read_u8_safe(const void *src, unsigned *out)
{
    __try { *out = *(const unsigned char *)src; return 1; }
    __except (EXCEPTION_EXECUTE_HANDLER) { *out = 0; return 0; }
}

static int ae_read_u32_safe(const void *src, int *out)
{
    __try { *out = *(const int *)src; return 1; }
    __except (EXCEPTION_EXECUTE_HANDLER) { *out = 0; return 0; }
}

/* 1 main thread, 0 off-main, -1 unknown. Unknown identity does not marshal. */
static int ae_on_main_thread(void)
{
    uint32_t mt = 0;
    if (!g_main_thread_at) return -1;
    if (!sh_read_u32(g_main_thread_at, &mt)) return -1;
    if (mt == 0) return -1;
    return (mt == GetCurrentThreadId()) ? 1 : 0;
}

static sh_process_heap_api g_editor_heap;

/* One cross-thread call at a time, run after a native frame by sh_apply_prefab_poll_play. */
#define AE_MC_EMPTY    0
#define AE_MC_PUBLISHED 1
#define AE_MC_RUNNING  2
#define AE_MC_DONE     3
static SRWLOCK            g_mc_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE g_mc_cv   = CONDITION_VARIABLE_INIT;
static int                g_mc_state;          /* AE_MC_*, guarded by g_mc_lock */
static sh_main_call_fn    g_mc_fn;
static void              *g_mc_ctx;
static int                g_mc_result;

typedef struct ae_callback_fault {
    DWORD status;
    const void *instruction;
} ae_callback_fault;

static int ae_capture_callback_fault(EXCEPTION_POINTERS *exception, ae_callback_fault *fault)
{
    fault->status = exception->ExceptionRecord->ExceptionCode;
    fault->instruction = exception->ExceptionRecord->ExceptionAddress;
    return EXCEPTION_EXECUTE_HANDLER;
}

static void ae_callback_location(const void *address, wchar_t *path, char *out, size_t cap)
{
    char module[MAX_PATH];
    uintptr_t rva;
    if (path && shield_module_at(address, path, SH_WPATH_MAX, module, sizeof module, &rva))
        _snprintf_s(out, cap, _TRUNCATE, "%s+0x%zx", module, (size_t)rva);
    else
        _snprintf_s(out, cap, _TRUNCATE, "%p", address);
}

static void ae_log_callback_fault(sh_main_call_fn fn, const ae_callback_fault *fault)
{
    wchar_t *path = malloc(SH_WPATH_MAX * sizeof *path);
    char pc[MAX_PATH + 32], callback[MAX_PATH + 32], line[2 * MAX_PATH + 160];
    ae_callback_location(fault->instruction, path, pc, sizeof pc);
    ae_callback_location((const void *)fn, path, callback, sizeof callback);
    free(path);
    _snprintf_s(line, sizeof line, _TRUNCATE,
                "APPLY: main-thread callback fault status=0x%08lx instruction=%s callback=%s",
                fault->status, pc, callback);
    backend_log(line);
}

/* Process-heap scope matches the heap these calls used when they ran off-main. */
static int ae_main_call_invoke(sh_main_call_fn fn, void *ctx)
{
    int r = 0;
    ae_callback_fault fault = {0};
    sh_process_heap_scope heap;
    if (!sh_process_heap_enter(&g_editor_heap, &heap)) return 0;
    __try {
        __try { r = fn(ctx); }
        __except (ae_capture_callback_fault(GetExceptionInformation(), &fault)) {
            ae_log_callback_fault(fn, &fault);
        }
    } __finally {
        if (!sh_process_heap_leave(&heap)) {
            backend_log("APPLY: main-thread callback heap scope did not balance");
            r = 0;
        }
    }
    return r;
}

static void ae_main_call_poll(void)
{
    sh_main_call_fn fn;
    void *ctx;
    AcquireSRWLockExclusive(&g_mc_lock);
    if (g_mc_state != AE_MC_PUBLISHED) { ReleaseSRWLockExclusive(&g_mc_lock); return; }
    fn = g_mc_fn; ctx = g_mc_ctx;
    g_mc_state = AE_MC_RUNNING;
    ReleaseSRWLockExclusive(&g_mc_lock);

    int r = ae_main_call_invoke(fn, ctx);

    AcquireSRWLockExclusive(&g_mc_lock);
    g_mc_result = r;
    g_mc_state = AE_MC_DONE;
    ReleaseSRWLockExclusive(&g_mc_lock);
    WakeAllConditionVariable(&g_mc_cv);
}

/* A withdrawn call never runs. A started one borrows the caller's ctx, so the caller waits it out. */
static int slot_run_on_main(sh_iface *self, sh_main_call_fn fn, void *ctx, int timeout_ms, int *out_result)
{
    (void)self;
    if (out_result) *out_result = 0;
    if (!fn) return 0;
    int on_main = ae_on_main_thread();
    if (on_main == 1) {
        int r = ae_main_call_invoke(fn, ctx);
        if (out_result) *out_result = r;
        return 1;
    }
    if (on_main < 0) return 0;

    AcquireSRWLockExclusive(&g_mc_lock);
    if (g_mc_state != AE_MC_EMPTY) { ReleaseSRWLockExclusive(&g_mc_lock); return 0; }
    g_mc_fn = fn; g_mc_ctx = ctx; g_mc_result = 0;
    g_mc_state = AE_MC_PUBLISHED;
    ULONGLONG deadline = GetTickCount64() + (ULONGLONG)(timeout_ms > 0 ? timeout_ms : 0);
    for (;;) {
        ULONGLONG now = GetTickCount64();
        if (g_mc_state != AE_MC_PUBLISHED || now >= deadline) break;
        SleepConditionVariableSRW(&g_mc_cv, &g_mc_lock, (DWORD)(deadline - now), 0);
    }
    if (g_mc_state == AE_MC_PUBLISHED) {
        g_mc_state = AE_MC_EMPTY; g_mc_fn = NULL; g_mc_ctx = NULL;
        ReleaseSRWLockExclusive(&g_mc_lock);
        return 0;
    }
    while (g_mc_state == AE_MC_RUNNING)
        SleepConditionVariableSRW(&g_mc_cv, &g_mc_lock, INFINITE, 0);
    if (out_result) *out_result = g_mc_result;
    g_mc_state = AE_MC_EMPTY; g_mc_fn = NULL; g_mc_ctx = NULL;
    ReleaseSRWLockExclusive(&g_mc_lock);
    return 1;
}

void sh_apply_engine_get_run_on_main(sh_run_on_main_fn *run_on_main)
{
    if (run_on_main) *run_on_main = slot_run_on_main;
}

/* 1 for a valid process or persistent heap allocation, which survives map teardown; unknown headers and map-heap
 * allocations return 0. */
static int ae_block_survives_map(const void *p)
{
    if (!p) return 0;
    const unsigned char *b = (const unsigned char *)p;
    unsigned tag = 0, flags = 0, lo = 0, hi = 0; int cookie = 0; void *sizeRaw = NULL;
    if (!ae_read_u8_safe(b - 0x10, &tag) || !ae_read_u8_safe(b - 0x0f, &flags) ||
        !ae_read_u8_safe(b - 0x0e, &lo)  || !ae_read_u8_safe(b - 0x0d, &hi) ||
        !ae_read_u32_safe(b - 0x0c, &cookie) || !sh_read_ptr(b - 0x08, &sizeRaw))
        return 0;
    unsigned long long size = (unsigned long long)sizeRaw;
    unsigned long long x = size ^ (unsigned long long)(b - 0x10);
    unsigned expect = ((((unsigned)((lo | (hi << 8)) & 0xffff) << 8) | (tag & 0xff)) << 8) | (flags & 0xff);
    expect ^= (unsigned)(x >> 32) ^ (unsigned)x;
    if ((unsigned)cookie != expect) return 0;   /* not a live block -- do not trust it */
    if (flags & 3) return 0;                    /* not a heap block at all */
    if (flags & 4) return 0;                    /* MAP heap -> dies at map teardown */
    return 1;                                   /* persist (bit3) or process heap -> survives */
}

/* The heap class of an allocation, or a "?(...)" text when its header is unknown or invalid. */
static const char *ae_block_heap_name(const void *p)
{
    if (!p) return "?(null)";
    const unsigned char *b = (const unsigned char *)p;
    unsigned tag = 0, flags = 0, lo = 0, hi = 0; int cookie = 0; void *sizeRaw = NULL;
    if (!ae_read_u8_safe(b - 0x10, &tag) || !ae_read_u8_safe(b - 0x0f, &flags) ||
        !ae_read_u8_safe(b - 0x0e, &lo)  || !ae_read_u8_safe(b - 0x0d, &hi) ||
        !ae_read_u32_safe(b - 0x0c, &cookie) || !sh_read_ptr(b - 0x08, &sizeRaw))
        return "?(header unreadable)";
    unsigned long long size = (unsigned long long)sizeRaw;
    unsigned long long x = size ^ (unsigned long long)(b - 0x10);
    unsigned expect = ((((unsigned)((lo | (hi << 8)) & 0xffff) << 8) | (tag & 0xff)) << 8) | (flags & 0xff);
    expect ^= (unsigned)(x >> 32) ^ (unsigned)x;
    if ((unsigned)cookie != expect) return "?(not an allocator block start)";
    if (flags & 3) return "not-a-heap-block";
    if (flags & 4) return "MAP (dies at map teardown)";
    if (flags & 8) return "PERSIST (survives)";
    return "PROCESS (survives)";
}


const char *sh_apply_engine_block_heap_name(const void *p)
{
    return ae_block_heap_name(p);
}

static const uint8_t *ae_editor_session(void)
{
    if (!g_editor || sh_script_dev_locked()) return NULL;
    void *mapObj = NULL;
    if (!sh_read_ptr(g_editor + ED_MAP_OBJ_OFF, &mapObj) || mapObj == NULL) return NULL;
    return g_editor;
}


static int ae_entity_array(void **out_array, uint32_t *out_count)
{
    const uint8_t *ed = ae_editor_session();
    if (!ed) return 0;
    void *arrObj = NULL;
    if (!sh_read_ptr(ed + ED_MAP_OBJ_OFF, &arrObj) || arrObj == NULL) return 0;
    void    *array = NULL;
    uint32_t count = 0;
    if (!sh_read_ptr((const uint8_t *)arrObj + ARR_ENT_ARRAY_OFF, &array)) return 0;
    if (!sh_read_u32((const uint8_t *)arrObj + ARR_ENT_COUNT_OFF, &count)) return 0;
    if (array == NULL || count > ENT_COUNT_CAP) return 0;
    *out_array = array;
    *out_count = count;
    return 1;
}


static void *ae_entity_ptr(void *array, uint32_t count, int id)
{
    if (id < 0 || (uint32_t)id >= count) return NULL;
    void *e = NULL;
    if (!sh_read_ptr((const uint8_t *)array + (size_t)id * 8, &e)) return NULL;
    return e;
}



static void *ae_get_reflect(void)
{
    void *declmgr = sh_typeinfo_get_declmgr();
    if (!declmgr) return NULL;
    __try {
        const uint8_t *vtbl = *(const uint8_t * const *)declmgr;
        if (!vtbl) return NULL;
        typedef void *(*reflect_fn)(void *self);
        reflect_fn fn = *(reflect_fn const *)(vtbl + VSLOT_REFLECT_ACCESSOR);
        if (!fn) return NULL;
        return fn(declmgr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return NULL;
    }
}

/* idStr always stores a data pointer, including SSO. Copy at most cap - 1
 * bytes and return the copied length; invalid reads return zero. */
static int ae_read_idstr(const void *p, char *out, int cap)
{
    if (cap > 0) out[0] = '\0';
    if (!p || cap <= 1) return 0;
    int written = 0;
    __try {
        int len = *(const int *)((const uint8_t *)p + IDSTR_LEN_OFF);
        if (len <= 0) return 0;
        const char *base = *(const char * const *)((const uint8_t *)p + IDSTR_DATA_OFF);
        if (!base) return 0;
        int n = len < (cap - 1) ? len : (cap - 1);
        for (int i = 0; i < n; i++) out[i] = base[i];
        out[n] = '\0';
        written = n;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = '\0';
        written = 0;
    }
    return written;
}


/* An idStr's whole text as owned text (process heap, sh_iface_text_free); NULL
 * when it is empty or unreadable. Its length is the engine's own int. */
static char *ae_idstr_owned(const void *p)
{
    int len = 0;
    const char *base = NULL;
    char *out;
    if (!p) return NULL;
    __try {
        len = *(const int *)((const uint8_t *)p + IDSTR_LEN_OFF);
        base = *(const char * const *)((const uint8_t *)p + IDSTR_DATA_OFF);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return NULL; }
    if (len <= 0 || !base) return NULL;
    out = (char *)HeapAlloc(GetProcessHeap(), 0, (size_t)len + 1);
    if (!out) return NULL;
    __try { memcpy(out, base, (size_t)len); out[len] = '\0'; }
    __except (EXCEPTION_EXECUTE_HANDLER) { HeapFree(GetProcessHeap(), 0, out); return NULL; }
    return out;
}

static int ae_serialize_bound(void)
{
    return g_entity_clone && g_ser && g_render && g_def_ctor && g_def_dtor
        && g_node_ctor && g_node_dtor && g_idstr_ctor && g_idstr_dtor;
}
static int ae_deserialize_bound(void)
{
    return g_lexer && g_deser && g_idstr_ctor && g_lex_ctor && g_node_ctor && g_node_dtor;
}
static int ae_commit_bound(void)
{
    return g_def_ctor && g_def_dtor && g_decl_rebuild && g_idstr_assign;
}

/* Clones ent + 8, serializes its defsub and renders JSON: the whole text as owned text (sh_iface_text_free), or
 * NULL on failure. */
static char *ae_serialize_to_json(const char *typeName, void *cloneBase)
{
    if (!ae_serialize_bound() || !cloneBase) {
        return NULL;
    }

    void *reflect = ae_get_reflect();
    if (!reflect) {
        return NULL;
    }

    /* Clear scratch fields not initialized by the engine constructors. */
    uint8_t tmpDef[TEMP_DEF_SIZE];
    uint8_t node7[PARSE_NODE_SIZE];
    uint8_t outTree[PARSE_NODE_SIZE];
    uint8_t jsStr[IDSTR_SIZE];
    memset(tmpDef, 0, sizeof tmpDef);
    memset(node7, 0, sizeof node7);
    memset(outTree, 0, sizeof outTree);
    memset(jsStr, 0, sizeof jsStr);
    int def_ctored = 0, node7_ctored = 0, tree_ctored = 0, js_ctored = 0;
    char *written = NULL;

    __try {
        g_def_ctor(tmpDef);     def_ctored = 1;
        g_node_ctor(node7, SER_TAG_KIND);   node7_ctored = 1;
        g_node_ctor(outTree, SER_TREE_KIND); tree_ctored = 1;
        g_idstr_ctor(jsStr, "");            js_ctored = 1;


        g_entity_clone(cloneBase, tmpDef, 1);
        {
            void *defsub = NULL;
            int got = sh_read_ptr(tmpDef + 0x150, &defsub);
            (void)got;
        }

        /* Serialization tag header occupies 8 bytes; its parse node starts at +8. */
        uint8_t arg5[8 + PARSE_NODE_SIZE];
        memset(arg5, 0, sizeof arg5);
        *(uint16_t *)(arg5) = 1;
        arg5[2] = 1;
        arg5[3] = 0;
        memcpy(arg5 + 8, node7, PARSE_NODE_SIZE);


        char ok = g_ser(reflect, typeName, tmpDef, outTree, arg5, NULL);
        if (ok & 0xff) {
            g_render(outTree, jsStr);
            written = ae_idstr_owned(jsStr);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        sh_iface_text_free(written);
        written = NULL;
    }

    /* Destroy rendered string, output tree, tag node, then the temporary entity. */
    if (js_ctored)    { __try { g_idstr_dtor(jsStr); }   __except (EXCEPTION_EXECUTE_HANDLER) {} }
    if (tree_ctored)  { __try { g_node_dtor(outTree); }  __except (EXCEPTION_EXECUTE_HANDLER) {} }
    if (node7_ctored) { __try { g_node_dtor(node7); }    __except (EXCEPTION_EXECUTE_HANDLER) {} }
    if (def_ctored)   { __try { g_def_dtor(tmpDef); }    __except (EXCEPTION_EXECUTE_HANDLER) {} }
    return written;
}

/* Deserializes through a source idStr, lexer, input tree, and tag node. Lexer strings are released with their
 * idStr destructors, never raw Mem_Free, since the storage may be inline. */
static int ae_deserialize_to_obj(const char *text, void *dstObj, const char *typeName)
{
    if (!ae_deserialize_bound() || !text || !dstObj) {
        return 0;
    }
    void *reflect = ae_get_reflect();
    if (!reflect) {
        return 0;
    }

    uint8_t node7[PARSE_NODE_SIZE];
    uint8_t lexer[LEXER_SIZE];
    uint8_t parseNode[PARSE_NODE_SIZE];
    uint8_t srcStr[IDSTR_SIZE];
    memset(node7, 0, sizeof node7);
    memset(lexer, 0, sizeof lexer);
    memset(parseNode, 0, sizeof parseNode);
    memset(srcStr, 0, sizeof srcStr);
    int node7_ctored = 0, lex_ctored = 0, pn_ctored = 0, src_ctored = 0;
    int ok = 0;

    __try {
        g_node_ctor(node7, 7);          node7_ctored = 1;
        /* LexCtxCtor also constructs its two idStr members. */
        g_idstr_ctor(lexer + LEXER_IDSTR0_OFF, "");
        g_idstr_ctor(lexer + LEXER_IDSTR1_OFF, "");
        g_lex_ctor(lexer);              lex_ctored = 1;
        g_node_ctor(parseNode, 0);      pn_ctored = 1;
        g_idstr_ctor(srcStr, text);     src_ctored = 1;


        char lexed = g_lexer(lexer, srcStr, parseNode, 1);
        if (lexed & 0xff) {
            /* Deserialize uses the same 8-byte tag header and node-at-+8 layout as serialize. */
            uint8_t arg5[8 + PARSE_NODE_SIZE];
            memset(arg5, 0, sizeof arg5);
            *(uint16_t *)(arg5) = 1;
            memcpy(arg5 + 8, node7, PARSE_NODE_SIZE);

            g_deser(reflect, typeName, dstObj, parseNode, arg5, NULL);
            ok = 1;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = 0;
    }

    /* idStr destruction respects the heap-owned flag and leaves inline buffers alone. */
    if (src_ctored)   { __try { g_idstr_dtor(srcStr); }                 __except (EXCEPTION_EXECUTE_HANDLER) {} }
    if (pn_ctored)    { __try { g_node_dtor(parseNode); }               __except (EXCEPTION_EXECUTE_HANDLER) {} }
    if (lex_ctored) {
        __try { g_idstr_dtor(lexer + LEXER_IDSTR0_OFF); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        __try { g_idstr_dtor(lexer + LEXER_IDSTR1_OFF); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    if (node7_ctored) { __try { g_node_dtor(node7); }                   __except (EXCEPTION_EXECUTE_HANDLER) {} }
    return ok;
}

/* Undo snapshots share entity holders by the refcount at holder+0, so a write to a shared holder also rewrites
 * those snapshots. EntityDeshare replaces a shared holder in the array cell with a private copy and returns
 * holder+8. Returns 1 when the cell holds an unshared holder (or the helper is unbound), 0 on failure. */
static int ae_deshare_slot(void **cell)
{
    void *ent = NULL, *se = NULL;
    sh_process_heap_scope heap;
    int refs = 0;
    if (!cell || !sh_read_ptr(cell, &ent) || !ent) return 0;
    if (!g_deshare) return 1;
    if (!ae_read_u32_safe((const uint8_t *)ent, &refs)) return 0;
    if (refs == 1) return 1;
    /* The private copy (holder, record and text) must outlive the map: on the main thread the allocator otherwise
     * inherits map lifetime, the Play transition frees it, and the next Play build reads freed text. */
    if (!sh_process_heap_enter(&g_editor_heap, &heap)) return 0;
    __try { se = g_deshare(cell); } __except (EXCEPTION_EXECUTE_HANDLER) { se = NULL; }
    if (!sh_process_heap_leave(&heap)) return 0;
    if (!se || !sh_read_ptr(cell, &ent) || !ent || se != (void *)((uint8_t *)ent + 8)) return 0;
    return 1;
}

int sh_apply_engine_deshare(void **cell)
{
    return ae_deshare_slot(cell);
}

int sh_apply_engine_deshare_bound(void)
{
    return g_deshare != NULL;
}

static volatile LONG g_edit_revision;

void sh_apply_engine_note_edit(void)
{
    InterlockedIncrement(&g_edit_revision);
}

/* Deserializes text into a temporary entity, then commits source, class and inherit to the live defsub. */
static int ae_commit_entity_text(int id, void *defsub, const char *text)
{
    uint8_t tmpDef[TEMP_DEF_SIZE];
    memset(tmpDef, 0, sizeof tmpDef);   /* Clear scratch before construction so untouched fields are deterministic. */
    int def_ctored = 0, applied = 0;
    (void)id;
    sh_process_heap_scope heap;
    if (!sh_process_heap_enter(&g_editor_heap, &heap)) return 0;
    __try {
        g_def_ctor(tmpDef); def_ctored = 1;

        if (ae_deserialize_to_obj(text, tmpDef, "idSnapEntity")) {

            void *srcPtr = *(void * const *)(tmpDef + TDEF_SOURCE_OFF);
            void *clsPtr = *(void * const *)(tmpDef + TDEF_CLASS_OFF);
            void *inhPtr = *(void * const *)(tmpDef + TDEF_INHERIT_OFF);
            /* Source rebuild and string assignments run in process-heap scope, since the main-thread allocator
             * otherwise inherits map lifetime; the push is balanced in __finally.
             * Assign non-empty class/inherit onto defsub first, then strip unmodified inherited leaves
             * before DeclSourceRebuild so wire-target and entity_edit never freeze inherited defaults. */
            char *own_copy = NULL;
            __try {
                sh_apply_engine_note_edit();
                if (clsPtr && *(const char *)clsPtr)
                    g_idstr_assign((uint8_t *)defsub + DEFSUB_CLASS_OFF, (const char *)clsPtr);
                if (inhPtr && *(const char *)inhPtr)
                    g_idstr_assign((uint8_t *)defsub + DEFSUB_INHERIT_OFF, (const char *)inhPtr);
#ifndef SH_APPLY_ENGINE_TESTING
                if (srcPtr) {
                    size_t src_len = strlen((const char *)srcPtr);
                    size_t copy_cap = src_len * 2u + 64u;
                    own_copy = (char *)malloc(copy_cap);
                    if (own_copy) {
                        memcpy(own_copy, srcPtr, src_len + 1u);
                        if (copy_cap - 1u <= (size_t)INT_MAX)
                            sh_iface_declsource_own_state(defsub, own_copy, (int)(copy_cap - 1u));
                        else
                            sh_iface_declsource_own_state(defsub, own_copy, (int)strlen(own_copy));
                    }
                }
#endif
                g_decl_rebuild(defsub, own_copy ? own_copy : (const char *)srcPtr, 1);
                /* Empty class/inherit strings from deserialization never blank the live ones. */
                if (clsPtr && *(const char *)clsPtr)
                    g_idstr_assign((uint8_t *)defsub + DEFSUB_CLASS_OFF, (const char *)clsPtr);
                if (inhPtr && *(const char *)inhPtr)
                    g_idstr_assign((uint8_t *)defsub + DEFSUB_INHERIT_OFF, (const char *)inhPtr);
            } __finally {
                free(own_copy);
            }


            applied = 1;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        applied = 0;
    }
    if (def_ctored) { __try { g_def_dtor(tmpDef); } __except (EXCEPTION_EXECUTE_HANDLER) {} }
    if (!sh_process_heap_leave(&heap)) applied = 0;
    return applied;
}

/* The network-static property. The budget sum (VK 0x141201dc0, GL 0x141201190) subtracts an entity's sedef
 * limits.network when holder byte +0x320 (entry +0x318) is set; the engine fills it only when it reads the entry
 * from its definition tree (VK 0x1411a3750; sedef networkStaticPath +0x108, count +0x110). Replacing the text in
 * place does not reread the entry, so the apply writes the byte itself, as the native Static toggle (VK 0x1412328b0)
 * does, restoring it with the limits toast when turning Static off leaves the limits reached. */
#define ENT_NET_STATIC_OFF        0x320   /* holder +0x320 = entry +0x318 */
#define ENTRY_SEDEF_OFF           0x0     /* entry +0 -> idDeclSnapEditorEntity */
#define SEDEF_NET_STATIC_PATH_NUM 0x110   /* sedef networkStaticPath (+0x108) path count */
#define ED_LIMITS_REACHED_OFF     0x236d0 /* byte: a budget is at or over its limit */

enum { AE_STATIC_UNCHANGED = 0, AE_STATIC_WRITTEN = 1, AE_STATIC_REFUSED = 2 };

typedef void (*budget_update_fn)(void *editor);
static budget_update_fn g_budget_update = NULL;   /* EditorBudgetUpdate; optional guard */

static int ae_is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

/* The isNetworkStatic value the text sets: 1, 0, or -1 when the key is absent,
 * its value is not a boolean, or two occurrences disagree. Accepts JSON
 * ("isNetworkStatic": true) and decl (isNetworkStatic = 1;) spellings. */
static int ae_text_network_static(const char *text)
{
    static const char key[] = "isNetworkStatic";
    const size_t klen = sizeof key - 1;
    int found = -1;
    const char *p = text;
    if (!text) return -1;
    while ((p = strstr(p, key)) != NULL) {
        char before = (p == text) ? ' ' : p[-1];
        const char *q = p + klen;
        int value;
        p = q;
        if (!(before == '"' || before == '{' || before == ',' || before == ';' || ae_is_space(before))) continue;
        if (*q == '"') q++;
        while (ae_is_space(*q)) q++;
        if (*q != ':' && *q != '=') continue;
        q++;
        while (ae_is_space(*q)) q++;
        if (!strncmp(q, "true", 4))       { value = 1; q += 4; }
        else if (!strncmp(q, "false", 5)) { value = 0; q += 5; }
        else if (*q == '1' || *q == '0')  { value = *q - '0'; q += 1; }
        else return -1;
        if ((*q >= '0' && *q <= '9') || (*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') ||
            *q == '_' || *q == '.') return -1;
        if (found >= 0 && found != value) return -1;
        found = value;
    }
    return found;
}

/* 1 when the entity's sedef names a networkStaticPath, so the engine itself
 * reads the property into the byte; 0 when it does not or cannot be read. */
static int ae_entity_static_supported(const uint8_t *ent)
{
    void *sedef = NULL;
    int num = 0;
    if (!ent || !sh_read_ptr(ent + ENT_VALID_OFF + ENTRY_SEDEF_OFF, &sedef) || !sedef) return 0;
    if (!ae_read_u32_safe((const uint8_t *)sedef + SEDEF_NET_STATIC_PATH_NUM, &num)) return 0;
    return num > 0;
}

static int ae_write_u8(uint8_t *at, unsigned value)
{
    __try { *at = (uint8_t)value; return 1; } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

/* Recomputes the editor budget and reports the limits-reached byte. The byte is cleared first: with
 * snapEdit_skipLimits the recompute writes nothing and the engine's reader reports 0. */
static int ae_budget_reached(const uint8_t *ed)
{
    unsigned reached = 0;
    if (!ed || !g_budget_update) return 0;
    __try {
        *(volatile uint8_t *)(ed + ED_LIMITS_REACHED_OFF) = 0;
        g_budget_update((void *)ed);
        reached = *(volatile const uint8_t *)(ed + ED_LIMITS_REACHED_OFF);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    return reached != 0;
}

/* Brings the byte in line with committed text that sets the property to `want`; `before` is the byte read ahead
 * of the commit. With `guard`, turning Static off recomputes the budget and, over a limit, restores `before` and
 * returns AE_STATIC_REFUSED. */
static int ae_static_after_commit(uint8_t *ent, const uint8_t *ed, int want, unsigned before, int guard)
{
    if (!ent || want < 0) return AE_STATIC_UNCHANGED;
    if ((before != 0) == (want != 0)) return AE_STATIC_UNCHANGED;
    if (!ae_write_u8(ent + ENT_NET_STATIC_OFF, (unsigned)want)) return AE_STATIC_UNCHANGED;
    if (want == 0 && guard && ae_budget_reached(ed)) {
        (void)ae_write_u8(ent + ENT_NET_STATIC_OFF, before);
        return AE_STATIC_REFUSED;
    }
    return AE_STATIC_WRITTEN;
}

static void ae_static_refusal_toast(void)
{
    sh_iface *iface = sh_ui_get_iface();
    if (iface && iface->vtbl && iface->vtbl->toast)
        iface->vtbl->toast(iface, "Entity edit",
                           "Turning Static off would put the map over the editor's limits, so the edit was not applied.");
}

#ifndef SH_APPLY_ENGINE_TESTING
static int g_batch_entity_edited;

static void ae_commit_batch_entity_edits(void)
{
    if (!g_batch_entity_edited) return;
    g_batch_entity_edited = 0;
    (void)sh_editor_commit_entity_edit("Entity edit");
}
#endif

/* Deserialize patched text into a temporary entity, commit it to the live
 * defsub, then mirror its isNetworkStatic into the counted byte. */
static int ae_apply_one(int id, const char *patched_text)
{
    if (!ae_deserialize_bound() || !ae_commit_bound() || !patched_text) return 0;
    void *array = NULL; uint32_t count = 0;
    if (!ae_entity_array(&array, &count)) return 0;
    if (id < 0 || (uint32_t)id >= count) return 0;
    if (!ae_deshare_slot((void **)array + id)) return 0;
    void *ent = ae_entity_ptr(array, count, id);
    if (!ent) return 0;
    void *defsub = NULL;
    if (!sh_read_ptr((const uint8_t *)ent + ENT_DEFSUB_OFF, &defsub) || defsub == NULL) return 0;

    /* Omitted class/inherit keep the live values: empty replacements can raise fatal engine declaration errors.
     * A pair the text changes goes through the Entity State edit's own first half (entity_state.h), so the new
     * inherit's content is active and its editor row found before the commit below rebuilds the body under it. */
    sh_entity_state_tx pair;
    int pair_begun = 0;
    memset(&pair, 0, sizeof pair);
    {
        char newcls[256], newinh[256];
        int named = sh_entity_json_pair(patched_text, strlen(patched_text), newcls, sizeof newcls,
                                        newinh, sizeof newinh);
        int hc = (named & SH_ENTITY_JSON_CLASS) != 0, hi = (named & SH_ENTITY_JSON_INHERIT) != 0;
        if ((hc || hi) &&
            sh_iface_entity_pair_begin(id, hc ? newcls : NULL, hi ? newinh : NULL, &pair) != SH_EDIT_PAIR_APPLIED)
            return 0;
        pair_begun = hc || hi;
    }

    /* Text that omits the property leaves the byte alone. Turning Static off
     * is guarded like the native toggle, which needs the text to put back. */
    int want_static = ae_text_network_static(patched_text);
    unsigned static_before = 0;
    char *original = NULL;
    if (want_static >= 0 && ae_entity_static_supported((const uint8_t *)ent) &&
        ae_read_u8_safe((const uint8_t *)ent + ENT_NET_STATIC_OFF, &static_before)) {
        if (want_static == 0 && static_before != 0 && g_budget_update) {
            original = ae_serialize_to_json("idSnapEntity", (uint8_t *)ent + ENT_VALID_OFF);
            if (!original) backend_log("APPLY apply: Static off applied without the limits guard (entity text unreadable)");
        }
    } else {
        want_static = -1;
    }

    int applied = ae_commit_entity_text(id, defsub, patched_text);
    if (applied) {
        int st = ae_static_after_commit((uint8_t *)ent, ae_editor_session(), want_static,
                                        static_before, original != NULL);
        if (st == AE_STATIC_REFUSED) {
            int back = ae_commit_entity_text(id, defsub, original);
            (void)ae_budget_reached(ae_editor_session());
            char l[160];
            _snprintf_s(l, sizeof l, _TRUNCATE,
                        "APPLY apply: id=%d Static off refused over the editor limits; text %s", id,
                        back ? "restored" : "could not be restored");
            backend_log(l);
            ae_static_refusal_toast();
            applied = 0;
        }
    }
    sh_iface_text_free(original);
    if (pair_begun && applied) (void)sh_iface_entity_pair_settle(id, &pair);
    else if (pair_begun) sh_iface_entity_pair_abort(id, &pair);

    /* Logs once the thread and heap class of the rebuilt source; off-main or unknown identity means a caller
     * bypassed the main-thread dispatch. */
    if (applied) {
#ifndef SH_APPLY_ENGINE_TESTING
        /* Activate any Campaign stock or mod unit newly referenced by the committed decl before
         * GridRefreshEntityFromDef resolves DeclFind / FindModel on the live entity. */
        (void)sh_modscope_refresh("entity edit");
        /* Rebuild live editor visuals (render model, material/VT, light, FX, bounds)
         * immediately from the updated defsub so Apply to selection does not need a map reload. */
        sh_apply_engine_refresh_entity(id);
        /* Defer undo snapshot commit to the end of the batch so multi-entity applies push one step. */
        g_batch_entity_edited = 1;
#endif
        static volatile LONG s_commit_probe_done = 0;
        if (InterlockedExchange(&s_commit_probe_done, 1) == 0) {
            void *blob = NULL;
            int   onmain = ae_on_main_thread();
            (void)sh_read_ptr((const uint8_t *)defsub + DECL_BLOB_OFF, &blob);
            char l[220];
            _snprintf_s(l, sizeof l, _TRUNCATE,
                        "APPLY commit: thread=%s (tid=%lu) decl-source blob=%p heap=%s",
                        onmain == 1 ? "DOOM-main" : onmain == 0 ? "UI(off-main)" : "UNKNOWN",
                        GetCurrentThreadId(), blob, ae_block_heap_name(blob));
            backend_log(l);
        }
    }

    /* Registration teardown is left to the entity owner: removing an unregistered per-entity decl through
     * Remove_Locked can raise a fatal engine error. */
    return applied;
}

/* Rebuilds a definition record no entity owns (a palette prototype) from idSnapEntity JSON, on the main thread.
 * The class is assigned before and after DeclSourceRebuild, which writes a class line only when it differs from
 * the inherited one, and copies of the record reparse that text. */
int sh_apply_engine_commit_record(void *record, const char *json)
{
    if (!ae_deserialize_bound() || !ae_commit_bound() || !record || !json) return 0;
    if (ae_on_main_thread() != 1) return 0;
    uint8_t tmpDef[TEMP_DEF_SIZE];
    memset(tmpDef, 0, sizeof tmpDef);
    int def_ctored = 0, applied = 0;
    sh_process_heap_scope heap;
    if (!sh_process_heap_enter(&g_editor_heap, &heap)) return 0;
    __try {
        g_def_ctor(tmpDef); def_ctored = 1;
        if (ae_deserialize_to_obj(json, tmpDef, "idSnapEntity")) {
            const char *src = *(const char * const *)(tmpDef + TDEF_SOURCE_OFF);
            const char *cls = *(const char * const *)(tmpDef + TDEF_CLASS_OFF);
            const char *inh = *(const char * const *)(tmpDef + TDEF_INHERIT_OFF);
            if (src && cls && *cls && inh && *inh) {
                g_idstr_assign((uint8_t *)record + DEFSUB_CLASS_OFF, cls);
                g_decl_rebuild(record, src, 1);
                g_idstr_assign((uint8_t *)record + DEFSUB_CLASS_OFF, cls);
                g_idstr_assign((uint8_t *)record + DEFSUB_INHERIT_OFF, inh);
                applied = 1;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        applied = 0;
    }
    if (def_ctored) { __try { g_def_dtor(tmpDef); } __except (EXCEPTION_EXECUTE_HANDLER) {} }
    if (!sh_process_heap_leave(&heap)) applied = 0;
    return applied;
}

/* Splices a target into serialized edit state without changing numeric formatting; bare timeline wiring uses
 * state.edit.targets, not a CSR connection edge. */
static int ae_splice_targets(const char *src, const char *ref, char *out, int cap)
{
    if (!src || !ref || !out || cap <= 0) return 0;
    const char *edit = strstr(src, "\"edit\"");
    if (!edit) return 0;
    const char *brace = strchr(edit, '{');
    if (!brace) return 0;
    const char *targets = strstr(brace, "\"targets\"");   /* expects the serialized entity shape, one targets array */
    if (targets) {

        const char *tbrace = strchr(targets, '{');
        if (!tbrace) return 0;
        const char *num = strstr(tbrace, "\"num\"");
        if (!num) return 0;
        const char *colon = strchr(num, ':');
        if (!colon) return 0;
        const char *p = colon + 1; while (*p == ' ' || *p == '\t') p++;
        int N = atoi(p);
        while (*p >= '0' && *p <= '9') p++;
        size_t pre = (size_t)(num - src);
        return (_snprintf_s(out, (size_t)cap, _TRUNCATE, "%.*s\"item[%d]\":\"%s\",\"num\":%d%s",
                            (int)pre, src, N, ref, N + 1, p) > 0) ? 1 : 0;
    }

    {
        size_t pre = (size_t)(brace - src) + 1;
        return (_snprintf_s(out, (size_t)cap, _TRUNCATE, "%.*s\"targets\":{\"item[0]\":\"%s\",\"num\":1},%s",
                            (int)pre, src, ref, brace + 1) > 0) ? 1 : 0;
    }
}

/* Serialize the source, append a module-qualified target ID, and commit. */
static int ae_apply_target_write(int source_id, int target_id)
{
    char *ref = ie_resolve_id_string(target_id), *srcjson = NULL, *patched = NULL, *quoted = NULL;
    size_t cap;
    int ok = 0;
    if (!ref || !ref[0]) { sh_iface_text_free(ref); return 0; }
    if (strstr(ref, "(no module)")) {
        sh_iface *iface = sh_ui_get_iface();
        backend_log("wire-target: target is outside every module (skipped)");
        if (iface && iface->vtbl && iface->vtbl->toast)
            iface->vtbl->toast(iface, "Entity edit",
                               "That target is outside every module; move it into a room, then wire it again.");
        sh_iface_text_free(ref);
        return 0;
    }
    void *array = NULL; uint32_t count = 0;
    void *ent = ae_entity_array(&array, &count) ? ae_entity_ptr(array, count, source_id) : NULL;
    if (!ent) goto done;
    srcjson = ae_serialize_to_json("idSnapEntity", (uint8_t *)ent + ENT_VALID_OFF);
    if (!srcjson) goto done;
    quoted = sh_textf("\"%s\"", ref);
    if (!quoted) goto done;
    if (strstr(srcjson, quoted)) { backend_log("wire-target: target already in source.targets -- skipped (idempotent)"); ok = 1; goto done; }
    /* The source, the reference and the few members the splice adds. */
    cap = strlen(srcjson) + strlen(ref) + 64;
    if (cap > INT_MAX || (patched = (char *)malloc(cap)) == NULL) goto done;
    if (!ae_splice_targets(srcjson, ref, patched, (int)cap)) goto done;
    ok = ae_apply_one(source_id, patched);
    if (ok) {
        char *m = sh_textf("wire-target: source %d -> state.edit.targets += \"%s\" (applied)", source_id, ref);
        backend_log(m ? m : "wire-target: applied");
        free(m);
    }
done:
    sh_iface_text_free(srcjson);
    sh_iface_text_free(ref);
    free(quoted);
    free(patched);
    return ok;
}

/* Deserialize idSnapEntityPrefab into the pending editor slot. Return success. */
#ifndef SH_APPLY_ENGINE_TESTING
static int ae_prefab_pair_ok(void *ctx, const char *cls, const char *inherit)
{
    return sh_iface_pair_derives(cls, inherit, (char *)ctx, 256);
}

/* Names the first entity of a prefab whose class cannot stand on its inherit, or returns NULL. The engine
 * builds each staged entity's definition from that pair and throws on a class that does not derive. */
static const char *ae_prefab_pair_refusal(const char *prefab_text)
{
    static char why[720];   /* game thread; read by the place watch after this item */
    char cls[256], inh[256], base[256];
    int bad = sh_prefab_first_bad_pair(prefab_text, strlen(prefab_text), ae_prefab_pair_ok, base,
                                       cls, sizeof cls, inh, sizeof inh);
    if (bad < 0) return NULL;
    _snprintf_s(why, sizeof why, _TRUNCATE,
                "entity %d of the prefab uses class %s with inherit %s, which needs a class that derives from %s",
                bad + 1, cls, inh, base);
    return why;
}
#endif

static int ae_mkcmd_one(const char *prefab_text)
{
    const uint8_t *ed = ae_editor_session();
    if (!ed || !prefab_text) return 0;
#ifndef SH_APPLY_ENGINE_TESTING
    {
        const char *refusal = ae_prefab_pair_refusal(prefab_text);
        if (refusal) {
            char line[800];
            _snprintf_s(line, sizeof line, _TRUNCATE, "APPLY stage: REFUSED -- %s; nothing was staged.", refusal);
            backend_log(line);
            g_place_why = refusal;
            return 0;
        }
    }
#endif
    void *staging = (void *)(ed + PASTE_STAGING_OFF);
    /* Reused staging is reconstructed before deserializing, since stale nested strings can fault. The constructor
     * does not free fields, so contents in a live process or persistent allocation (a previous Load / Place's) are
     * destroyed first; anything else is map-heap storage the next teardown releases. */
    {
        void *blobs = NULL;
        if (g_prefab_ctor && g_prefab_dtor && sh_read_ptr(ed + PASTE_PREFAB_ENTPTR_OFF, &blobs) && blobs &&
            ae_block_survives_map(blobs)) {
            __try { g_prefab_dtor(staging); } __except (EXCEPTION_EXECUTE_HANDLER) {
                backend_log("APPLY stage: releasing the previous staged prefab faulted; it is left allocated");
            }
        }
    }
    /* Staged contents are allocated under process-heap scope so they survive Play; a successful push is always popped. */
    sh_process_heap_scope heap;
    if (!sh_process_heap_enter(&g_editor_heap, &heap)) return 0;
    int ok = 0;
    __try {
        if (g_prefab_ctor) { __try { g_prefab_ctor(staging); } __except (EXCEPTION_EXECUTE_HANDLER) {} }
        ok = ae_deserialize_to_obj(prefab_text, staging, "idSnapEntityPrefab");
    } __finally {
        if (!sh_process_heap_leave(&heap)) ok = 0;
    }

    /* Track our staged count for the allocation-lifetime watchdog. */
    if (ok) {
        int n = 0;
        const uint8_t *ed2 = ae_editor_session();
        if (ed2 && ae_read_u32_safe(ed2 + PASTE_PREFAB_ENTCOUNT_OFF, &n)) {
            InterlockedExchange(&g_we_staged_count, n);
            InterlockedExchange(&g_we_staged, 1);
        }
    }
    return ok;
}

/* Stages a prefab, then requests native paste on a later engine frame. It needs idle or selected EntityMode, a
 * selection that clears (for ID remapping) and no hovered entity. Returns 0 on stage failure, 1 for stage-only,
 * or 2 when the action was armed; 2 does not confirm the engine consumed it. */
#define AE_PASTE_FAILED  0
#define AE_PASTE_STAGED  1
#define AE_PASTE_ARMED   2

#ifndef SH_APPLY_ENGINE_TESTING
/* Compose, scope, and activate any Campaign stock unit (zzstock0) or installed mod unit
 * referenced by prefab_text BEFORE DOOM deserializes and instantiates the entity, so
 * _world.bmodel and Campaign materials never cache a defaulted magenta idMaterial on
 * initial Place in map. Armed via sh_modserve_prefab_files so sh_modscope_prefab_finished
 * cleanly reconciles map scope on placement or Esc cancel. */
typedef struct ae_asset_input {
    int context;
    char **names;
    size_t count;
    volatile LONG *cancel;
    sh_modserve_prepared *index;
} ae_asset_input;

static int ae_asset_cancelled(const ae_asset_input *in)
{
    return in->cancel && InterlockedCompareExchange(in->cancel, 0, 0);
}

#define AE_ASSET_RETRY (-3)

/* An asynchronous placement must never evict a selection, staged prefab
 * or held object acquired while it was being prepared. Main thread only. */
static int ae_asset_idle(void)
{
    const uint8_t *ed = ae_editor_session();
    void *sel = NULL;
    int state, mode, count, hover;
    return ed && !g_paste_finishing && !InterlockedCompareExchange(&g_paste_watch, 0, 0) &&
           !sh_modscope_game_busy() &&
           ae_read_u32_safe(ed + ED_ENTITY_MODE_OFF, &state) && state == 2 &&
           ae_read_u32_safe(ed + ED_MODE_OBJ_OFF + AE_MODE_STATE_OFF, &mode) && mode == 1 &&
           sh_read_ptr(ed + ED_SEL_OBJ_OFF, &sel) && sel &&
           ae_read_u32_safe((const uint8_t *)sel + SEL_COUNT_OFF, &count) && !count &&
           ae_read_u32_safe((const uint8_t *)sel + SEL_HOVERED_OFF, &hover) && hover == -1;
}

/* Reading live map names or committing a prepared serving index never mutates
 * editor selection or cursor hover; native paste checks those right before
 * instantiating and falls back to clipboard staging when hovered. Retry while
 * a transient paste drain or game-busy gate is in flight. Main thread only. */
static int ae_asset_ready(void)
{
    const uint8_t *ed = ae_editor_session();
    int state = 0;
    if (!ed || !ae_read_u32_safe(ed + ED_ENTITY_MODE_OFF, &state) || (state != 1 && state != 2)) return 0;
    if (g_paste_finishing || InterlockedCompareExchange(&g_paste_watch, 0, 0) || sh_modscope_game_busy())
        return AE_ASSET_RETRY;
    return 1;
}

static int ae_capture_asset_names(void *ctx)
{
    ae_asset_input *in = ctx;
    if (ae_asset_cancelled(in) || !in->context || in->context != sh_editor_frame_map_context()) return 0;
    int ready = ae_asset_ready();
    if (ready != 1) return ready;
    return sh_modscope_live_names(&in->names, &in->count) >= 0 ? 1 : 0;
}

static int ae_commit_asset(void *ctx)
{
    ae_asset_input *in = ctx;
    if (ae_asset_cancelled(in) || in->context != sh_editor_frame_map_context()) return 0;
    int ready = ae_asset_ready();
    if (ready != 1) return ready;
    sh_modserve_prepared *index = in->index;
    in->index = NULL;
    int changed = 0, r = sh_modserve_index_commit(index, &changed);
    if (changed) sh_modscope_note_changed();
    return r < 0 ? r : 1;
}

static int ae_asset_main(ae_asset_input *in, sh_main_call_fn fn)
{
    int result;
    ULONGLONG deadline = GetTickCount64() + 3000;
    while (!ae_asset_cancelled(in)) {
        if (slot_run_on_main(NULL, fn, in, 1000, &result) && result != AE_ASSET_RETRY) return result;
        if (GetTickCount64() >= deadline) break;
        Sleep(10);
    }
    return 0;
}

static void ae_asset_err(char *err, size_t err_cap, const char *msg)
{
    if (err && err_cap && !err[0] && msg && msg[0])
        _snprintf_s(err, err_cap, _TRUNCATE, "%s", msg);
}

static int ae_asset_stock(ae_asset_input *in, sh_modmanifest_row *row, char *err, size_t err_cap)
{
    sh_modmanifest_list one = {0};
    char *why = NULL, *serve_cause = NULL;
    one.rows = row;
    one.count = 1;
    if (ae_asset_cancelled(in)) return 0;
    int built = sh_cache_stock_compose_why(&one, &why);
    if (built < 0) {
        char msg[320];
        _snprintf_s(msg, sizeof msg, _TRUNCATE,
                    "The DOOM campaign content for this map could not be prepared%s%s.",
                    why && why[0] ? ": " : "", why && why[0] ? why : "");
        ae_asset_err(err, err_cap, msg);
        free(why);
        return 0;
    }
    free(why);
    /* A cancelled attempt can leave a valid composition on disk without
     * having ever published it. A pin requires the exact composition hash. */
    if (built == 0 && sh_modserve_row_served(row, NULL) == SH_MODSERVE_ROW_SERVED) return 1;
    for (int i = 0; i < 3 && !ae_asset_cancelled(in); ++i) {
        in->index = sh_modserve_index_prepare();
        if (!in->index) {
            ae_asset_err(err, err_cap, "The serving index for DOOM campaign content could not be prepared.");
            return 0;
        }
        int r = ae_asset_main(in, ae_commit_asset);
        if (in->index) sh_modserve_index_discard(in->index);
        in->index = NULL;
        if (r != -2) {
            if (r == 1 && sh_modserve_row_served(row, &serve_cause) == SH_MODSERVE_ROW_SERVED) {
                free(serve_cause);
                return 1;
            }
            ae_asset_err(err, err_cap, serve_cause && serve_cause[0] ? serve_cause
                         : "The editor was busy while committing DOOM campaign content. Try again.");
            free(serve_cause);
            return 0;
        }
    }
    ae_asset_err(err, err_cap, "The serving index changed while preparing DOOM campaign content. Try again.");
    return 0;
}

/* The worker and the native drain ask the same resolver about the union of
 * the incoming object and the current map. Only the worker may create a new
 * composition for a prepared asset. No borrowed engine memory crosses here. */
static int ae_paste_rows(char **live, size_t nl, char **incoming, size_t ni, int preview,
                         sh_modmanifest_list *rows)
{
    const char **all = calloc(nl + ni, sizeof *all);
    if (!all) return 0;
    for (size_t i = 0; i < nl; ++i) all[i] = live[i];
    for (size_t i = 0; i < ni; ++i) all[nl + i] = incoming[i];
    int n = preview == 2 ? sh_modmanifest_prepare_rows(all, nl + ni, rows)
          : preview ? sh_modmanifest_preview_rows(all, nl + ni, rows)
                    : sh_modmanifest_rows_for(all, nl + ni, rows);
    free(all);
    return n >= 0;
}

int sh_apply_prepare_asset_ex(int context, const char *text, volatile long *cancel_flag,
                              char *err, size_t err_cap)
{
    ae_asset_input in = {0};
    sh_modmanifest_list rows = {0};
    char **names = NULL;
    int failed = 0, ok = 0;
    if (err && err_cap) err[0] = '\0';
    if (ae_on_main_thread() != 0 || !context || !text || !*text) return 0;
    in.context = context;
    in.cancel = cancel_flag;
    size_t count = sh_modmanifest_placed_names(text, strlen(text), &names, &failed);
    if (failed) ae_asset_err(err, err_cap, "The selected asset text could not be read.");
    if (!failed && !count) ok = 1;
    if (!failed && count) {
        if (ae_asset_main(&in, ae_capture_asset_names) == 1) {
            sh_modserve_read_begin();
            __try { ok = ae_paste_rows(in.names, in.count, names, count, 2, &rows); }
            __finally { sh_modserve_read_end(); }
            if (!ok) ae_asset_err(err, err_cap, "The required campaign or mod files for this asset could not be resolved.");
            for (size_t i = 0; ok && i < rows.count; ++i)
                if (sh_modmanifest_row_is_stock(&rows.rows[i])) ok = ae_asset_stock(&in, &rows.rows[i], err, err_cap);
        } else if (!ae_asset_cancelled(&in)) {
            ae_asset_err(err, err_cap, "The editor was busy or not in an open map while preparing the asset. Try again.");
        }
    }
    sh_modmanifest_list_free(&rows);
    sh_modmanifest_names_free(in.names, in.count);
    sh_modmanifest_names_free(names, count);
    return ok;
}

int sh_apply_prepare_asset(int context, const char *text, volatile long *cancel_flag)
{
    return sh_apply_prepare_asset_ex(context, text, cancel_flag, NULL, 0);
}

static int ae_prepare_paste_content(const char *prefab_text, int prepared)
{
    sh_modmanifest_list rows = {0};
    char **pnames = NULL, **mnames = NULL;
    char (*hashes)[65] = NULL;
    const char **listing = NULL;
    size_t pcount, mcount = 0, plen;
    int failed = 0, nh, changed, ok = 0;

    if (!prefab_text || !prefab_text[0]) return 0;
    plen = strlen(prefab_text);
    pcount = sh_modmanifest_placed_names(prefab_text, plen, &pnames, &failed);
    if (failed) goto done;
    if (!pcount) { ok = 1; goto done; }
    if (sh_modscope_live_names(&mnames, &mcount) < 0) goto done;
    if (!ae_paste_rows(mnames, mcount, pnames, pcount, prepared, &rows)) goto done;
    if (prepared) {
        /* A concurrent edit can change the required stock unit. Do not
         * instantiate against stale materials or rescan on this thread. */
        for (size_t i = 0; i < rows.count; ++i)
            if (sh_modmanifest_row_is_stock(&rows.rows[i]) &&
                sh_modserve_row_served(&rows.rows[i], NULL) != SH_MODSERVE_ROW_SERVED) goto done;
    }
    nh = sh_modmanifest_listing(&rows, NULL, 0, &hashes);
    if (nh < 0) goto done;
    if (nh && sh_modserve_scope_enabled()) {
        listing = (const char **)calloc((size_t)nh, sizeof *listing);
        if (!listing) goto done;
        for (int h = 0; h < nh; h++) listing[h] = hashes[h];
        (void)sh_modserve_scope_prefab_keep();
        changed = sh_modserve_scope_set(listing, nh, 1);
        sh_modserve_prefab_files((const char (*)[65])hashes, nh);
        if (changed < 0) goto done;
        /* Validate the live map and the exact incoming rows together. The
         * worker may have seen a different edit. Preserve paste validation
         * and palette synchronization even when the preview was reusable. */
        int work = sh_modserve_paste_begin((const char *const *)mnames, mcount,
                                          (const char *const *)pnames, pcount);
        __try {
            if ((changed || work || sh_modserve_scope_activation_owed()) &&
                sh_modserve_scope_activate("place in map") < 0) failed = 1;
        } __finally {
            sh_modserve_placement_end();
        }
        if (failed) goto done;
    } else if (nh && sh_modmanifest_activate(&rows) < 0) goto done;
    if (!sh_modserve_paste_ready(&rows, (const char *const *)pnames, pcount)) goto done;
    sh_modserve_prepare_prefab_actors(prefab_text, plen, &rows);
    ok = 1;
done:
    free(listing);
    free(hashes);
    sh_modmanifest_list_free(&rows);
    sh_modmanifest_names_free(mnames, mcount);
    sh_modmanifest_names_free(pnames, pcount);
    return ok;
}
#endif

static int ae_mkcmd_instantiate(const char *prefab_text, int prepared)
{
#ifndef SH_APPLY_ENGINE_TESTING
    if (!ae_prepare_paste_content(prefab_text, prepared)) {
        g_place_why = "required content for this placement could not be prepared";
        backend_log("APPLY place: required content unavailable before native paste");
        return AE_PASTE_FAILED;
    }
#endif
    g_place_why = "the editor could not read the prefab file (re-save it or pick another)";
    if (!ae_mkcmd_one(prefab_text)) return AE_PASTE_FAILED;

    /* Paste is dispatched by action so the engine performs the required state transitions itself. */
    const uint8_t *ed = ae_editor_session();
    g_place_why = "no editor is open";
    if (!ed) { backend_log("APPLY place: no editor session -> staged only"); return AE_PASTE_STAGED; }

    /* The mode subobject is active only in EntityMode (state 2). */
    int editor_state = 0;
    g_place_why = "the editor is not in Object mode";
    if (!ae_read_u32_safe(ed + ED_ENTITY_MODE_OFF, &editor_state) || editor_state != 2) {
        backend_log("APPLY place: not EntityMode -> staged only");
        return AE_PASTE_STAGED;
    }

    g_place_why = "copy and paste is turned off (snapEdit_enableCopyPaste is 0)";
    if (!sh_iface_engine_copy_paste_enabled()) {
        backend_log("APPLY place: native copy/paste is disabled or unavailable -> staged only");
        return AE_PASTE_STAGED;
    }
    /* Staging +0x209E0/+0x209E4, the paste bit (+0x41, 0x40) and action 0x5C at mode +0x424 are build 13954591's. */

    /* Native paste requires a nonempty, bounded staged entity list. */
    int ent_count = 0;
    g_place_why = "the prefab is empty or too large to paste";
    if (!ae_read_u32_safe(ed + PASTE_PREFAB_ENTCOUNT_OFF, &ent_count) ||
        ent_count < 1 || ent_count > PREFAB_MAX_ENTITIES) {
        char l[128];
        _snprintf_s(l, sizeof l, _TRUNCATE, "APPLY place: staged entity count %d out of range -> staged only", ent_count);
        backend_log(l);
        return AE_PASTE_STAGED;
    }

    /* The mode is checked before the selection is cleared, which can change it to idle; manipulation state is
     * rejected so a second Load/Place cannot clear a held prefab. */
    int mode_state = 0;
    g_place_why = "something is already held in the 3D view";
    if (!ae_read_u32_safe(ed + ED_MODE_OBJ_OFF + AE_MODE_STATE_OFF, &mode_state) ||
        (mode_state != 1 && mode_state != 2)) {
        char l[128];
        _snprintf_s(l, sizeof l, _TRUNCATE,
                    "APPLY place: mode busy (mode+0x1ac=%d, likely already holding) -> staged only", mode_state);
        backend_log(l);
        return AE_PASTE_STAGED;
    }

    /* The interface clear may refuse during manipulation; verify its result below. */
    sh_iface *iface = sh_ui_get_iface();
    if (iface && iface->vtbl && iface->vtbl->clear_selection)
        iface->vtbl->clear_selection(iface);

    void *sel = NULL;
    int   sel_count = -1;
    g_place_why = "the editor would not clear the selection (deselect everything first)";
    if (!sh_read_ptr(ed + ED_SEL_OBJ_OFF, &sel) || !sel ||
        !ae_read_u32_safe((const uint8_t *)sel + SEL_COUNT_OFF, &sel_count) || sel_count != 0) {
        char l[128];
        _snprintf_s(l, sizeof l, _TRUNCATE,
                    "APPLY place: selection not empty (count=%d) -> staged only (placing would mis-wire)", sel_count);
        backend_log(l);
        return AE_PASTE_STAGED;
    }

    /* Native paste is unavailable while an entity is hovered. */
    int hovered = 0;
    g_place_why = "the cursor was over an entity, where the editor does not paste";
    if (!ae_read_u32_safe((const uint8_t *)sel + SEL_HOVERED_OFF, &hovered) || hovered != -1) {
        backend_log("APPLY place: hovering an entity (engine refuses paste there) -> staged only");
        return AE_PASTE_STAGED;
    }

    /* Staging leaves the cached paste bit stale. Refresh only this bit after
     * validating the copy/paste cvar, entity count, mode and hover state. */
    unsigned char *flags1 = (unsigned char *)((uintptr_t)ed + ED_MODE_OBJ_OFF +
                                              MODE_IDLE_SUBSTATE_OFF + SUBSTATE_FLAGS1_OFF);
    /* Write the action ID before the arming word. */
    int armed = 0;
    g_place_why = "the editor did not take the paste request";
    __try {
        *(volatile unsigned char *)flags1 = (unsigned char)(*(volatile unsigned char *)flags1 |
                                                            SUBSTATE_PASTE_AVAIL_BIT);
        *(volatile int *)((uintptr_t)ed + ED_MODE_OBJ_OFF + MODE_ACTION_ID_OFF)  = EDITOR_ACTION_PASTE;
        _ReadWriteBarrier();
        *(volatile int *)((uintptr_t)ed + ED_MODE_OBJ_OFF + MODE_ACTION_ARM_OFF) = MODE_ACTION_ARMED;
        armed = 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        backend_log("APPLY place: arming the action slot faulted -> staged only");
        armed = 0;
    }
    if (!armed) return AE_PASTE_STAGED;


    char l[128];
    _snprintf_s(l, sizeof l, _TRUNCATE, "APPLY place: native paste queued for %d staged entities", ent_count);
    backend_log(l);
    return AE_PASTE_ARMED;
}



static int ae_op_is(const char *op, const char *const *names)
{
    for (; *names; names++) if (strcmp(op, *names) == 0) return 1;
    return 0;
}
/* The one result line for an apply, titled by the surface that asked for it. */
static void ae_toast_result(const char *op, int applied, int total)
{
    static const char *const quiet_ops[] = { "load-prefab", "tl-inherit-portable", "accl", "acctargets", "fly-to", NULL };
    static const char *const stack_ops[] = { "bss", "bsi", "bsf", "bsb", "bse", NULL };
    sh_iface *iface = sh_ui_get_iface();
    const char *title;
    char text[192];
    char line[200];

    /* Log even when no engine toast is available. */
    _snprintf_s(line, sizeof line, _TRUNCATE, "APPLY: %s applied %d/%d", op[0] ? op : "apply", applied, total);
    backend_log(line);
    /* These callers own their toast (Load / Place says where the prefab went;
     * accl names its receiver) or are silent maintenance. */
    if (ae_op_is(op, quiet_ops) || !iface || !iface->vtbl || !iface->vtbl->toast) return;

    if (strcmp(op, "mkcmd") == 0) {
        iface->vtbl->toast(iface, "SnapStack", applied
                           ? "Command entity ready: press Ctrl+V in the 3D view to place it."
                           : "The command entity could not be made; nothing was changed.");
        return;
    }
    title = ae_op_is(op, stack_ops) ? "SnapStack" : strcmp(op, "save-timeline") == 0 ? "Timeline" : "Entity edit";
    if (total == 1)
        strcpy_s(text, sizeof text, applied ? "The change was applied." : "The change was not applied.");
    else if (applied == total)
        _snprintf_s(text, sizeof text, _TRUNCATE, "Changed %d of %d entities.", applied, total);
    else
        _snprintf_s(text, sizeof text, _TRUNCATE, "Changed %d of %d entities; %d could not be changed.",
                    applied, total, total - applied);
    iface->vtbl->toast(iface, title, text);
}

/* Shared item dispatcher. A staged-only kind-2 item counts as applied;
 * the place watch distinguishes it from an armed native paste action. */
#ifdef SH_APPLY_ENGINE_TESTING
static int (*g_apply_test_executor)(int, int, const char *);
#endif
static int ae_run_item(int kind, int id, const char *text)
{
    if (sh_script_dev_locked()) return 0;
    int prepared = kind == SH_APPLY_PREPARED_ASSET;
    if (kind == SH_APPLY_PLACE_IN_MAP || prepared) {
        if (!id || id != sh_editor_frame_map_context()) {
            g_place_reason = SH_PREFAB_MAP_CHANGED;
            InterlockedExchange(&g_place_decided, SH_PREFAB_PLACE_MAP_CHANGED);
            InterlockedIncrement(&g_place_seq);
            return 0;
        }
        kind = 2;
    }
#ifdef SH_APPLY_ENGINE_TESTING
    return g_apply_test_executor ? g_apply_test_executor(kind, id, text) : 0;
#else
    if (!text) return 0;
    if (kind == 2) {
        const uint8_t *session = ae_editor_session();
        if (prepared && !ae_asset_idle()) {
            g_place_reason = "the editor is busy or the selection changed";
            InterlockedExchange(&g_place_decided, AE_PASTE_FAILED);
            InterlockedIncrement(&g_place_seq);
            return 0;
        }
        free(g_paste_notice);
        g_paste_notice = session && ae_undo_mark(session, &g_paste_cursor, &g_paste_count)
            ? sh_prefab_mods_take_notice(id, text) : NULL;
        g_paste_context = id;
        int pr = ae_mkcmd_instantiate(text, prepared);
        g_place_reason = pr == AE_PASTE_ARMED ? "" : (g_place_why ? g_place_why : "");
        InterlockedExchange(&g_place_decided, pr);
        if (pr != AE_PASTE_ARMED) {
            free(g_paste_notice);
            g_paste_notice = NULL;
            sh_modscope_prefab_finished();
        }
        if (pr == AE_PASTE_ARMED) {
            g_paste_finishing = 1;
            g_nav_place_tick = GetTickCount64();
            InterlockedExchange(&g_nav_place_pending, 1);
            g_paste_queued_at = GetTickCount64();
            InterlockedExchange(&g_paste_watch, 1);
        }
        InterlockedIncrement(&g_place_seq);   /* last: publishes the reason and result */
        return (pr != AE_PASTE_FAILED);
    }
    if (kind == 4) return sh_fly_to_request(id, sh_ui_get_iface());   /* fly to entity; serviced by the editor frames */
    return (kind == 1) ? ae_mkcmd_one(text)
         : (kind == 3) ? ae_apply_target_write(id, atoi(text))
                       : ae_apply_one(id, text);
#endif
}


/* Consume a blocking request on the engine command drain. Batch execution
 * owns the result toast. */
static void ae_sync_consume_and_run(void)
{
    apply_item_copy *items = NULL;
    int count = 0, take = 0;
    char op[32]; op[0] = '\0';

    if (!g_pending_lock_init) return;
    EnterCriticalSection(&g_pending_lock);
    if (g_sync_req.state == AE_SYNC_PUBLISHED) {
        items   = g_sync_req.items;  count   = g_sync_req.count;
        memcpy(op, g_sync_req.op, sizeof op); op[sizeof op - 1] = '\0';
        g_sync_req.items = NULL; g_sync_req.count = 0;
        g_sync_req.state = AE_SYNC_RUNNING;
        take = 1;
    }
    LeaveCriticalSection(&g_pending_lock);
    if (!take) return;

    int applied = 0;
    for (int i = 0; i < count; i++)
        if (items && ae_run_item(items[i].kind, items[i].id, items[i].text)) applied++;
#ifndef SH_APPLY_ENGINE_TESTING
    ae_commit_batch_entity_edits();
#endif
    ae_toast_result(op, applied, count);
    if (items) { for (int i = 0; i < count; i++) free(items[i].text); free(items); }

    EnterCriticalSection(&g_pending_lock);
    g_sync_req.applied = applied;
    if (g_sync_req.state == AE_SYNC_RUNNING) {
        g_sync_req.state = AE_SYNC_DONE;
        if (g_sync_ev) SetEvent(g_sync_ev);
    } else {
        /* The waiter abandoned this running request; no result remains to collect. */
        g_sync_req.state = AE_SYNC_EMPTY;
    }
    LeaveCriticalSection(&g_pending_lock);
}

static void __cdecl ae_clone_bss_apply_cmd(void)
{
    if (ae_on_main_thread() != 1) return;
    apply_item_copy *items = NULL;
    int count = 0;
    char op[32];

    if (g_pending_lock_init) EnterCriticalSection(&g_pending_lock);
    items = g_pending_items; count = g_pending_count;
    memcpy(op, g_pending_op, sizeof op); op[sizeof op - 1] = '\0';
    g_pending_items = NULL; g_pending_count = 0; g_pending_op[0] = '\0';
    if (g_pending_lock_init) LeaveCriticalSection(&g_pending_lock);

    if (items && count > 0) {
        int applied = 0;
        for (int i = 0; i < count; i++)
            if (ae_run_item(items[i].kind, items[i].id, items[i].text)) applied++;
#ifndef SH_APPLY_ENGINE_TESTING
        ae_commit_batch_entity_edits();
#endif
        ae_toast_result(op, applied, count);


        for (int i = 0; i < count; i++) free(items[i].text);
        free(items);
    }
    /* Duplicate command text can find an empty store; do not toast an empty batch. */


    ae_sync_consume_and_run();
}

/* Publish readiness only after AddCommand returns. Concurrent first callers
 * refuse while registration is running; AddCommand owns its registry lock. */
static int ae_ensure_command(void)
{
    LONG state = InterlockedCompareExchange(&g_cmd_registered, 1, 0);
    if (state != 0) return state == 2;
    if (!g_add_command || !g_cmdsys) {
        InterlockedExchange(&g_cmd_registered, 0);   /* Permit a later retry after dependencies bind. */
        return 0;
    }
    __try {
        g_add_command(g_cmdsys, CLONE_BSS_CMD, (void *)ae_clone_bss_apply_cmd, NULL,
                      "clone bss apply (decl-safe)", 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        InterlockedExchange(&g_cmd_registered, 0);
        return 0;
    }
    InterlockedExchange(&g_cmd_registered, 2);
    backend_log("APPLY: clone_bss_apply engine command registered (command-buffer apply routing live)");
    return 1;
}

/* Takes ownership of copy on every outcome; DONE supplies out_applied. A pending timeout withdraws and frees the
 * work, a running one leaves ownership with the drain. BufferCommandText has no cross-thread queue lock, so
 * publication can race other engine command-buffer appends. */
static int ae_marshal_publish_and_wait(apply_item_copy *copy, int built, const char *op,
                                       int *out_applied)
{
    *out_applied = 0;
    if (!g_pending_lock_init || !g_sync_ev || !g_buffer_cmd || !g_cmdsys || !ae_ensure_command()) {
        if (copy) { for (int i = 0; i < built; i++) free(copy[i].text); free(copy); }
        return AE_MARSHAL_UNAVAILABLE;
    }

    EnterCriticalSection(&g_pending_lock);
    if (g_sync_req.state != AE_SYNC_EMPTY) {
        /* Never run a competing request inline when the slot is occupied. */
        LeaveCriticalSection(&g_pending_lock);
        if (copy) { for (int i = 0; i < built; i++) free(copy[i].text); free(copy); }
        backend_log("APPLY sync-marshal: request slot busy -> declined");
        return AE_MARSHAL_UNAVAILABLE;
    }
    ResetEvent(g_sync_ev);
    g_sync_req.items   = copy;  g_sync_req.count  = built;
    if (op) strncpy_s(g_sync_req.op, sizeof g_sync_req.op, op, _TRUNCATE);
    else    g_sync_req.op[0] = '\0';
    g_sync_req.applied = 0;
    g_sync_req.state   = AE_SYNC_PUBLISHED;
    LeaveCriticalSection(&g_pending_lock);

    int enq = 0;
    __try { g_buffer_cmd(g_cmdsys, CLONE_BSS_CMD "\n"); enq = 1; }
    __except (EXCEPTION_EXECUTE_HANDLER) { enq = 0; }
    /* Even a failed append may race a drain; wait before attempting withdrawal. */

    DWORD wr = WaitForSingleObject(g_sync_ev, enq ? AE_MARSHAL_WAIT_MS : 50);
    (void)wr;
    EnterCriticalSection(&g_pending_lock);
    if (g_sync_req.state == AE_SYNC_DONE) {
        *out_applied = g_sync_req.applied;
        g_sync_req.state = AE_SYNC_EMPTY;
        LeaveCriticalSection(&g_pending_lock);
        return AE_MARSHAL_DONE;
    }
    if (g_sync_req.state == AE_SYNC_PUBLISHED) {
        /* Still pending: withdraw under the lock, so this batch cannot execute later. */
        apply_item_copy *mine = g_sync_req.items; int n = g_sync_req.count;
        g_sync_req.items = NULL; g_sync_req.count = 0;
        g_sync_req.state = AE_SYNC_EMPTY;
        LeaveCriticalSection(&g_pending_lock);
        if (mine) { for (int i = 0; i < n; i++) free(mine[i].text); free(mine); }
        backend_log("APPLY sync-marshal: engine never drained the request -> withdrawn, 0 applied");
        return AE_MARSHAL_NOT_RUN;
    }
    /* Already running: allow a grace period, then report an unknown outcome. */
    LeaveCriticalSection(&g_pending_lock);
    wr = WaitForSingleObject(g_sync_ev, AE_MARSHAL_GRACE_MS);
    (void)wr;
    EnterCriticalSection(&g_pending_lock);
    if (g_sync_req.state == AE_SYNC_DONE) {
        *out_applied = g_sync_req.applied;
        g_sync_req.state = AE_SYNC_EMPTY;
        LeaveCriticalSection(&g_pending_lock);
        return AE_MARSHAL_DONE;
    }
    g_sync_req.state = AE_SYNC_ABANDONED;   /* The drain resets the abandoned request when it finishes. */
    LeaveCriticalSection(&g_pending_lock);
    backend_log("APPLY sync-marshal: request picked up but not completed in time -- outcome unknown "
                "(the drain's own toast/log has the truth if it lands)");
    return AE_MARSHAL_LOST;
}


static int ae_apply_marshal(const sh_apply_item *items, int count, const char *op, int *out_applied)
{
    *out_applied = 0;
    apply_item_copy *copy = (apply_item_copy *)calloc((size_t)count, sizeof(apply_item_copy));
    if (!copy) return AE_MARSHAL_UNAVAILABLE;
    int built = 0;
    for (int i = 0; i < count; i++) {
        const char *t = items[i].text ? items[i].text : "";
        size_t len = strlen(t);
        char *tc = (char *)malloc(len + 1);
        if (!tc) break;
        memcpy(tc, t, len); tc[len] = '\0';
        copy[built].kind = items[i].kind;
        copy[built].id   = items[i].id;
        copy[built].text = tc;
        built++;
    }
    if (built != count) {   /* Reject allocation failure without running a partial copy. */
        for (int i = 0; i < built; i++) free(copy[i].text);
        free(copy);
        return AE_MARSHAL_UNAVAILABLE;
    }
    return ae_marshal_publish_and_wait(copy, built, op, out_applied);
}

/* Serialize a live entity using the clone base at ent + 8: owned text, or NULL. */
static char *slot_serialize_entity(sh_iface *self, int id)
{
    (void)self;
    void *array = NULL; uint32_t count = 0;
    if (!ae_entity_array(&array, &count)) return NULL;
    void *ent = ae_entity_ptr(array, count, id);
    if (!ent) return NULL;

    void *cloneBase = (void *)((uint8_t *)ent + ENT_VALID_OFF);
    /* EntityClone dereferences cloneBase + 0x150 without a null check, and half-built entities during Play can lack
     * this defsub, so they are rejected before cloning. */
    {
        void *defsub = NULL;
        if (!sh_read_ptr((const uint8_t *)cloneBase + ENT_CLONE_DEFSUB_OFF, &defsub) ||
            defsub == NULL)
            return NULL;
    }
    return ae_serialize_to_json("idSnapEntity", cloneBase);
}

/* Navigation callbacks read current editor entities, including unsaved changes. */
int sh_apply_engine_entity_count(void *ctx)
{
    void *array = NULL; uint32_t count = 0;
    (void)ctx;
    if (!ae_entity_array(&array, &count)) return 0;
    return (int)count;
}

int sh_apply_engine_entity_valid(int id, void *ctx)
{
    void *array = NULL; uint32_t count = 0;
    (void)ctx;
    if (!ae_entity_array(&array, &count)) return 0;
    return ae_entity_ptr(array, count, id) != NULL;
}

int sh_apply_engine_entity_json(int id, char *out, int cap, void *ctx)
{
    char *json = slot_serialize_entity(NULL, id);
    size_t n = json ? strlen(json) : 0;
    (void)ctx;
    if (out && cap > 0) out[0] = '\0';
    if (json && out && n < (size_t)cap) memcpy(out, json, n + 1);
    sh_iface_text_free(json);
    return n > INT_MAX ? INT_MAX : (int)n;   /* the whole length; not copied when it is cap or more */
}

/* Which room an entity belongs to, as the editor holds it. The paste path
 * (0x140CDCB40) reads this same array to decide whether an entity has crossed
 * rooms, and transforms its coordinates when it has. */
static int ae_entity_instance(int id)
{
    const uint8_t *ed = ae_editor_session();
    void *map = NULL, *owners = NULL;
    int owner = -1;
    if (!ed || id < 0) return -1;
    if (!sh_read_ptr(ed + ED_MAP_OBJ_OFF, &map) || !map) return -1;
    if (!sh_read_ptr((const uint8_t *)map + MAP_ENT_INSTANCE_OFF, &owners) || !owners) return -1;
    if (!ae_read_u32_safe((const uint8_t *)owners + (size_t)id * 4, &owner)) return -1;
    return owner;
}

int sh_apply_engine_entity_transform(int id, float origin[3], float m[3][3],
                                     float size[3], int *instance, void *ctx)
{
    void *array = NULL, *ent = NULL;
    uint32_t count = 0;
    float t[15];
    int i, r, c;
    (void)ctx;
    if (instance) *instance = -1;
    if (!ae_entity_array(&array, &count)) return 0;
    ent = ae_entity_ptr(array, count, id);
    if (!ent) return 0;
    __try {
        memcpy(t, (const uint8_t *)ent + ENT_VALID_OFF + ENT_TRANSFORM_OFF, sizeof t);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    for (i = 0; i < 15; i++) if (!_finite(t[i])) return 0;
    for (i = 12; i < 15; i++) if (!(t[i] > 0.0f)) return 0;
    for (i = 0; i < 3; i++) origin[i] = t[i];
    for (r = 0; r < 3; r++)
        for (c = 0; c < 3; c++) m[r][c] = t[3 + r * 3 + c];
    for (i = 0; i < 3; i++) size[i] = t[12 + i];
    if (instance) *instance = ae_entity_instance(id);
    return 1;
}

/* One idSnapMapEdit through EditorMapToJson into a malloc'd copy. */
static int ae_map_json(void *map, char **out, size_t *len)
{
    uint8_t str[IDSTR_SIZE] = {0};
    char *copy = NULL;
    int initialized = 0, ok = 0, length = 0;
    uint32_t main_id = 0;
    *out = NULL; *len = 0;
    if (!map || !g_idstr_ctor || !g_idstr_dtor || !g_editor_map_to_json || !g_main_thread_at ||
        !sh_read_u32((const uint8_t *)g_main_thread_at, &main_id) ||
        main_id != GetCurrentThreadId()) return 0;
    __try {
        g_idstr_ctor(str, ""); initialized = 1;
        SH_PERF_BEGIN(t0);
        int wrote = sh_rawmap_snapshot(g_editor_map_to_json, map, str);
        SH_PERF_END(SH_PERF_MAP_SERIALIZE, t0);
        if (wrote &&
            ae_read_u32_safe(str + IDSTR_LEN_OFF, &length) &&
            length > 0) {
            copy = (char *)malloc((size_t)length + 1);
            if (copy && ae_read_idstr(str, copy, length + 1) == length) ok = 1;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { ok = 0; }
    if (initialized) {
        __try { g_idstr_dtor(str); } __except (EXCEPTION_EXECUTE_HANDLER) { ok = 0; }
    }
    if (!ok) { free(copy); return 0; }
    *out = copy; *len = (size_t)length; return 1;
}

int sh_apply_engine_nav_snapshot(char **out, size_t *len, void *ctx)
{
    void *map = NULL;
    const uint8_t *ed;
    (void)ctx;
    *out = NULL; *len = 0;
    ed = ae_editor_session();
    if (!ed || !sh_read_ptr(ed + ED_MAP_OBJ_OFF, &map)) return 0;
    return ae_map_json(map, out, len);
}

int sh_apply_engine_map_json(const void *edit_map, char **out, size_t *len)
{
    if (out) *out = NULL;
    if (len) *len = 0;
    if (!out || !len) return 0;
    return ae_map_json((void *)edit_map, out, len);
}

/* idSnapMap::entities is a contiguous array of cloned idSnapEntity declarations.
 * Read it while SerializeToJson's temporary map is alive, in JSON array order.
 * Live sparse IDs are unsuitable here: duplicates can share their saved ID. */
#define AE_SNAPSHOT_ENTITIES_OFF 0x20
#define AE_SNAPSHOT_COUNT_OFF   0x28
#define AE_SNAPSHOT_ENTITY_SIZE 0x1b0
#define AE_DECL_RESOLVED_OFF    0x130
#define AE_PROBE_VOLUME_DEF     "snapmaps/volume/blocking"
#define AE_DECL_TEXT_CAP        (4 * 1024 * 1024)

/* What the size resolver may do for the snapshot being read. */
typedef struct ae_box_size_ctx {
    const uint8_t *snapshot;    /* SerializeToJson's temporary idSnapMap */
    int converting;             /* a conversion is under way; no later read follows */
    int inherited;              /* boxes measured from the entityDef instead */
} ae_box_size_ctx;

static int ae_snapshot_box_size(unsigned index, float size[3], void *ctx)
{
    ae_box_size_ctx *box = (ae_box_size_ctx *)ctx;
    const uint8_t *snapshot = box->snapshot;
    void *entities = NULL, *text = NULL;
    uint32_t count = 0, length = 0;
    const uint8_t *resolved;
    if (snapshot && sh_read_u32(snapshot + AE_SNAPSHOT_COUNT_OFF, &count) &&
        count <= ENT_COUNT_CAP && index < count &&
        sh_read_ptr(snapshot + AE_SNAPSHOT_ENTITIES_OFF, &entities) && entities) {
        resolved = (const uint8_t *)entities + (size_t)index * AE_SNAPSHOT_ENTITY_SIZE +
                   AE_DECL_RESOLVED_OFF;
        if (sh_read_u32(resolved + IDSTR_LEN_OFF, &length) &&
            length && length < AE_DECL_TEXT_CAP &&
            sh_read_ptr(resolved + IDSTR_DATA_OFF, &text) && text)
            /* Read but not a usable box: that box alone is left out. */
            return sh_nav_regions_decl_size((const char *)text, length, size) ? 1 : -1;
    }
    /* In the editor an unmeasured box has only just been placed and the next read gets it. A conversion has no
     * next read, so the box takes its entityDef's size through nav_entitydef, and any axis the map spells wins. */
    if (box->converting && sh_nav_entitydef_box_size(AE_PROBE_VOLUME_DEF, size)) {
        box->inherited++;
        return 1;
    }
    return 0;
}

typedef struct ae_nav_visit_ctx {
    sh_nav_map *out;
    ae_box_size_ctx box;
} ae_nav_visit_ctx;

static int ae_nav_snapshot_visit(const void *snapshot, const void *json_idstr, void *ctx)
{
    ae_nav_visit_ctx *visit = (ae_nav_visit_ctx *)ctx;
    uint32_t length = 0;
    void *text = NULL;
    int ok;
    if (!sh_read_u32((const uint8_t *)json_idstr + IDSTR_LEN_OFF, &length) ||
        !length || length >= 32 * 1024 * 1024 ||
        !sh_read_ptr((const uint8_t *)json_idstr + IDSTR_DATA_OFF, &text)) return 0;
    visit->box.snapshot = (const uint8_t *)snapshot;
    SH_PERF_BEGIN(t0);
    ok = sh_nav_regions_read_resolved((const char *)text, length, visit->out,
                                      ae_snapshot_box_size, &visit->box);
    SH_PERF_END(SH_PERF_NAV_PARSE, t0);
    return ok;
}

/* Serialize one idSnapMapEdit -- the editor's, or the one being converted --
 * through EditorMapToJson and read its navigation while the temporary is alive. */
static int ae_nav_read_edit_map(const void *edit_map, int converting, sh_nav_map *out, void *ctx)
{
    uint8_t str[IDSTR_SIZE] = {0};
    ae_nav_visit_ctx visit;
    int initialized = 0, ok = 0;
    char line[160];
    (void)ctx;
    if (!edit_map || !out || !g_idstr_ctor || !g_idstr_dtor || !g_editor_map_to_json) return 0;
    memset(&visit, 0, sizeof visit);
    visit.out = out;
    visit.box.converting = converting;
    __try {
        g_idstr_ctor(str, ""); initialized = 1;
        SH_PERF_BEGIN(t0);
        ok = sh_rawmap_snapshot_inspect(g_editor_map_to_json, (void *)edit_map, str,
                                        ae_nav_snapshot_visit, &visit);
        SH_PERF_END(SH_PERF_MAP_SERIALIZE, t0);
    } __except (EXCEPTION_EXECUTE_HANDLER) { ok = 0; }
    if (initialized) {
        __try { g_idstr_dtor(str); } __except (EXCEPTION_EXECUTE_HANDLER) { ok = 0; }
    }
    if (ok && visit.box.inherited) {
        _snprintf_s(line, sizeof line, _TRUNCATE,
                    "NAV: %d blocking box(es) took their size from the entityDef "
                    "(the engine had not resolved it)", visit.box.inherited);
        backend_log(line);
    }
    return ok;
}

/* The module declaration names an idSnapMapEdit places, in record order:
 * record +0 -> instance wrapper, wrapper +0 -> module decl, decl +8 -> name. */
static int ae_nav_edit_modules(const void *edit_map, char *names, size_t name_cap,
                               int cap, void *ctx)
{
    const uint8_t *map = (const uint8_t *)edit_map;
    void *records = NULL;
    uint32_t count = 0;
    int i;
    (void)ctx;
    if (!map || !names || !name_cap ||
        !sh_read_ptr(map + MAP_MODULES_OFF, &records) ||
        !sh_read_u32(map + MAP_MODULES_OFF + 8, &count) ||
        count > (uint32_t)cap || (count && !records)) return -1;
    for (i = 0; i < (int)count; i++) {
        void *wrapper = NULL, *decl = NULL, *name = NULL;
        char *dst = names + (size_t)i * name_cap;
        dst[0] = 0;
        if (!sh_read_ptr((const uint8_t *)records + (size_t)i * MAP_MODULE_STRIDE, &wrapper) ||
            !wrapper || !sh_read_ptr(wrapper, &decl) || !decl ||
            !sh_read_ptr((const uint8_t *)decl + 8, &name) || !name) continue;
        __try { strncpy_s(dst, name_cap, (const char *)name, _TRUNCATE); }
        __except (EXCEPTION_EXECUTE_HANDLER) { dst[0] = 0; }
    }
    return (int)count;
}

/* The idSnapMapEdit SnapMapEditToSnapBuild is converting, set by its detour for
 * the length of the pre-build snapshot. Thread-local: the conversion and the
 * snapshot both run on the main thread. */
static __declspec(thread) const void *g_nav_build_map;
static volatile LONG g_nav_last_source = -1;    /* no conversion yet this session */

void sh_apply_engine_nav_build_begin(const void *build_map) { g_nav_build_map = build_map; }
void sh_apply_engine_nav_build_end(void) { g_nav_build_map = NULL; }

const char *sh_apply_engine_nav_build_source(void)
{
    LONG source = InterlockedCompareExchange(&g_nav_last_source, 0, 0);
    if (source < 0) return "nowhere yet: no map has been played this session";
    return sh_nav_snapshot_source_name((sh_nav_snapshot_source)source);
}

int sh_apply_engine_nav_regions(sh_nav_map *out, void *ctx)
{
    sh_nav_snapshot_sources src;
    sh_nav_snapshot_result result;
    void *edit = NULL;
    int ok;
    char line[256];
    (void)ctx;
    if (!out || ae_on_main_thread() != 1 || !g_idstr_ctor || !g_idstr_dtor ||
        !g_editor_map_to_json) {
        if (g_nav_build_map) {
            InterlockedExchange(&g_nav_last_source, SH_NAV_SNAPSHOT_NONE);
            backend_log(ae_on_main_thread() != 1
                ? "NAV: Play has no custom navigation -- the map was converted off the main thread"
                : "NAV: Play has no custom navigation -- the map serializer is not resolved");
        }
        return 0;
    }
    if (g_editor &&!sh_read_ptr(g_editor + ED_MAP_OBJ_OFF, &edit)) edit = NULL;
    memset(&src, 0, sizeof src);
    src.build = g_nav_build_map;
    src.edit = edit;
    src.read = ae_nav_read_edit_map;
    src.modules = ae_nav_edit_modules;
    ok = sh_nav_snapshot_take(&src, out, &result);
    if (!src.build) return ok;
    InterlockedExchange(&g_nav_last_source, (LONG)result.source);
    if (result.source == SH_NAV_SNAPSHOT_EDITOR_FALLBACK) {
        _snprintf_s(line, sizeof line, _TRUNCATE,
                    "NAV: Play read the editor's map instead -- %s", result.why);
        backend_log(line);
    } else if (!ok) {
        _snprintf_s(line, sizeof line, _TRUNCATE,
                    "NAV: Play has no custom navigation -- %s", result.why);
        backend_log(line);
    } else {
        _snprintf_s(line, sizeof line, _TRUNCATE,
                    "NAV: Play read %s: %d module(s), %d marked or blocking box(es)",
                    sh_nav_snapshot_source_name(result.source), out->instance_count,
                    out->region_count);
        backend_log(line);
    }
    return ok;
}

static double ae_perf_msf(LONGLONG ticks)
{
    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);
    if (freq.QuadPart <= 0) return 0.0;
    return (double)ticks * 1000.0 / (double)freq.QuadPart;
}

/* Compares, once on demand, reading the whole map through the engine's serializer against reading one entity
 * at a time, to show whether reading only the marked volumes would be cheaper. */
#define AE_PROBE_VOLUME      "snapmaps/volume/blocking"

void sh_apply_engine_read_probe(void (*out)(const char *fmt, ...))
{
    char    *json = NULL, *one;
    size_t   len = 0;
    void    *array = NULL;
    uint32_t count = 0;
    LONGLONG t0;
    double   whole_ms, each_ms;
    int      id, served = 0, volumes = 0;

    if (!out) return;
    if (ae_on_main_thread() != 1) {
        out("Run this from the game console with the editor open.\n");
        return;
    }
    if (!ae_entity_array(&array, &count)) {
        out("No editor map is open.\n");
        return;
    }

    t0 = sh_perf_now();
    if (!sh_apply_engine_nav_snapshot(&json, &len, NULL)) {
        out("The whole-map read refused.\n");
        return;
    }
    whole_ms = ae_perf_msf(sh_perf_now() - t0);
    free(json);

    t0 = sh_perf_now();
    for (id = 0; id < (int)count; id++) {
        if ((one = slot_serialize_entity(NULL, id)) == NULL) continue;
        served++;
        if (strstr(one, AE_PROBE_VOLUME)) volumes++;
        sh_iface_text_free(one);
    }
    each_ms = ae_perf_msf(sh_perf_now() - t0);

    out("reading the current editor geometry:\n");
    out("  the whole map at once      %.1f ms  (%u bytes)\n", whole_ms, (unsigned)len);
    out("  every entity one at a time %.1f ms  (%d of %u answered)\n", each_ms, served, count);
    if (served > 0) {
        out("  one entity                 %.3f ms\n", each_ms / (double)served);
        out("  %d of those are marked navigation volumes; reading only those\n", volumes);
        out("  would cost about %.1f ms\n", each_ms / (double)served * (double)volumes);
    }
    {
        int read = 0;
        t0 = sh_perf_now();
        read = sh_nav_bake_refresh_volumes(NULL);
        out("  the volumes-only read %s: %s\n",
            read ? "answered" : "could not answer", sh_nav_bake_volumes_reason());
        if (read) out("  it took %.1f ms\n", ae_perf_msf(sh_perf_now() - t0));
    }
}

static volatile LONG g_nav_refresh_queued;
static int g_nav_refresh_registered;

/* The geometry the lines on screen were built from; published lines keep drawing on their own, so rebuilding
 * them unchanged shows nothing new. */
static unsigned long g_preview_built_revision = ~0UL;

static void ae_nav_preview_colour(float r, float g, float b, void *ctx)
{
    (void)ctx;
    sh_nav_preview_colour(r, g, b);
}

static void ae_nav_preview(const uint8_t *ed)
{
    typedef void *(*get_object_fn)(const void *);
    void *world; void **vt; int enabled=0;
    unsigned long revision;
    if (!sh_config_get_bool("navmesh.preview",&enabled,NULL) || !enabled) {
        sh_nav_preview_clear(); return;
    }
    world=NULL;
    __try {
        vt=*(void ***)ed;
        world=((get_object_fn)vt[0x128/8])(ed);
    } __except (EXCEPTION_EXECUTE_HANDLER) { world=NULL; }
    if (!world) { sh_nav_preview_clear(); return; }
    revision = sh_nav_bake_geometry_revision();
    if (revision == g_preview_built_revision && sh_nav_preview_published(world)) return;
    sh_nav_preview_begin(world);
    if (!sh_nav_bake_preview(sh_overrides_read_engine_resource,sh_nav_preview_add_line,
                             ae_nav_preview_colour,NULL))
        return;   /* the bake is still on the worker; leave what is drawn alone */
    sh_nav_preview_publish();
    g_preview_built_revision = revision;
}

/* Every undoable editor action ends in CommitEdit, so the map changes only when one has run. A box added since
 * the last complete read is betrayed by the entity table lengthening. */
static volatile LONG g_nav_edit_pending;
/* A property applied to a volume: the reflected flags (the navigation tick, Block Demons) are accessors, not
 * fields, so no fingerprint of the entity's memory is guaranteed to see one change. */
static volatile LONG g_nav_volume_property;

/* The volumes a property edit named, which are the only ones whose flags are
 * worth re-reading. More than this holds means re-read them all. */
#define NAV_DIRTY_MAX 64
static int  g_nav_dirty[NAV_DIRTY_MAX];
static int  g_nav_dirty_count;
static volatile LONG g_nav_dirty_all;
static LONGLONG g_nav_retry_at;    /* when the last read was attempted with no fingerprint */
/* The editor is not read while it is being edited. A change is noticed and
 * remembered; the read happens when the View menu asks for it. */
static int  g_nav_stale;
static volatile LONG g_nav_update_requested;
static volatile LONG g_nav_update_status;
/* A refused read is retried a few times on its own and then left alone; a map
 * that cannot be read would otherwise cost a stalled frame every second. */
#define NAV_READ_TRIES 5
static int  g_nav_read_tries;
/* An entity was deleted. The label is only a gate: it says a removal happened,
 * and the volume set then says whether it was one navigation was built from. */
static volatile LONG g_nav_delete_pending;

/* Which entity ids are blocking boxes, now and as of the last settled read; the difference names the boxes
 * that have just arrived, so unflagged boxes are not re-read on every placement. */
#define NAV_UID_MAX 65536
static unsigned char g_nav_now_bits[NAV_UID_MAX / 8];
static unsigned char g_nav_seen_bits[NAV_UID_MAX / 8];
static int g_nav_seen_valid;

static unsigned g_nav_shape_hash;   /* where the known boxes stood, at the last read */
static unsigned g_nav_tracked_hash; /* the identity of those boxes */
static unsigned g_nav_present_hash; /* which blocking boxes the editor held */
static int      g_nav_have_hash;
static void *g_nav_map_obj;        /* a different map object means a different map */
static void *g_nav_undo_cursor;
static int   g_nav_undo_count = -1;

/* What the editor has actually cost since this DLL loaded, for sh_navmesh
 * reads. An untouched map leaves every one of these at zero. */
static struct {
    unsigned reads, noticed;
    unsigned by_edit, by_undo, by_start;
    double   read_ms;
} g_nav_reads;

/* mode+0x1ac: 1 and 2 accept a new action; any other value is the editor
 * holding or manipulating something, which is the drag this poll sits out. */
#define ED_MODE_STATE_OFF    (ED_MODE_OBJ_OFF + 0x1ac)

static int g_nav_was_holding;

/* A Blocking Volume carries the affectsNavmesh typeinfo path on its type
 * record; no other entity does. `block` is the entity pointer plus 8. */
static int ae_block_is_volume(const uint8_t *block)
{
    void *decl = NULL;
    int navpath = 0;
    if (!block || !sh_read_ptr(block, &decl) || !decl) return 0;
    if (!ae_read_u32_safe((const uint8_t *)decl + DECL_NAV_PATH_OFF, &navpath)) return 0;
    return navpath != 0;
}

/* Which entity this block belongs to. The array is indexed by uniqueId, so the
 * slot that points at the block names it. */
static int ae_block_uid(const uint8_t *block)
{
    void *array = NULL, *slot = NULL;
    uint32_t count = 0, i;
    const void *want = (const void *)(block - ENT_VALID_OFF);
    if (!ae_entity_array(&array, &count)) return -1;
    for (i = 0; i < count; i++) {
        if (!sh_read_ptr((const uint8_t *)array + (size_t)i * 8, &slot)) continue;
        if (slot == want) return (int)i;
    }
    return -1;
}

static void ae_nav_mark_dirty(int uid)
{
    int i;
    if (uid < 0 || g_nav_dirty_count >= NAV_DIRTY_MAX) {
        InterlockedExchange(&g_nav_dirty_all, 1);
        return;
    }
    for (i = 0; i < g_nav_dirty_count; i++) if (g_nav_dirty[i] == uid) return;
    g_nav_dirty[g_nav_dirty_count++] = uid;
}

static unsigned ae_fold(unsigned h, const void *p, size_t n)
{
    const uint8_t *b = (const uint8_t *)p;
    size_t i;
    for (i = 0; i < n; i++) { h ^= b[i]; h *= 16777619u; }
    return h;
}

/* Where the editor's undo stack stands. Both values move on an edit, on an
 * undo and on a redo, which is every way the map changes. */
static int ae_undo_mark(const uint8_t *ed, void **cursor, int *count)
{
    void *stack = NULL;
    *cursor = NULL;
    *count = -1;
    if (!sh_read_ptr(ed + ED_UNDO_STACK_OFF, &stack) || !stack) return 0;
    if (!sh_read_ptr((const uint8_t *)stack + UNDO_CURSOR_OFF, cursor)) return 0;
    if (!ae_read_u32_safe((const uint8_t *)stack + UNDO_COUNT_OFF, count)) return 0;
    return 1;
}

/* The placed modules, whose origins every box coordinate is relative to. A dragged room moves its boxes without
 * touching their blocks, and the per-box refresh keeps its instance table, so a change here must reach the
 * complete read. */
static unsigned ae_fold_modules(unsigned h)
{
    const uint8_t *ed = ae_editor_session();
    void *map = NULL, *records = NULL;
    int count = 0;

    if (!ed || !sh_read_ptr(ed + ED_MAP_OBJ_OFF, &map) || !map) return h;
    if (!sh_read_ptr((const uint8_t *)map + MAP_MODULES_OFF, &records) || !records) return h;
    count = sh_nav_bake_instance_count();
    if (count < 0 || count > MAP_MODULE_MAX) return h;
    h = ae_fold(h, &count, sizeof count);
    __try {
        int i;
        for (i = 0; i < count; i++) {
            const uint8_t *rec = (const uint8_t *)records + (size_t)i * MAP_MODULE_STRIDE;
            h = ae_fold(h, rec + MOD_ORIGIN_OFF, 12);
            h = ae_fold(h, rec + MOD_ORIENT_OFF, 4);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { }
    return h;
}

/* Which volumes the editor holds right now. A copy, a paste and a duplicate
 * all arrive as a volume the navigation has never seen, and none of them
 * touches a volume it has, so this is what notices them. */
static int ae_nav_live_volume_set(unsigned *set)
{
    void *array = NULL, *slot = NULL;
    uint32_t count = 0, i;
    unsigned h = 2166136261u;

    if (!ae_entity_array(&array, &count)) return 0;
    memset(g_nav_now_bits, 0, sizeof g_nav_now_bits);
    for (i = 0; i < count; i++) {
        if (!sh_read_ptr((const uint8_t *)array + (size_t)i * 8, &slot) || !slot) continue;
        if (!ae_block_is_volume((const uint8_t *)slot + ENT_VALID_OFF)) continue;
        h = ae_fold(h, &i, sizeof i);
        if (i < NAV_UID_MAX) g_nav_now_bits[i >> 3] |= (unsigned char)(1u << (i & 7));
    }
    *set = h;
    return 1;
}

/* Take the boxes standing now as the set that has been accounted for. */
static void ae_nav_seen_commit(void)
{
    memcpy(g_nav_seen_bits, g_nav_now_bits, sizeof g_nav_seen_bits);
    g_nav_seen_valid = 1;
}

/* A blocking box that has only just appeared and carries a flag. Reads only
 * the boxes standing now that were not standing at the last settled read,
 * which is one box for a placement and none for anything else. */
static int ae_nav_arrived_flagged(void)
{
    unsigned b, i;
    if (!g_nav_seen_valid) return 1;
    for (b = 0; b < sizeof g_nav_now_bits; b++) {
        unsigned new_here = (unsigned)(g_nav_now_bits[b] & ~g_nav_seen_bits[b]);
        if (!new_here) continue;
        for (i = 0; i < 8; i++) {
            int uid;
            if (!(new_here & (1u << i))) continue;
            uid = (int)(b * 8 + i);
            if (sh_nav_bake_knows_volume(uid)) continue;
            if (sh_nav_bake_volume_flagged(uid)) return 1;
        }
    }
    return 0;
}

/* A box the navigation is built from that is no longer a blocking box in the
 * editor. The mirror of the arrival test, and the same cost: memory only.
 * Deleting anything else leaves this set untouched. */
static int ae_nav_known_volume_gone(void)
{
    static int uids[NAV_VOLUME_MAX];
    int n, k;
    n = sh_nav_bake_volume_uids(uids, NAV_VOLUME_MAX);
    for (k = 0; k < n; k++) {
        int uid = uids[k];
        if (uid < 0 || uid >= NAV_UID_MAX) return 1;
        if (!(g_nav_now_bits[uid >> 3] & (1u << (uid & 7)))) return 1;
    }
    return 0;
}

/* Did a property edit land anywhere the navigation cares about? A box it
 * already serves may have had a flag taken off; any other box matters only if
 * a flag has just gone on. Anything else touched no navigation. */
static int ae_nav_edit_matters(void)
{
    int i;
    if (InterlockedCompareExchange(&g_nav_dirty_all, 0, 0)) return 1;
    for (i = 0; i < g_nav_dirty_count; i++) {
        if (sh_nav_bake_knows_volume(g_nav_dirty[i])) return 1;
        if (sh_nav_bake_volume_flagged(g_nav_dirty[i])) return 1;
    }
    return 0;
}

/* Fingerprints over the volumes the navigation was built from. `shape` is where each box stands and how big it
 * is: a drag, turn or resize moves only this, and its geometry comes from memory. `tracked` is the identity of the
 * known boxes (slot, state bit, still a blocking volume) and `present` is which blocking boxes the editor holds,
 * so a delete, add or paste shows in one of them and the answer then comes from serializing the boxes. */
static int ae_nav_fingerprints(unsigned *shape, unsigned *tracked, unsigned *present)
{
    static int uids[NAV_VOLUME_MAX];
    const uint8_t *ed = ae_editor_session();
    void *array = NULL, *slot = NULL, *map = NULL, *states = NULL;
    uint32_t count = 0;
    unsigned hs = 2166136261u, ht = 2166136261u, hp = 0;
    int known, k;

    if (!ae_entity_array(&array, &count)) return 0;
    if (!ae_nav_live_volume_set(&hp)) return 0;
    /* A map with no blocking boxes has nothing to track, which is an answer,
     * not a failure. The loop runs no times and the fingerprints settle, so
     * editing such a map reads nothing at all. */
    known = sh_nav_bake_volume_uids(uids, NAV_VOLUME_MAX);
    if (known < 0) known = 0;
    hs = ae_fold_modules(hs);
    if (ed && sh_read_ptr(ed + ED_MAP_OBJ_OFF, &map) && map)
        sh_read_ptr((const uint8_t *)map + MAP_ENT_STATE_OFF, &states);
    for (k = 0; k < known; k++) {
        int uid = uids[k], is_volume = 0;
        const uint8_t *block;
        ht = ae_fold(ht, &uid, sizeof uid);
        slot = (uid >= 0) ? ae_entity_ptr(array, count, uid) : NULL;
        ht = ae_fold(ht, &slot, sizeof slot);
        /* This box's own bit, not the word around it: the word covers 64
         * entity ids, and a neighbour being deleted is not this box changing. */
        if (states && uid >= 0) {
            int bit = 0;
            __try {
                bit = (((const uint64_t *)states)[(unsigned)uid >> 6] >>
                       ((unsigned)uid & 63)) & 1;
            } __except (EXCEPTION_EXECUTE_HANDLER) { bit = 0; }
            ht = ae_fold(ht, &bit, sizeof bit);
        }
        if (!slot) continue;
        block = (const uint8_t *)slot + ENT_VALID_OFF;
        is_volume = ae_block_is_volume(block);
        ht = ae_fold(ht, &is_volume, sizeof is_volume);
        __try {
            hs = ae_fold(hs, block + ENT_NAV_FIELDS_OFF, ENT_NAV_FIELDS_LEN);
        } __except (EXCEPTION_EXECUTE_HANDLER) { }
    }
    *shape = hs;
    *tracked = ht;
    *present = hp;
    return 1;
}

/* Is the editor holding geometry? An unreadable state reads as settled, so a
 * bad read can never stop the refresh for good. */
static int ae_nav_holding(const uint8_t *ed)
{
    int mode_state = 1;
    if (!ae_read_u32_safe(ed + ED_MODE_STATE_OFF, &mode_state)) mode_state = 1;
    return mode_state != 1 && mode_state != 2;
}

static void ae_nav_update_poll(void)
{
    int ready;
    sh_nav_bake_summary sum;
    if (InterlockedCompareExchange(&g_nav_update_requested, 0, 0) ||
        sh_apply_engine_nav_update_status() != SH_NAV_UPDATE_BUILDING) return;
    __try {
        ready = sh_nav_bake_prepare(sh_overrides_read_engine_resource);
        if (!ready) return;
    } __except (EXCEPTION_EXECUTE_HANDLER) { ready = -1; }
    /* Only an unreadable map fails the update. A room that keeps its shipped
     * navigation, or a box left out, is a finished update that says so; the
     * toast and the View menu name the room and the reason. */
    if (ready < 0) {
        g_nav_stale = 1;
        InterlockedExchange(&g_nav_update_status, SH_NAV_UPDATE_FAILED);
        backend_log("NAV: requested update could not read the map");
        return;
    }
    sh_nav_bake_summary_get(&sum);
    InterlockedExchange(&g_nav_update_status, SH_NAV_UPDATE_READY);
    if (!sum.refused && !sum.partial && !sum.boxes_left_out) {
        backend_log("NAV: requested update complete; current navigation is ready for Play");
    } else {
        char line[320];
        _snprintf_s(line, sizeof line, _TRUNCATE,
                    "NAV: requested update complete -- %d of %d room(s) built (%d partly), "
                    "%d keep their shipped navigation, %d box(es) left out%s%s",
                    sum.built + sum.partial, sum.rooms, sum.partial, sum.refused,
                    sum.boxes_left_out, sum.first[0] ? "; " : "", sum.first);
        backend_log(line);
    }
}

static void ae_nav_refresh_cmd(void)
{
    int state = -1, mode = -1;
    const uint8_t *ed = ae_editor_session();
    __try {
        if (ed && ae_read_u32_safe(g_load_state_at, &state) && state == LOAD_STATE_RUNNING &&
            ae_read_u32_safe(ed + ED_ENTITY_MODE_OFF, &mode) &&
            ((mode >= 0 && mode <= 2) || mode == 11)) {
            unsigned shape = 0, tracked = 0, present = 0;
            int property = InterlockedExchange(&g_nav_volume_property, 0) != 0;
            int deleted = InterlockedExchange(&g_nav_delete_pending, 0) != 0;
            int read = ae_nav_fingerprints(&shape, &tracked, &present);
            int known = read && g_nav_have_hash;
            /* A blocking box has come or gone. Only one carrying a flag can
             * change the navigation, and that costs one read of that box. */
            int arrived = known && present != g_nav_present_hash;
            int arrived_flagged = arrived && ae_nav_arrived_flagged();
            int changed = !known ||
                          shape != g_nav_shape_hash ||
                          tracked != g_nav_tracked_hash ||
                          (property && ae_nav_edit_matters()) ||
                          (deleted && ae_nav_known_volume_gone()) ||
                          arrived_flagged;
            /* The first arrival after a prefab placement settles it either way. */
            int placed = arrived && InterlockedExchange(&g_nav_place_pending, 0) != 0 &&
                         GetTickCount64() - g_nav_place_tick < NAV_PLACE_WINDOW_MS;
            /* Asked for from the View menu, or owed because the map has only
             * just opened and has no picture yet. Asking by hand always tries
             * again, however many times the map has refused before. */
            int requested = InterlockedExchange(&g_nav_update_requested, 0) != 0;
            int update, automatic = 0;
            if (placed && arrived_flagged && !requested) {
                g_nav_place_owed = 1;
                g_nav_place_tries = 0;
                backend_log("NAV: a placed prefab brought in AI Navigation boxes; updating the navmesh");
            }
            if (requested) g_nav_place_owed = 0;
            else if (g_nav_place_owed) {
                requested = automatic = 1;
                g_nav_retry_at = sh_perf_now();
                InterlockedExchange(&g_nav_update_status, SH_NAV_UPDATE_REQUESTED);
            }
            if (requested) g_nav_read_tries = 0;
            update = requested ||
                     (!g_nav_have_hash && g_nav_read_tries < NAV_READ_TRIES);

            InterlockedExchange(&g_nav_dirty_all, 0);
            g_nav_dirty_count = 0;

            /* Boxes came or went and none of them served navigation. Take the
             * new set as the baseline so it is not asked about again. */
            if (arrived && !changed) { g_nav_present_hash = present; ae_nav_seen_commit(); }

            if (changed && !update) {
                g_nav_stale = 1;
                g_nav_reads.noticed++;
            }
            if (update) {
                LONGLONG started = sh_perf_now();
                g_nav_reads.reads++;
                /* Asked for by hand: bake what can be measured now. After a
                 * placement, wait for the pasted boxes to be measured, and
                 * bake what can be measured only on the last try. */
                if (automatic && g_nav_place_tries + 1 < NAV_READ_TRIES) sh_nav_bake_refresh_live();
                else if (requested) sh_nav_bake_refresh_live_partial();
                else sh_nav_bake_refresh_live();
                g_nav_reads.read_ms += ae_perf_msf(sh_perf_now() - started);
                /* A refused read leaves no map behind. Fingerprinting that
                 * would record an empty one, and an empty map and a map that
                 * could not be read are not the same answer. */
                if (sh_nav_bake_has_map() &&
                    ae_nav_fingerprints(&shape, &tracked, &present)) {
                    g_nav_shape_hash = shape;
                    g_nav_tracked_hash = tracked;
                    g_nav_present_hash = present;
                    ae_nav_seen_commit();
                    g_nav_have_hash = 1;
                    g_nav_stale = 0;
                    g_nav_read_tries = 0;
                } else {
                    g_nav_read_tries++;
                    g_nav_stale = 1;
                }
                g_preview_built_revision = ~0UL;
                if (automatic && (!g_nav_stale || ++g_nav_place_tries >= NAV_READ_TRIES))
                    g_nav_place_owed = 0;
                if (requested) InterlockedExchange(&g_nav_update_status,
                    g_nav_have_hash && !g_nav_stale ? SH_NAV_UPDATE_BUILDING
                    : g_nav_place_owed ? SH_NAV_UPDATE_REQUESTED : SH_NAV_UPDATE_FAILED);
            }
            ae_nav_update_poll();
            SH_PERF_BEGIN(tp);
            if (mode == 2) ae_nav_preview(ed);
            else sh_nav_preview_clear();
            SH_PERF_END(SH_PERF_NAV_PREVIEW, tp);

            g_nav_was_holding = ae_nav_holding(ed);
        } else {
            /* Nothing can be read here, so a View menu request ends unanswered. */
            g_nav_place_owed = 0;
            InterlockedExchange(&g_nav_update_requested, 0);
            InterlockedExchange(&g_nav_update_status, SH_NAV_UPDATE_FAILED);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        sh_nav_preview_clear();
        backend_log("NAV: editor snapshot refresh faulted");
        g_nav_place_owed = 0;
        InterlockedExchange(&g_nav_update_requested, 0);
        InterlockedExchange(&g_nav_update_status, SH_NAV_UPDATE_FAILED);
    }
    InterlockedExchange(&g_nav_refresh_queued, 0);
}

/* CommitEdit(editor, label). Sixteen bytes of whole, position-independent
 * prologue: push, sub, mov, mov. */
#define AE_COMMIT_EDIT_STOLEN 16

typedef void (*ae_commit_edit_fn)(void *editor, void *label);
static ae_commit_edit_fn g_commit_edit_tramp;

static void ae_commit_edit_detour(void *editor, void *label)
{
    char what[32];
    InterlockedExchange(&g_nav_edit_pending, 1);
    if (ae_read_idstr(label, what, sizeof what) &&
        !strncmp(what, "Delete Entit", 12))
        InterlockedExchange(&g_nav_delete_pending, 1);
    sh_apply_engine_note_edit();
    if (g_commit_edit_tramp) g_commit_edit_tramp(editor, label);
}

/* GridApplyEntityTree(entity, tree). Eighteen bytes of whole,
 * position-independent prologue: two stores, a push, a sub and a move. */
#define AE_APPLY_TREE_STOLEN 18

typedef void (*ae_apply_tree_fn)(void *entity, void *tree);
static ae_apply_tree_fn g_apply_tree_tramp;

static int ae_text_extract_rm_field(const char *text, int len, const char *field, char *out, size_t out_cap);

#ifndef SH_APPLY_ENGINE_TESTING
/* Stock has three functional materials and 213 hotspot dressings.
 * Editor contributions extend that list. An unlisted
 * customMaterial on idVolume_Blocking fails the native inspector's lookup on Populate
 * (defaulting to index 0, entitybase_transparent) and would be clobbered on ObjectPropertiesApply
 * when FUN_14122aee0 sets se+0x160 |= 0x800 before GridApplyEntityTree. */
static int ae_is_listed_blocking_vol_material(const char *m)
{
    if (!m || !m[0]) return 1;
    if (_stricmp(m, "material/snapmap/entitybase_transparent") == 0 ||
        _stricmp(m, "material/snapmap/dynamic_block_solid") == 0 ||
        _stricmp(m, "material/snapmap/dynamic_block_textured") == 0)
        return 1;
    return _strnicmp(m, "textures/snapmaps/hotspots/", 27) == 0 || sh_modserve_blocking_material_listed(m);
}

static void ae_preserve_unlisted_blocking_vol_material(void *entity)
{
    const uint8_t *s = (const uint8_t *)entity;
    void *defsub = NULL, *cur_mat = NULL;
    const char *cls = NULL, *cur_mat_name = NULL, *text = NULL;
    uint32_t dirty_flags = 0;
    int tlen = 0;
    char old_mat[512];

    if (!s || ae_on_main_thread() != 1) return;
    __try {
        dirty_flags = *(const uint32_t *)(s + 0x160);
        if ((dirty_flags & 0x800u) == 0) return;
        defsub = *(void * const *)(s + ENT_CLONE_DEFSUB_OFF);
        if (!defsub) return;
        cls = *(const char * const *)((const uint8_t *)defsub + DEFSUB_CLASS_OFF);
        if (!cls || strcmp(cls, "idVolume_Blocking") != 0) return;
        cur_mat = *(void * const *)(s + 0x1e0);
        if (!cur_mat) return;
        cur_mat_name = *(const char * const *)((const uint8_t *)cur_mat + 8);
        if (!cur_mat_name || _stricmp(cur_mat_name, "material/snapmap/entitybase_transparent") != 0)
            return;
        tlen = *(const int *)((const uint8_t *)defsub + 0x138);
        text = *(const char * const *)((const uint8_t *)defsub + 0x140);
        if (!text || tlen <= 0 || tlen >= AE_DECL_TEXT_CAP) return;
        if (ae_text_extract_rm_field(text, tlen, "customMaterial", old_mat, sizeof old_mat) &&
            old_mat[0] && !ae_is_listed_blocking_vol_material(old_mat)) {
            void *keep = sh_modserve_engine_decl("material", old_mat);
            if (keep) *(void **)((uint8_t *)entity + 0x1e0) = keep;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
#endif

static void ae_apply_tree_detour(void *entity, void *tree)
{
#ifndef SH_APPLY_ENGINE_TESTING
    sh_entity_props_before_tree(entity, tree);
    ae_preserve_unlisted_blocking_vol_material(entity);
#endif
    if (ae_block_is_volume((const uint8_t *)entity)) {
        ae_nav_mark_dirty(ae_block_uid((const uint8_t *)entity));
        InterlockedExchange(&g_nav_volume_property, 1);
    }
    sh_apply_engine_note_edit();
    if (g_apply_tree_tramp) g_apply_tree_tramp(entity, tree);
}

int sh_apply_engine_edit_revision(unsigned long *revision)
{
    *revision = (unsigned long)InterlockedCompareExchange(&g_edit_revision, 0, 0);
    return g_commit_edit_tramp && g_apply_tree_tramp;
}

/* PrefabGrabFrame(editor, body, frame, grabDistance): VK 0x1412164d0 / GL 0x141215920; the stolen 19 bytes are
 * five pushes, an LEA and a SUB. The prefab guard acts only on the thread that armed it in
 * slot_serialize_selection; native Ctrl+C copy and the selection-grab caller keep the engine's frame, except
 * for an entity whose box is a model's (ae_grab_model_box_frame). */
#define AE_GRAB_FRAME_STOLEN   19
#define ED_VIEW_ORIGIN_OFF     0x170        /* editor+0x170: view origin the helper clips from */
#define ED_VIEW_ANGLES_OFF     0x17c        /* editor+0x17c: pitch, yaw (+0x180, cameraYaw), roll */
#define BODY_ORIGIN_OFF        0x288
#define BODY_AXIS_OFF          0x294
#define BODY_BOUNDS_OFF        0x2c4        /* six floats: min xyz, max xyz */
#define BODY_SIZE_X_OFF        0x400        /* centred-box sizes when decl+0x3ce & 8 */
#define BODY_SIZE_Y_OFF        0x404
#define BODY_SIZE_Z_OFF        0x434
#define DECL_CENTRED_BOX_OFF   0x3ce
#define DECL_CENTRED_BOX_BIT   0x08

typedef void (*ae_grab_frame_fn)(void *editor, void *body, float *frame, float *distance);
static ae_grab_frame_fn g_grab_frame_tramp;
static volatile DWORD g_grab_armed_thread;
static sh_prefab_grab_result g_grab_result;

static int ae_grab_read_box(const uint8_t *body, sh_prefab_grab_box *box)
{
    __try {
        const uint8_t *decl = *(const uint8_t *const *)body;
        memcpy(box->origin, body + BODY_ORIGIN_OFF, sizeof box->origin);
        memcpy(box->axis, body + BODY_AXIS_OFF, sizeof box->axis);
        if (decl && (decl[DECL_CENTRED_BOX_OFF] & DECL_CENTRED_BOX_BIT)) {
            float size[3];
            size[0] = *(const float *)(body + BODY_SIZE_X_OFF);
            size[1] = *(const float *)(body + BODY_SIZE_Y_OFF);
            size[2] = *(const float *)(body + BODY_SIZE_Z_OFF);
            sh_prefab_grab_centred_box(size, box->bmin, box->bmax);
        } else {
            memcpy(box->bmin, body + BODY_BOUNDS_OFF, sizeof box->bmin);
            memcpy(box->bmax, body + BODY_BOUNDS_OFF + 12, sizeof box->bmax);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    return 1;
}

static const char *ae_entity_bounds_model(const uint8_t *s, char *own_model, size_t own_cap,
                                          char *res_model, size_t res_cap);

/* An entity whose box is a model's is carried by the point of the view line level with its origin, in place
 * of the middle of the line's chord through the box (entity_bounds.h). Entities with a box the engine made
 * keep the helper's frame. By the time the grab asks, the engine has put the held entity in world space
 * (origin and axis), the space of the view. */
static void ae_grab_model_box_frame(void *editor, void *body, float *frame, float *distance)
{
    sh_prefab_grab_box box;
    float view[3], angles[3], forward[3], native_point[3], native_distance;
    char own_model[512], res_model[512], line[400];
    const char *model;
    int kind;

    if (!editor || !body) return;
    __try {
        model = ae_entity_bounds_model((const uint8_t *)body, own_model, sizeof own_model,
                                       res_model, sizeof res_model);
        if (!model) return;
        if (!ae_grab_read_box((const uint8_t *)body, &box)) return;
        memcpy(view, (const uint8_t *)editor + ED_VIEW_ORIGIN_OFF, sizeof view);
        memcpy(angles, (const uint8_t *)editor + ED_VIEW_ANGLES_OFF, sizeof angles);
        sh_prefab_grab_forward(angles, forward);
        memcpy(native_point, frame, sizeof native_point);
        native_distance = *distance;
        kind = sh_entity_bounds_grab_frame(box.origin, box.axis, box.bmin, box.bmax, view, forward,
                                           frame, distance);
        if (!kind) return;
        _snprintf_s(line, sizeof line, _TRUNCATE,
            "GRAB: %s is held %s at (%g %g %g), distance %g (the middle of its box on the view line was "
            "(%g %g %g), distance %g)",
            model, kind == SH_EB_GRAB_LEVEL ? "level with its origin" : "by its origin",
            (double)frame[0], (double)frame[1], (double)frame[2], (double)*distance,
            (double)native_point[0], (double)native_point[1], (double)native_point[2], (double)native_distance);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    backend_log(line);
}

static void ae_grab_frame_detour(void *editor, void *body, float *frame, float *distance)
{
    sh_prefab_grab_box box;
    sh_prefab_grab_result r;
    float view[3] = { NAN, NAN, NAN }, angles[3] = { NAN, NAN, NAN }, forward[3];
    int have_box;
    char line[400];

    if (g_grab_frame_tramp) g_grab_frame_tramp(editor, body, frame, distance);
    if (!g_grab_frame_tramp || !frame || !distance) return;
    if (g_grab_armed_thread != GetCurrentThreadId()) {
        ae_grab_model_box_frame(editor, body, frame, distance);
        return;
    }
    __try {
        memcpy(view, (const uint8_t *)editor + ED_VIEW_ORIGIN_OFF, sizeof view);
        memcpy(angles, (const uint8_t *)editor + ED_VIEW_ANGLES_OFF, sizeof angles);
    } __except (EXCEPTION_EXECUTE_HANDLER) { view[0] = NAN; }
    sh_prefab_grab_forward(angles, forward);
    have_box = body && ae_grab_read_box((const uint8_t *)body, &box);
    __try {
        sh_prefab_grab_guard(view, forward, have_box ? &box : NULL, frame, distance, &r);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        memset(&r, 0, sizeof r);
        r.status = SH_PREFAB_GRAB_REFUSED;
    }
    g_grab_result = r;
    if (r.status == SH_PREFAB_GRAB_OK) return;
    _snprintf_s(line, sizeof line, _TRUNCATE,
        "PREFAB: grab frame %s -- native grabDistance=%g point=(%g %g %g) outside hovered box by %g; "
        "%s grabDistance=%g point=(%g %g %g)",
        r.status == SH_PREFAB_GRAB_CORRECTED ? "corrected" : "refused",
        (double)r.native_distance, (double)r.native_point[0], (double)r.native_point[1],
        (double)r.native_point[2], (double)r.outside,
        r.status == SH_PREFAB_GRAB_CORRECTED ? "now" : "no finite frame; kept",
        (double)r.distance, (double)r.point[0], (double)r.point[1], (double)r.point[2]);
    backend_log(line);
}

int sh_apply_engine_prefab_grab_status(sh_prefab_grab_result *out)
{
    if (out) *out = g_grab_result;
    return g_grab_result.status;
}

void sh_apply_engine_nav_decl_rewritten(int id)
{
    ae_nav_mark_dirty(id);
    InterlockedExchange(&g_nav_volume_property, 1);
    InterlockedExchange(&g_nav_edit_pending, 1);
}

/* GridEntityBounds(se, tree): VK 0x119ff40 / GL 0x119f170; 15-byte safe prologue.
 * Runs at the end of GridRefreshEntityFromDef (on live Apply/Save, Place in map, and map reload).
 * Extends native editor visual refresh so that:
 *   1. A renderModelInfo.model in the entity's own declaration is the model the editor draws, over the
 *      row's editor model (sedef+0x1e0).
 *   2. The selection box (se+0x2c4) follows the drawn model where entity_bounds.h says the engine had no
 *      authored box for it; a row's renderInfo.size and an entity's clipModelInfo.size otherwise stand.
 *   3. An explicit renderModelInfo.customMaterial override in defsub applies to any entity class
 *      (not only idVolume_Blocking) so Custom Material and Virtual Mapping show live in the 3D view. */
#define AE_ENTITY_BOUNDS_STOLEN   15
#define AE_SE_MODEL_OFF           0x1a0
#define AE_SE_MODEL_LEN_OFF       0x1a8
#define AE_SE_MODEL_PTR_OFF       0x1b0
#define AE_SE_CUSTOM_MAT_OFF      0x1e0
#define AE_SE_SCALE_OFF           0x1e8
#define AE_SE_CLIP_SIZE_OFF       0x2b8       /* clipModelInfo.size, read only for a row without a size */
#define AE_SE_COLLISION_OFF       0x328       /* the row's loaded collision model, a bounds source */
#define AE_SEDEF_ROW_MODEL_LEN_OFF 0x1e8      /* renderInfo.renderModelName length */
#define AE_SEDEF_WORLD_OFF_OFF    0x230
#define AE_SEDEF_ALT_MODEL_LEN_OFF 0x248      /* renderInfo.alternateRenderModelPath length */
#define AE_SEDEF_ROW_SIZE_OFF     0x274       /* renderInfo.size */
#define AE_SEDEF_MODEL_SCALE_OFF  0x28c
#define AE_DEFSUB_OWN_PTR_OFF     0x38
#define AE_DEFSUB_OWN_LEN_OFF     0x40
#define AE_DEFSUB_OWN_BODY_OFF    0x100
#define AE_DEFSUB_TEXT_LEN_OFF    0x138
#define AE_DEFSUB_TEXT_PTR_OFF    0x140
#define AE_MODEL_BOUNDS_OFF       0x48
#define AE_PRT_DECL_BOUNDS_OFF    0x98
#define AE_MD6_DECL_BOUNDS_OFF    0xa0
#define AE_BOUNDS_MGR_LOAD_OFF    0x1b7
#define AE_MAP_DIRTY_BITS_OFF     0x6d0
#define AE_ED_RENDER_WORLD_OFF    0x170
#define AE_SRW_SLOTS_PTR_OFF      0x60
#define AE_SRW_SLOTS_NUM_OFF      0x68
#define AE_SRW_SLOT_STRIDE        0x180
#define AE_SRW_SLOT_RM_OFF        0x70
#define AE_RM_CUSTOM_MAT_OFF      0x118

static int ae_is_ident(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

/* Extract a top-level field value from any renderModelInfo { ... } block in decl text
 * (supporting both unquoted and quoted type-annotated keys). Skips comments and nested
 * blocks. Returns 1 when found (writing a NUL-terminated value into out), 0 when absent. */
static int ae_text_extract_rm_field(const char *text, int len, const char *field, char *out, size_t out_cap)
{
    int i, flen;
    if (out && out_cap) out[0] = '\0';
    if (!text || len <= 0 || !field || !field[0]) return 0;
    flen = (int)strlen(field);
    for (i = 0; i < len; i++) {
        int rm_end = -1;
        if (text[i] == '/' && i + 1 < len && text[i + 1] == '/') {
            while (i < len && text[i] != '\n') i++;
            continue;
        }
        if (text[i] == '/' && i + 1 < len && text[i + 1] == '*') {
            i += 2;
            while (i + 1 < len && !(text[i] == '*' && text[i + 1] == '/')) i++;
            if (i + 1 < len) i++;
            continue;
        }
        if (text[i] == '"') {
            if (i + 16 < len && memcmp(text + i + 1, "renderModelInfo\"", 16) == 0) {
                rm_end = i + 17;
            } else {
                int esc = 0;
                for (i++; i < len; i++) {
                    if (esc) esc = 0;
                    else if (text[i] == '\\') esc = 1;
                    else if (text[i] == '"') break;
                }
                continue;
            }
        } else if (i + 15 <= len && memcmp(text + i, "renderModelInfo", 15) == 0 &&
                   (i == 0 || !ae_is_ident(text[i - 1])) &&
                   (i + 15 >= len || !ae_is_ident(text[i + 15]))) {
            rm_end = i + 15;
        }
        if (rm_end > 0) {
            int j = rm_end;
            int depth = 1, in_str = 0, esc = 0;
            while (j < len && (text[j] == ' ' || text[j] == '\t' || text[j] == '\r' || text[j] == '\n' ||
                               text[j] == '=' || text[j] == '!')) j++;
            if (j >= len || text[j] != '{') continue;
            for (j++; j < len && depth > 0; j++) {
                char c = text[j];
                int key_end = -1;
                if (in_str) {
                    if (esc) esc = 0;
                    else if (c == '\\') esc = 1;
                    else if (c == '"') in_str = 0;
                    continue;
                }
                if (c == '/' && j + 1 < len && text[j + 1] == '/') {
                    while (j < len && text[j] != '\n') j++;
                    continue;
                }
                if (c == '/' && j + 1 < len && text[j + 1] == '*') {
                    j += 2;
                    while (j + 1 < len && !(text[j] == '*' && text[j + 1] == '/')) j++;
                    if (j + 1 < len) j++;
                    continue;
                }
                if (c == '"') {
                    if (depth == 1 && j + 1 + flen < len &&
                        memcmp(text + j + 1, field, (size_t)flen) == 0 &&
                        text[j + 1 + flen] == '"') {
                        int probe = j + 2 + flen;
                        while (probe < len && (text[probe] == ' ' || text[probe] == '\t')) probe++;
                        if (probe < len && text[probe] == '=') key_end = j + 2 + flen;
                    }
                    if (key_end < 0) { in_str = 1; continue; }
                } else if (c == '{') {
                    depth++;
                    continue;
                } else if (c == '}') {
                    depth--;
                    continue;
                } else if (depth == 1 && j + flen <= len &&
                           memcmp(text + j, field, (size_t)flen) == 0 &&
                           (j == 0 || !ae_is_ident(text[j - 1])) &&
                           (j + flen >= len || !ae_is_ident(text[j + flen]))) {
                    key_end = j + flen;
                }
                if (key_end > 0) {
                    int k = key_end;
                    while (k < len && (text[k] == ' ' || text[k] == '\t')) k++;
                    if (k >= len || text[k] != '=') continue;
                    k++;
                    while (k < len && (text[k] == ' ' || text[k] == '\t')) k++;
                    if (k >= len) return 0;
                    if (text[k] == '"') {
                        size_t o = 0;
                        int vesc = 0;
                        for (k++; k < len; k++) {
                            char vc = text[k];
                            if (vesc) {
                                if (out && o + 1 < out_cap) out[o++] = vc;
                                vesc = 0;
                            } else if (vc == '\\') {
                                vesc = 1;
                            } else if (vc == '"') {
                                break;
                            } else {
                                if (out && o + 1 < out_cap) out[o++] = vc;
                            }
                        }
                        if (out && out_cap) out[o] = '\0';
                        return 1;
                    } else {
                        size_t o = 0;
                        while (k < len && text[k] != ';' && text[k] != '}' &&
                               text[k] != '\r' && text[k] != '\n' &&
                               text[k] != ' ' && text[k] != '\t') {
                            if (out && o + 1 < out_cap) out[o++] = text[k];
                            k++;
                        }
                        if (out && out_cap) out[o] = '\0';
                        return 1;
                    }
                }
            }
            i = j > i ? j - 1 : i;
        }
    }
    return 0;
}

/* The object pick (entity_bounds.h): void *(map, out {instance, entity}, world, start, end, point, normal),
 * VK 0x1411f60e0 / GL 0x1411f5300; the stolen 14 bytes are a MOV RAX,RSP and seven pushes. It walks
 * each placed module instance's entity list with the line in that instance's frame, then the list of entities
 * no instance owns with the line in the world's. */
#define AE_OBJECT_PICK_STOLEN  14
#define MAP_LIST_IDS_OFF       0x708        /* int *: entity ids, list after list */
#define MAP_LIST_STARTS_OFF    0x720        /* int *: where each list starts in the ids */
#define MAP_LIST_COUNT_OFF     0x728        /* int: starts held; the last list is the unowned entities' */
#define MAP_MODULE_COUNT_OFF   0x758
#define MODULE_RECORD_SIZE     0x98
#define MODULE_DECL_OFF        0x00         /* a pointer to the module's loaded declaration pointer */
#define MODULE_ORIGIN_OFF      0x0c
#define MODULE_ORIENT_OFF      0x18
#define MODULE_PLACED_OFF      0x30
#define AE_PICK_HANDLES        64

typedef void *(*ae_object_pick_fn)(void *map, void *out, void *world, const float *start, const float *end,
                                   float *point, float *normal);
static ae_object_pick_fn g_object_pick_tramp;

typedef struct ae_pick_handle {
    uint8_t *se;
    float    model[6];
} ae_pick_handle;

/* Whether the entity's box is a model's (entity_bounds.h's rule, read from its declaration), remembered per
 * entity block for as long as the block holds the same row, declaration text and box. Only the few entities
 * the geometry has already singled out are asked, and only the thread that runs the pick asks. */
#define AE_PICK_VERDICTS 256u        /* a power of two */
typedef struct ae_pick_verdict {
    const uint8_t *se;
    const void    *row, *defsub, *own;
    int            own_len;
    float          box[6];
    int            model_box;
} ae_pick_verdict;
static ae_pick_verdict g_pick_verdicts[AE_PICK_VERDICTS];

static int ae_pick_model_box(const uint8_t *se, const float box[6])
{
    ae_pick_verdict *v = &g_pick_verdicts[((uintptr_t)se >> 4) & (AE_PICK_VERDICTS - 1u)];
    const void *row = *(const void *const *)se;
    const uint8_t *defsub = *(const uint8_t *const *)(se + ENT_CLONE_DEFSUB_OFF);
    const void *own = defsub ? *(const void *const *)(defsub + AE_DEFSUB_OWN_PTR_OFF) : NULL;
    int own_len = defsub ? *(const int *)(defsub + AE_DEFSUB_OWN_LEN_OFF) : 0;
    char own_model[512], res_model[512];

    if (v->se == se && v->row == row && v->defsub == defsub && v->own == own && v->own_len == own_len &&
        memcmp(v->box, box, sizeof v->box) == 0)
        return v->model_box;
    v->se = se;
    v->row = row;
    v->defsub = defsub;
    v->own = own;
    v->own_len = own_len;
    memcpy(v->box, box, sizeof v->box);
    v->model_box = ae_entity_bounds_model(se, own_model, sizeof own_model, res_model, sizeof res_model) != NULL;
    return v->model_box;
}

/* Gives the entity the handle box for this pick when the rule asks for it. */
static void ae_pick_offer_handle(uint8_t *ent, const float start[3], float reach, ae_pick_handle *held, int *n)
{
    uint8_t *se = ent + ENT_VALID_OFF;
    const uint8_t *row = *(const uint8_t *const *)se;
    const float *origin = (const float *)(se + BODY_ORIGIN_OFF), *axis = (const float *)(se + BODY_AXIS_OFF);
    float box[6], handle[6];

    if (*n >= AE_PICK_HANDLES || !row || (row[DECL_CENTRED_BOX_OFF] & DECL_CENTRED_BOX_BIT)) return;
    memcpy(box, se + BODY_BOUNDS_OFF, sizeof box);
    if (sh_entity_bounds_pick_reaches(origin, axis, box, start, reach)) return;
    sh_entity_bounds_handle_box(handle);
    if (!sh_entity_bounds_pick_reaches(origin, axis, handle, start, reach)) return;
    if (!ae_pick_model_box(se, box)) return;
    held[*n].se = se;
    memcpy(held[*n].model, box, sizeof box);
    (*n)++;
    memcpy(se + BODY_BOUNDS_OFF, handle, sizeof handle);
}

static void ae_pick_offer_list(uint8_t *const *ents, unsigned ent_count, const int *ids, int from, int to,
                               const float start[3], float reach, ae_pick_handle *held, int *n)
{
    int k;
    if (from < 0 || to < from) return;
    for (k = from; k < to && *n < AE_PICK_HANDLES; k++) {
        int id = ids[k];
        if (id >= 0 && (unsigned)id < ent_count && ents[id])
            ae_pick_offer_handle(ents[id], start, reach, held, n);
    }
}

/* Puts the handle box on every entity the rule names for a pick along start..end; `n` counts them as they are
 * handed out, so the caller puts every model box back even when a read here faults part-way. */
static void ae_pick_offer_handles(const uint8_t *map, const float *start, const float *end, ae_pick_handle *held,
                                  int *n)
{
    if (!map || !start || !end) return;
    __try {
        uint8_t *const *ents = *(uint8_t *const *const *)(map + ARR_ENT_ARRAY_OFF);
        unsigned ent_count = *(const unsigned *)(map + ARR_ENT_COUNT_OFF);
        const int *ids = *(const int *const *)(map + MAP_LIST_IDS_OFF);
        const int *starts = *(const int *const *)(map + MAP_LIST_STARTS_OFF);
        int lists = *(const int *)(map + MAP_LIST_COUNT_OFF);
        const uint8_t *modules = *(const uint8_t *const *)(map + MAP_MODULES_OFF);
        int module_count = *(const int *)(map + MAP_MODULE_COUNT_OFF);
        float reach = sqrtf((end[0] - start[0]) * (end[0] - start[0]) + (end[1] - start[1]) * (end[1] - start[1]) +
                            (end[2] - start[2]) * (end[2] - start[2]));
        int i;

        if (!ents || !ids || !starts || lists < 2 || ent_count > (1u << 20)) return;
        for (i = 0; modules && i < module_count && i < lists - 2; i++) {
            const uint8_t *m = modules + (size_t)i * MODULE_RECORD_SIZE;
            const void *const *decl = *(const void *const *const *)(m + MODULE_DECL_OFF);
            float local[3];
            if (!decl || !*decl || !m[MODULE_PLACED_OFF]) continue;
            if (!sh_entity_bounds_instance_local((const float *)(m + MODULE_ORIGIN_OFF),
                                                 *(const int *)(m + MODULE_ORIENT_OFF), start, local))
                continue;
            ae_pick_offer_list(ents, ent_count, ids, starts[i], starts[i + 1], local, reach, held, n);
        }
        ae_pick_offer_list(ents, ent_count, ids, starts[lists - 2], starts[lists - 1], start, reach, held, n);
    } __except (EXCEPTION_EXECUTE_HANDLER) { /* what was handed out is still put back by the caller */ }
}

static void *ae_object_pick_detour(void *map, void *out, void *world, const float *start, const float *end,
                                   float *point, float *normal)
{
    static volatile LONG s_logged;
    ae_pick_handle held[AE_PICK_HANDLES];
    void *ret;
    int n = 0;

    ae_pick_offer_handles((const uint8_t *)map, start, end, held, &n);
    __try {
        ret = g_object_pick_tramp(map, out, world, start, end, point, normal);
    } __finally {
        int i;
        for (i = 0; i < n; i++) memcpy(held[i].se + BODY_BOUNDS_OFF, held[i].model, sizeof held[i].model);
    }
    if (n && InterlockedExchange(&s_logged, 1) == 0)
        backend_log("PICK: an entity whose model box this view cannot pick is picked by the engine's box at "
                    "its origin (logged once)");
    return ret;
}

static int ae_raw_bounds_valid(const float b[6])
{
    if (!_finite(b[0]) || !_finite(b[1]) || !_finite(b[2]) ||
        !_finite(b[3]) || !_finite(b[4]) || !_finite(b[5]))
        return 0;
    if (b[0] > b[3] || b[1] > b[4] || b[2] > b[5])
        return 0;
    return (b[3] - b[0]) > 0.01f || (b[4] - b[1]) > 0.01f || (b[5] - b[2]) > 0.01f;
}

/* The model whose bounds are the entity's box (entity_bounds.h), or NULL when the engine's box stands.
 * `own_model` receives the renderModelInfo.model of the entity's own declaration and `res_model` the resolved
 * declaration's, each empty when absent. Faults are the caller's to catch. */
static const char *ae_entity_bounds_model(const uint8_t *s, char *own_model, size_t own_cap,
                                          char *res_model, size_t res_cap)
{
    const uint8_t *sedef, *defsub = NULL;
    const char *res_text = NULL, *own_base = NULL;
    int res_len = 0, own_total = 0, own_boff = 0, row_names_model = 0;
    sh_eb_facts facts;

    own_model[0] = '\0';
    res_model[0] = '\0';
    if (!sh_read_ptr(s + ENT_CLONE_DEFSUB_OFF, (void **)&defsub) || !defsub) return NULL;
    if (sh_read_ptr(defsub + AE_DEFSUB_OWN_PTR_OFF, (void **)&own_base) && own_base &&
        ae_read_u32_safe(defsub + AE_DEFSUB_OWN_LEN_OFF, &own_total) &&
        ae_read_u32_safe(defsub + AE_DEFSUB_OWN_BODY_OFF, &own_boff) &&
        own_boff >= 0 && own_total > own_boff && own_total < AE_DECL_TEXT_CAP)
        (void)ae_text_extract_rm_field(own_base + own_boff, own_total - own_boff, "model", own_model, own_cap);
    if (ae_read_u32_safe(defsub + AE_DEFSUB_TEXT_LEN_OFF, &res_len) && res_len > 0 && res_len < AE_DECL_TEXT_CAP &&
        sh_read_ptr(defsub + AE_DEFSUB_TEXT_PTR_OFF, (void **)&res_text) && res_text)
        (void)ae_text_extract_rm_field(res_text, res_len, "model", res_model, res_cap);

    memset(&facts, 0, sizeof facts);
    facts.own_model = own_model[0] && _stricmp(own_model, "_empty") != 0;
    memcpy(facts.clip_size, s + AE_SE_CLIP_SIZE_OFF, sizeof facts.clip_size);
    facts.collision_bounds = *(void * const *)(s + AE_SE_COLLISION_OFF) != NULL;
    sedef = *(const uint8_t * const *)s;
    if (sedef) {
        memcpy(facts.row_size, sedef + AE_SEDEF_ROW_SIZE_OFF, sizeof facts.row_size);
        row_names_model = *(const int *)(sedef + AE_SEDEF_ROW_MODEL_LEN_OFF) != 0 ||
                          *(const int *)(sedef + AE_SEDEF_ALT_MODEL_LEN_OFF) != 0;
    }
    if (sh_entity_bounds_source(&facts) != SH_EB_MODEL) return NULL;
    return sh_entity_bounds_model(own_model, row_names_model, *(const char * const *)(s + AE_SE_MODEL_PTR_OFF),
                                  res_model);
}

static void ae_entity_bounds_detour(void *se, void *tree)
{
    const uint8_t *s = (const uint8_t *)se;
    void *defsub = NULL;
    const char *res_text = NULL, *mname = NULL;
    int res_len = 0;
    char own_model[512], res_model[512];
#ifndef SH_APPLY_ENGINE_TESTING
    char matname[512];
#endif
    float b[6];
    if (g_entity_bounds_tramp) g_entity_bounds_tramp(se, tree);
    if (!s) return;
    if (!sh_read_ptr(s + ENT_CLONE_DEFSUB_OFF, &defsub) || !defsub) return;
    if (!ae_read_u32_safe((const uint8_t *)defsub + AE_DEFSUB_TEXT_LEN_OFF, &res_len) ||
        res_len <= 0 || res_len >= AE_DECL_TEXT_CAP) return;
    if (!sh_read_ptr((const uint8_t *)defsub + AE_DEFSUB_TEXT_PTR_OFF, (void **)&res_text) || !res_text) return;

    own_model[0] = '\0';
    res_model[0] = '\0';
    __try {
        /* Read before the drawn model is forced below: a row that names its own model is only consulted when
         * the entity names none. */
        const char *moverride = ae_entity_bounds_model(s, own_model, sizeof own_model, res_model, sizeof res_model);

        /* Only force-write se+0x1a0 when the entity's own delta explicitly overrides model,
         * so stock editor gizmos at sedef+0x1e0 are never hijacked by inherited entityDef models. */
        if (own_model[0] && _stricmp(own_model, "_empty") != 0 && g_idstr_cstr_assign) {
            mname = *(const char * const *)(s + AE_SE_MODEL_PTR_OFF);
            if (!mname || _stricmp(mname, own_model) != 0)
                g_idstr_cstr_assign((uint8_t *)se + AE_SE_MODEL_OFF, own_model);
        }

        {
            const uint8_t *sedef = *(const uint8_t * const *)s;

            if (moverride) {
                int have_bounds = 0;
                size_t mlen = strlen(moverride);
                int is_prt = (mlen > 4u && _stricmp(moverride + mlen - 4u, ".prt") == 0);
                int is_md6 = (mlen > 4u && _stricmp(moverride + mlen - 4u, ".md6") == 0);

#ifndef SH_APPLY_ENGINE_TESTING
                /* An animated model's extent is its md6Def's; the render-model manager answers an .md6 name
                 * with a 16-unit stand-in cube. */
                if (is_md6 && ae_on_main_thread() == 1) {
                    void *md6 = sh_modserve_engine_decl("md6Def", moverride);
                    if (md6) {
                        memcpy(b, (const uint8_t *)md6 + AE_MD6_DECL_BOUNDS_OFF, sizeof b);
                        if (ae_raw_bounds_valid(b)) have_bounds = 1;
                    }
                }
#endif
                if (!have_bounds && !is_prt && g_render_model_mgr_slot) {
                    void *mgr = *g_render_model_mgr_slot;
                    void *model = NULL;
                    if (mgr) {
                        typedef void *(*find_model_fn)(void *, const char *, int);
                        void **vt = *(void ***)mgr;
                        find_model_fn find_fn = vt ? (find_model_fn)vt[2] : NULL;
                        if (find_fn) model = find_fn(mgr, moverride, 0);
                    }
                    if (model) {
                        memcpy(b, (const uint8_t *)model + AE_MODEL_BOUNDS_OFF, sizeof b);
                        if (ae_raw_bounds_valid(b)) have_bounds = 1;
                    }
                }
#ifndef SH_APPLY_ENGINE_TESTING
                if (!have_bounds && !is_prt && !is_md6 && ae_on_main_thread() == 1) {
                    void *md6 = sh_modserve_engine_decl("md6Def", moverride);
                    if (md6) {
                        memcpy(b, (const uint8_t *)md6 + AE_MD6_DECL_BOUNDS_OFF, sizeof b);
                        if (ae_raw_bounds_valid(b)) have_bounds = 1;
                    }
                }
                if (!have_bounds && is_prt && ae_on_main_thread() == 1) {
                    char stem[512];
                    size_t slen = mlen - 4u;
                    if (slen > 0 && slen < sizeof stem) {
                        memcpy(stem, moverride, slen);
                        stem[slen] = '\0';
                        void *prt = sh_modserve_engine_decl("particle", stem);
                        if (prt) {
                            memcpy(b, (const uint8_t *)prt + AE_PRT_DECL_BOUNDS_OFF, sizeof b);
                            if (ae_raw_bounds_valid(b)) have_bounds = 1;
                        }
                    }
                }
                if (!have_bounds && !is_prt) {
                    if (sh_stage_model_bounds(moverride, b) && ae_raw_bounds_valid(b))
                        have_bounds = 1;
                }
#endif
                if (have_bounds) {
                    float box[6];
                    if (sh_entity_bounds_from_model(b, (const float *)(s + AE_SE_SCALE_OFF),
                                                    sedef ? (const float *)(sedef + AE_SEDEF_MODEL_SCALE_OFF) : NULL,
                                                    sedef ? (const float *)(sedef + AE_SEDEF_WORLD_OFF_OFF) : NULL,
                                                    box))
                        memcpy((uint8_t *)se + BODY_BOUNDS_OFF, box, sizeof box);
                }
            }
        }
#ifndef SH_APPLY_ENGINE_TESTING
        /* Native FUN_1411a2280 only reads renderModelInfo.customMaterial for idVolume_Blocking.
         * Populate se+0x1e0 for any entity that sets customMaterial so both Custom Material and
         * Virtual Mapping apply live in the 3D viewport. */
        if (ae_on_main_thread() == 1) {
            if (ae_text_extract_rm_field(res_text, res_len, "customMaterial", matname, sizeof matname) &&
                matname[0]) {
                void *mat = sh_modserve_engine_decl("material", matname);
                if (mat) *(void **)((uint8_t *)se + AE_SE_CUSTOM_MAT_OFF) = mat;
            } else if (*(void * const *)(s + AE_SE_CUSTOM_MAT_OFF) != NULL) {
                const char *cls = NULL;
                if (sh_read_ptr((const uint8_t *)defsub + DEFSUB_CLASS_OFF, (void **)&cls) &&
                    cls && strcmp(cls, "idVolume_Blocking") != 0) {
                    *(void **)((uint8_t *)se + AE_SE_CUSTOM_MAT_OFF) = NULL;
                }
            }
        }
#endif
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        /* Leave native visuals and bounds untouched on any fault. */
    }
}

void sh_apply_engine_refresh_entity(int id)
{
#ifdef SH_APPLY_ENGINE_TESTING
    (void)id;
#else
    static volatile LONG s_refresh_logged = 0;
    void *array = NULL, *ent = NULL;
    uint8_t *se;
    uint32_t count = 0;
    float saved_xform[12];
    int have_xform = 0;
    sh_process_heap_scope heap;
    if (!g_refresh_entity_from_def || ae_on_main_thread() != 1) return;
    if (!ae_entity_array(&array, &count)) return;
    ent = ae_entity_ptr(array, count, id);
    if (!ent) return;
    se = (uint8_t *)ent + ENT_VALID_OFF;
    /* GridRefreshEntityFromDef calls FUN_141175c50, which resets se+0x288 (origin)
     * and se+0x294 (3x3 orientation) from defsub's stale spawnPosition/spawnOrientation.
     * Preserve the entity's live editor transform across the visual rebuild so Apply/Save
     * updates the entity in place instead of teleporting it to the room origin. */
    __try {
        memcpy(saved_xform, se + ENT_TRANSFORM_OFF, sizeof saved_xform);
        have_xform = 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { have_xform = 0; }
    if (!sh_process_heap_enter(&g_editor_heap, &heap)) return;
    __try {
        const uint8_t *ed;
        g_refresh_entity_from_def(se, NULL);
        if (have_xform)
            memcpy(se + ENT_TRANSFORM_OFF, saved_xform, sizeof saved_xform);
        ed = ae_editor_session();
        if (ed && id >= 0 && (uint32_t)id < count) {
            void *map_obj = NULL;
            /* Set bit id in mapObj+0x6d0 (matching native GridEditEntity VK 0x11fbdc0 / GL 0x11fb060)
             * so idSnapRenderWorld rebuilds slot+0x70 on stationary placed entities immediately. */
            if (sh_read_ptr(ed + ED_MAP_OBJ_OFF, &map_obj) && map_obj) {
                uint64_t *dirty_bits = NULL;
                if (sh_read_ptr((const uint8_t *)map_obj + AE_MAP_DIRTY_BITS_OFF, (void **)&dirty_bits) &&
                    dirty_bits) {
                    uint32_t uid = (uint32_t)id;
                    dirty_bits[uid >> 6] |= (1ULL << (uid & 63u));
                }
            }
            /* When customMaterial was removed (M1 -> NULL), clear rm+0x118 on the entity's
             * idSnapRenderWorld slot so backing surface materials restore on the next commit. */
            if (*(void * const *)(se + AE_SE_CUSTOM_MAT_OFF) == NULL) {
                uint8_t *slots = NULL;
                int slot_count = 0;
                if (sh_read_ptr(ed + AE_ED_RENDER_WORLD_OFF + AE_SRW_SLOTS_PTR_OFF, (void **)&slots) &&
                    slots &&
                    ae_read_u32_safe(ed + AE_ED_RENDER_WORLD_OFF + AE_SRW_SLOTS_NUM_OFF, &slot_count) &&
                    id < slot_count) {
                    uint8_t *slot = slots + (size_t)id * AE_SRW_SLOT_STRIDE;
                    uint8_t *rm = *(uint8_t * const *)(slot + AE_SRW_SLOT_RM_OFF);
                    if (rm && *(void * const *)(rm + AE_RM_CUSTOM_MAT_OFF) != NULL)
                        *(void **)(rm + AE_RM_CUSTOM_MAT_OFF) = NULL;
                }
            }
        }
        if (InterlockedExchange(&s_refresh_logged, 1) == 0)
            backend_log("APPLY refresh: live entity visual refresh active");
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        backend_log("APPLY refresh: live entity refresh faulted (entity saved; reload map to view)");
    }
    if (!sh_process_heap_leave(&heap)) backend_log("APPLY refresh: process heap scope did not balance");
#endif
}

#define AE_UNDO_ENTRY_CAP 65536u   /* sanity cap on the undo list's count */

int sh_apply_engine_entity_tables(sh_entity_table_fn each, void *context)
{
#ifdef SH_APPLY_ENGINE_TESTING
    (void)each; (void)context;
    return 0;
#else
    void *array = NULL, *list = NULL, *data = NULL;
    uint32_t n = 0, entries = 0, i;
    int tables = 0;
    const uint8_t *ed;
    if (!each || ae_on_main_thread() != 1) return 0;
    ed = ae_editor_session();
    if (!ed || !ae_entity_array(&array, &n)) return 0;
    each((void *const *)array, n, 1, context);
    tables++;
    if (!sh_read_ptr(ed + SH_EDITOR_UNDO_LIST_OFF, &list) || !list || !sh_read_ptr(list, &data) || !data ||
        !sh_read_u32((const uint8_t *)list + SH_EDITOR_UNDO_COUNT_OFF, &entries) || entries > AE_UNDO_ENTRY_CAP)
        return tables;
    for (i = 0; i < entries; i++) {
        void *snapshot = NULL;
        if (!sh_read_ptr((const uint8_t *)data + (size_t)i * 8, &snapshot) || !snapshot) continue;
        array = NULL;
        n = 0;
        if (!sh_read_ptr((const uint8_t *)snapshot + ARR_ENT_ARRAY_OFF, &array) || !array ||
            !sh_read_u32((const uint8_t *)snapshot + ARR_ENT_COUNT_OFF, &n) || n > ENT_COUNT_CAP)
            continue;
        each((void *const *)array, n, 0, context);
        tables++;
    }
    return tables;
#endif
}

void sh_apply_engine_relink_block(void *block, int custom_freed)
{
#ifdef SH_APPLY_ENGINE_TESTING
    (void)block; (void)custom_freed;
#else
    void *array = NULL;
    uint32_t count = 0, id;
    uint8_t *se;
    float saved_xform[12];
    sh_process_heap_scope heap;
    if (!block || !g_refresh_entity_from_def || ae_on_main_thread() != 1) return;
    se = (uint8_t *)block + ENT_VALID_OFF;
    if (custom_freed) {
        __try { *(void **)(se + AE_SE_CUSTOM_MAT_OFF) = NULL; }
        __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    }
    if (ae_entity_array(&array, &count)) {
        for (id = 0; id < count; id++) {
            void *held = NULL;
            if (sh_read_ptr((const uint8_t *)array + (size_t)id * 8, &held) && held == block) {
                sh_apply_engine_refresh_entity((int)id);
                return;
            }
        }
    }
    /* Only history holds it: the same read as sh_apply_engine_refresh_entity, keeping the block's transform,
     * with nothing of the open map's to mark. */
    if (!sh_safe_read(se + ENT_TRANSFORM_OFF, saved_xform, sizeof saved_xform)) return;
    if (!sh_process_heap_enter(&g_editor_heap, &heap)) return;
    __try {
        g_refresh_entity_from_def(se, NULL);
        memcpy(se + ENT_TRANSFORM_OFF, saved_xform, sizeof saved_xform);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        backend_log("APPLY refresh: an entity of the undo history could not read its definition again");
    }
    if (!sh_process_heap_leave(&heap)) backend_log("APPLY relink: process heap scope did not balance");
#endif
}

static void * const *ae_decode_render_model_mgr(const uint8_t *bounds_fn)
{
    unsigned char code[17];
    int32_t disp = 0;
    if (!bounds_fn || !sh_safe_read(bounds_fn + AE_BOUNDS_MGR_LOAD_OFF, code, sizeof code)) return NULL;
    /* 48 8B 0D <disp32> (MOV RCX, [rip+disp32]) ; 45 33 C0 (XOR R8D, R8D) ; 48 8B 97 B0 01 00 00 */
    if (code[0] != 0x48 || code[1] != 0x8B || code[2] != 0x0D ||
        code[7] != 0x45 || code[8] != 0x33 || code[9] != 0xC0 ||
        code[10] != 0x48 || code[11] != 0x8B || code[12] != 0x97 ||
        code[13] != 0xB0 || code[14] != 0x01 || code[15] != 0x00 || code[16] != 0x00) return NULL;
    memcpy(&disp, code + 3, sizeof disp);
    return (void * const *)(bounds_fn + AE_BOUNDS_MGR_LOAD_OFF + 7 + (intptr_t)disp);
}

static void *ae_detour_named(const sig_result *results, size_t n, const char *name,
                             void *detour, size_t stolen, const char *what)
{
    const sig_result *r = NULL;
    void *tramp;
    size_t i;
    for (i = 0; i < n && !r; i++)
        if (results[i].name && !strcmp(results[i].name, name)) r = &results[i];
    if (!r || r->status != SIG_OK) {
        backend_log(what);
        return NULL;
    }
    tramp = sh_prepare_detour_sig(r, detour, stolen);
    if (!tramp) { backend_log(what); return NULL; }
    if (sh_commit_detour(tramp) != B2_PATCH_OK) {
        sh_uninstall_detour(tramp);
        backend_log(what);
        return NULL;
    }
    return tramp;
}

void sh_apply_engine_install_edit_hook(const sig_result *results, size_t n)
{
    g_commit_edit_tramp = (ae_commit_edit_fn)ae_detour_named(
        results, n, "EditorCommitEdit", (void *)ae_commit_edit_detour,
        AE_COMMIT_EDIT_STOLEN,
        "NAV: edit hook SKIPPED -- navigation geometry will not follow editor actions");
    g_apply_tree_tramp = (ae_apply_tree_fn)ae_detour_named(
        results, n, "GridApplyEntityTree", (void *)ae_apply_tree_detour,
        AE_APPLY_TREE_STOLEN,
        "NAV: property hook SKIPPED -- a volume's navigation tick will not be seen "
        "until it is also moved");
    g_grab_frame_tramp = (ae_grab_frame_fn)ae_detour_named(
        results, n, "PrefabGrabFrame", (void *)ae_grab_frame_detour,
        AE_GRAB_FRAME_STOLEN,
        "PREFAB: grab-frame guard SKIPPED -- Create checks the saved file instead and refuses "
        "a missed grab line");
    {
        const uint8_t *bfn = (const uint8_t *)sig_addr_by_name(results, n, "GridEntityBounds");
        g_render_model_mgr_slot = ae_decode_render_model_mgr(bfn);
        if (g_render_model_mgr_slot) {
            g_entity_bounds_tramp = (ae_entity_bounds_fn)ae_detour_named(
                results, n, "GridEntityBounds", (void *)ae_entity_bounds_detour,
                AE_ENTITY_BOUNDS_STOLEN,
                "APPLY: overridden-model selection bounds hook SKIPPED");
        }
    }
    if (g_entity_bounds_tramp)
        g_object_pick_tramp = (ae_object_pick_fn)ae_detour_named(
            results, n, "EditorObjectPick", (void *)ae_object_pick_detour,
            AE_OBJECT_PICK_STOLEN,
            "PICK: origin handle SKIPPED -- an entity whose model box holds the view, or lies wholly "
            "beyond the pick's reach, cannot be hovered from there");
}

void sh_apply_engine_nav_request_update(void)
{
    InterlockedExchange(&g_nav_update_status, SH_NAV_UPDATE_REQUESTED);
    InterlockedExchange(&g_nav_update_requested, 1);
}

int sh_apply_engine_nav_update_status(void)
{
    return (int)InterlockedCompareExchange(&g_nav_update_status, 0, 0);
}

int sh_apply_engine_nav_view_state(void)
{
    int state = g_nav_stale ? 1 : 0;
    int update = sh_apply_engine_nav_update_status();
    if (update == SH_NAV_UPDATE_REQUESTED || update == SH_NAV_UPDATE_BUILDING) state |= 2;
    if (g_nav_read_tries >= NAV_READ_TRIES || update == SH_NAV_UPDATE_FAILED) state |= 4;
    return state;
}

void sh_apply_engine_nav_read_stats(unsigned *reads, unsigned *noticed, double *read_ms,
                                    unsigned *by_edit, unsigned *by_undo,
                                    unsigned *by_start, int *hooked)
{
    if (reads) *reads = g_nav_reads.reads;
    if (noticed) *noticed = g_nav_reads.noticed;
    if (read_ms) *read_ms = g_nav_reads.read_ms;
    if (by_edit) *by_edit = g_nav_reads.by_edit;
    if (by_undo) *by_undo = g_nav_reads.by_undo;
    if (by_start) *by_start = g_nav_reads.by_start;
    if (hooked) *hooked = g_commit_edit_tramp != NULL && g_apply_tree_tramp != NULL;
}

/* Ask for a read on the engine's command drain, with at most one outstanding. */
static void ae_nav_refresh_queue(void)
{
    __try {
        if (!g_nav_refresh_registered) {
            g_add_command(g_cmdsys, "sh_nav_refresh_internal", (void *)ae_nav_refresh_cmd,
                          NULL, "refresh current editor navigation geometry", 0);
            g_nav_refresh_registered = 1;
        }
        if (InterlockedCompareExchange(&g_nav_refresh_queued, 1, 0) == 0)
            g_buffer_cmd(g_cmdsys, "sh_nav_refresh_internal\n");
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        InterlockedExchange(&g_nav_refresh_queued, 0);
        InterlockedExchange(&g_nav_update_requested, 0);
        InterlockedExchange(&g_nav_update_status, SH_NAV_UPDATE_FAILED);
    }
}

/* The set of cut placement-grid models the native surfaces were last rebuilt
 * with. The rebuild reloads every copy's grid model by name; the names of the
 * copies the bake cut change with the cut, so it runs once per change. */
static unsigned long long g_nav_overlay_shown;

static void ae_nav_overlay_poll(void)
{
    unsigned long long now = sh_nav_bake_overlay_signature();
    int rebuilt;
    if (now == g_nav_overlay_shown) return;
    g_nav_overlay_shown = now;
    rebuilt = sh_grid_native_refresh_placement();
    if (rebuilt < 0) backend_log("NAV: the placement grid could not be rebuilt for the floor cut");
    else if (rebuilt > 0) backend_log(now ? "NAV: placement grid rebuilt with the floor cut"
                                          : "NAV: placement grid back to the stock floor");
}

/* Frame maintenance. An unedited map reaches the first return having read one
 * flag, so a map nobody is changing costs nothing per frame. */
static void ae_nav_refresh_poll(void)
{
    const uint8_t *ed;
    void *map_obj = NULL;
    int state = -1, mode = -1, enabled = 0, undone, edited;

    ed = ae_editor_session();
    if (!ed || !ae_read_u32_safe(g_load_state_at, &state) ||
        state != LOAD_STATE_RUNNING) {
        sh_nav_preview_clear();
        if (sh_apply_engine_nav_update_status() == SH_NAV_UPDATE_REQUESTED ||
            sh_apply_engine_nav_update_status() == SH_NAV_UPDATE_BUILDING) {
            InterlockedExchange(&g_nav_update_requested, 0);
            InterlockedExchange(&g_nav_update_status, SH_NAV_UPDATE_FAILED);
        }
        return;
    }
    if (!g_cmdsys || !g_add_command || !g_buffer_cmd) {
        if (sh_apply_engine_nav_update_status() == SH_NAV_UPDATE_REQUESTED ||
            sh_apply_engine_nav_update_status() == SH_NAV_UPDATE_BUILDING) {
            InterlockedExchange(&g_nav_update_requested, 0);
            InterlockedExchange(&g_nav_update_status, SH_NAV_UPDATE_FAILED);
        }
        return;
    }
    /* Both consumers of the read -- the green preview and the resource served at
     * Play -- are off with navigation disabled, so the read has no reader. */
    if (!sh_config_get_bool("navmesh.enabled", &enabled, NULL) || !enabled) {
        sh_nav_preview_clear(); g_preview_built_revision = ~0UL;
        InterlockedExchange(&g_nav_update_requested, 0);
        if (sh_apply_engine_nav_update_status() == SH_NAV_UPDATE_REQUESTED ||
            sh_apply_engine_nav_update_status() == SH_NAV_UPDATE_BUILDING)
            InterlockedExchange(&g_nav_update_status, SH_NAV_UPDATE_FAILED);
        return;
    }

    /* A different map object is a different map, and nothing cached survives it. */
    if (!sh_read_ptr(ed + ED_MAP_OBJ_OFF, &map_obj)) map_obj = g_nav_map_obj;
    if (map_obj != g_nav_map_obj) {
        if (sh_apply_engine_nav_update_status() == SH_NAV_UPDATE_BUILDING)
            InterlockedExchange(&g_nav_update_status, SH_NAV_UPDATE_FAILED);
        g_nav_map_obj = map_obj;
        sh_nav_bake_overlay_clear();
        g_nav_have_hash = 0;
        g_nav_read_tries = 0;
        g_nav_stale = 0;
        g_nav_seen_valid = 0;
    }

    ae_read_u32_safe(ed + ED_ENTITY_MODE_OFF, &mode);
    if (ae_nav_holding(ed) && !(mode == 11 &&
        (sh_apply_engine_nav_update_status() == SH_NAV_UPDATE_REQUESTED ||
         sh_apply_engine_nav_update_status() == SH_NAV_UPDATE_BUILDING))) {
        /* Mid-drag the lines sit where the volume was picked up from, so they
         * come down until it is put back. */
        if (!g_nav_was_holding) sh_nav_preview_clear();
        g_nav_was_holding = 1;
        return;
    }
    ae_nav_update_poll();

    /* Undo and redo never reach CommitEdit. They move the undo cursor, and so
     * does an edit, so this only says "look again" -- the volume fingerprint
     * decides whether anything actually has to be read. */
    {
        void *cursor = NULL;
        int count = -1;
        undone = ae_undo_mark(ed, &cursor, &count) &&
                 (cursor != g_nav_undo_cursor || count != g_nav_undo_count);
        if (undone) { g_nav_undo_cursor = cursor; g_nav_undo_count = count; }
    }
    /* No fingerprint yet (a map just opened, or one was thrown away): ask for the read that establishes it, once
     * the entity table is readable. Attempts are a second apart, since a new map refuses the read until its boxes
     * can be measured and the wait would otherwise go to back-to-back complete reads. */
    if (!g_nav_have_hash && g_nav_read_tries < NAV_READ_TRIES) {
        void *array = NULL;
        uint32_t count = 0;
        LONGLONG now = sh_perf_now();
        if ((g_nav_retry_at == 0 || ae_perf_msf(now - g_nav_retry_at) >= 1000.0) &&
            ae_entity_array(&array, &count)) {
            g_nav_retry_at = now;
            undone = 1;
        }
    }

    /* A placement's update still waits for its boxes to be measured: look
     * again a second after the last attempt, like a map that has just opened. */
    if (g_nav_place_owed) {
        LONGLONG now = sh_perf_now();
        if (ae_perf_msf(now - g_nav_retry_at) >= 1000.0) undone = 1;
    }

    /* Letting go is not an edit. A cancelled placement, and stepping in and out
     * of a menu, both end a hold without changing the map, so the lines are put
     * back from the geometry already in hand and nothing is read. */
    if (g_nav_was_holding) {
        g_nav_was_holding = 0;
        g_preview_built_revision = ~0UL;
    }

    /* The bake finishes on the worker's clock, not the read clock, so the green
     * is put up on the frame it becomes ready. Both tests are ours and cheap;
     * neither touches the engine unless one of them says there is work. */
    {
        int mode = -1;
        if (ae_read_u32_safe(ed + ED_ENTITY_MODE_OFF, &mode) && mode == 2 &&
            (sh_nav_bake_preview_pending() ||
             sh_nav_bake_geometry_revision() != g_preview_built_revision))
            ae_nav_preview(ed);
    }

    ae_nav_overlay_poll();

    /* Claimed only here, where the claim is always acted on: a frame that
     * returned earlier leaves the edit pending for the next one. */
    edited = InterlockedExchange(&g_nav_edit_pending, 0) != 0;
    /* An update asked for from the View menu runs on its own, on a frame where
     * nothing was edited. Without this it waits for the next edit to carry it. */
    if (!edited && !undone &&
        !InterlockedCompareExchange(&g_nav_update_requested, 0, 0)) return;
    if (edited) g_nav_reads.by_edit++;
    else if (g_nav_have_hash) g_nav_reads.by_undo++;
    else g_nav_reads.by_start++;
    ae_nav_refresh_queue();
}


/* Deep-copy a batch and request execution through the engine command buffer. */
static int slot_schedule_apply(sh_iface *self, const sh_apply_item *items, int count, const char *op_label)
{
    (void)self;
    if (!items || count <= 0) return 0;
    if (!ae_editor_session()) return 0;
    if (!g_buffer_cmd || !g_cmdsys || !g_pending_lock_init) return 0;
    if (!ae_ensure_command()) return 0;


    apply_item_copy *copy = (apply_item_copy *)calloc((size_t)count, sizeof(apply_item_copy));
    if (!copy) return 0;
    int built = 0;
    for (int i = 0; i < count; i++) {
        const char *t = items[i].text ? items[i].text : "";
        size_t len = strlen(t);
        char *tc = (char *)malloc(len + 1);
        if (!tc) break;
        memcpy(tc, t, len); tc[len] = '\0';
        copy[built].kind = items[i].kind;
        copy[built].id   = items[i].id;
        copy[built].text = tc;
        built++;
    }
    if (built != count) {
        for (int i = 0; i < built; i++) free(copy[i].text);
        free(copy); return 0;
    }

    /* Reject a full slot without discarding an already accepted batch. */
    if (g_pending_lock_init) EnterCriticalSection(&g_pending_lock);
    if (g_pending_items) {
        LeaveCriticalSection(&g_pending_lock);
        for (int i = 0; i < built; i++) free(copy[i].text);
        free(copy); return 0;
    }
    g_pending_items = copy; g_pending_count = built;
    unsigned long long serial = ++g_pending_serial;
    if (op_label) { strncpy_s(g_pending_op, sizeof g_pending_op, op_label, _TRUNCATE); }
    else          { g_pending_op[0] = '\0'; }
    if (g_pending_lock_init) LeaveCriticalSection(&g_pending_lock);

    /* Request a later main-thread command drain. */
    int enq = 0;
    __try { g_buffer_cmd(g_cmdsys, CLONE_BSS_CMD "\n"); enq = 1; }
    __except (EXCEPTION_EXECUTE_HANDLER) { enq = 0; }
    if (!enq) {
        EnterCriticalSection(&g_pending_lock);
        if (g_pending_items == copy && g_pending_serial == serial) {
            g_pending_items = NULL; g_pending_count = 0; g_pending_op[0] = '\0';
        } else { copy = NULL; enq = 1; } /* The drain already took ownership. */
        LeaveCriticalSection(&g_pending_lock);
        if (copy) { for (int i = 0; i < built; i++) free(copy[i].text); free(copy); }
    }
    return enq;
}

/* Despite the name, commit inline on the caller. The bare-target wire hook
 * calls this on the engine main thread; stock input/output nodes keep their
 * native connection path. Both IDs refer to live editor entities. */
void ae_schedule_target_write(int source_id, int target_id)
{
    if (ae_on_main_thread() != 1) return;
    __try { ae_apply_target_write(source_id, target_id); }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}

/* Reflect the pending idSnapEntityPrefab directly; it is already a live object
 * and needs no entity clone. Owned text, or NULL. */
static char *slot_read_prefab(sh_iface *self)
{
    (void)self;
    if (!g_ser || !g_render || !g_node_ctor || !g_node_dtor || !g_idstr_ctor || !g_idstr_dtor) return NULL;
    const uint8_t *ed = ae_editor_session();
    if (!ed) return NULL;
    void *reflect = ae_get_reflect();
    if (!reflect) return NULL;
    void *staging = (void *)(ed + PASTE_STAGING_OFF);

    uint8_t node7[PARSE_NODE_SIZE];
    uint8_t outTree[PARSE_NODE_SIZE];
    uint8_t jsStr[IDSTR_SIZE];
    memset(node7, 0, sizeof node7);
    memset(outTree, 0, sizeof outTree);
    memset(jsStr, 0, sizeof jsStr);
    int node7_ctored = 0, tree_ctored = 0, js_ctored = 0;
    char *written = NULL;
    __try {
        g_node_ctor(node7, SER_TAG_KIND);   node7_ctored = 1;
        g_node_ctor(outTree, SER_TREE_KIND); tree_ctored = 1;
        g_idstr_ctor(jsStr, "");            js_ctored = 1;
        /* Tag header at +0; parse node at +8. */
        uint8_t arg5[8 + PARSE_NODE_SIZE];
        memset(arg5, 0, sizeof arg5);
        *(uint16_t *)(arg5) = 1;
        arg5[2] = 1;
        arg5[3] = 0;
        memcpy(arg5 + 8, node7, PARSE_NODE_SIZE);
        char ok = g_ser(reflect, "idSnapEntityPrefab", staging, outTree, arg5, NULL);
        if (ok & 0xff) { g_render(outTree, jsStr); written = ae_idstr_owned(jsStr); }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        sh_iface_text_free(written);
        written = NULL;
    }
    if (js_ctored)    { __try { g_idstr_dtor(jsStr); }  __except (EXCEPTION_EXECUTE_HANDLER) {} }
    if (tree_ctored)  { __try { g_node_dtor(outTree); } __except (EXCEPTION_EXECUTE_HANDLER) {} }
    if (node7_ctored) { __try { g_node_dtor(node7); }   __except (EXCEPTION_EXECUTE_HANDLER) {} }
    return written;
}

/* Construct a temporary prefab, populate from selection, then render JSON.
 * Owned text, or NULL; destroy every successfully constructed object. */
static char *slot_serialize_selection(sh_iface *self)
{
    (void)self;
    if (!g_prefab_ctor || !g_prefab_populate || !g_prefab_dtor ||
        !g_ser || !g_render || !g_node_ctor || !g_node_dtor || !g_idstr_ctor || !g_idstr_dtor)
        return NULL;
    const uint8_t *ed = ae_editor_session();
    if (!ed) return NULL;
    void *reflect = ae_get_reflect();
    if (!reflect) return NULL;

    uint8_t prefab[PREFAB_TEMP_SIZE];
    uint8_t node7[PARSE_NODE_SIZE];
    uint8_t outTree[PARSE_NODE_SIZE];
    uint8_t jsStr[IDSTR_SIZE];
    memset(prefab, 0, sizeof prefab);
    memset(node7, 0, sizeof node7);
    memset(outTree, 0, sizeof outTree);
    memset(jsStr, 0, sizeof jsStr);
    int prefab_ctored = 0, node7_ctored = 0, tree_ctored = 0, js_ctored = 0;
    char *written = NULL;

    __try {
        g_prefab_ctor(prefab); prefab_ctored = 1;
        int populateStatus = 0;
        /* The grab-frame guard acts only inside this populate, on this thread. */
        memset(&g_grab_result, 0, sizeof g_grab_result);
        g_grab_armed_thread = GetCurrentThreadId();
        char populated = g_prefab_populate(prefab, (void *)ed, &populateStatus);
        g_grab_armed_thread = 0;
        if (g_grab_result.status == SH_PREFAB_GRAB_REFUSED) populated = 0;
        else if (!(populated & 0xff)) {
            char line[128];
            _snprintf_s(line, sizeof line, _TRUNCATE,
                        "PREFAB: the editor's copy check refused the selection (status %d)", populateStatus);
            backend_log(line);
        }
        if (populated & 0xff) {
            g_node_ctor(node7, SER_TAG_KIND);   node7_ctored = 1;
            g_node_ctor(outTree, SER_TREE_KIND); tree_ctored = 1;
            g_idstr_ctor(jsStr, "");            js_ctored = 1;
            /* Tag header at +0; parse node at +8. */
            uint8_t arg5[8 + PARSE_NODE_SIZE];
            memset(arg5, 0, sizeof arg5);
            *(uint16_t *)(arg5) = 1;
            arg5[2] = 1;
            arg5[3] = 0;
            memcpy(arg5 + 8, node7, PARSE_NODE_SIZE);
            char ok = g_ser(reflect, "idSnapEntityPrefab", prefab, outTree, arg5, NULL);
            if (ok & 0xff) { g_render(outTree, jsStr); written = ae_idstr_owned(jsStr); }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_grab_armed_thread = 0;
        sh_iface_text_free(written);
        written = NULL;
    }
    if (js_ctored)     { __try { g_idstr_dtor(jsStr); }  __except (EXCEPTION_EXECUTE_HANDLER) {} }
    if (tree_ctored)   { __try { g_node_dtor(outTree); } __except (EXCEPTION_EXECUTE_HANDLER) {} }
    if (node7_ctored)  { __try { g_node_dtor(node7); }   __except (EXCEPTION_EXECUTE_HANDLER) {} }
    if (prefab_ctored) { __try { g_prefab_dtor(prefab); }__except (EXCEPTION_EXECUTE_HANDLER) {} }
    return written;
}

/* Run only on a verified main thread. A timed-out running request returns
 * SH_APPLY_IN_PROGRESS; zero means no item completed. Never retry inline. */
static int slot_apply_sync(sh_iface *self, const sh_apply_item *items, int count, const char *op_label)
{
    (void)self;
    if (!items || count <= 0) return 0;
    if (!ae_editor_session()) {
        sh_iface *iface = sh_ui_get_iface();
        if (iface && iface->vtbl && iface->vtbl->toast)
            iface->vtbl->toast(iface, "Entity edit", "Open the map in the editor first; nothing was changed.");
        return 0;
    }
    const char *op = op_label ? op_label : "apply";

    int on_main = ae_on_main_thread();
    if (on_main < 0) return 0;
    if (on_main == 0) {
        int applied = 0;
        int mr = ae_apply_marshal(items, count, op, &applied);
        if (mr == AE_MARSHAL_DONE)    return applied;    /* The drain completed and owns result reporting. */
        if (mr == AE_MARSHAL_NOT_RUN) {                  /* Withdrawn before execution. */
            return 0;
        }
        if (mr == AE_MARSHAL_LOST) return SH_APPLY_IN_PROGRESS;
        return 0;
    }

    int applied = 0;
    for (int i = 0; i < count; i++)
        if (ae_run_item(items[i].kind, items[i].id, items[i].text)) applied++;
#ifndef SH_APPLY_ENGINE_TESTING
    ae_commit_batch_entity_edits();
#endif
    ae_toast_result(op, applied, count);
    return applied;
}

void sh_apply_engine_get_slots(sh_serialize_entity_fn *serialize_entity,
                               sh_schedule_apply_fn   *apply_edit,
                               sh_read_prefab_fn      *read_prefab,
                               sh_apply_sync_fn       *apply_sync)
{
    if (serialize_entity) *serialize_entity = slot_serialize_entity;
    if (apply_edit)       *apply_edit       = slot_schedule_apply;
    if (read_prefab)      *read_prefab      = slot_read_prefab;
    if (apply_sync)       *apply_sync       = slot_apply_sync;
}


void sh_apply_engine_get_serialize_selection(sh_serialize_selection_fn *serialize_selection)
{
    if (serialize_selection) *serialize_selection = slot_serialize_selection;
}

int sh_apply_engine_place_watch(int *seq, int *result, const char **reason)
{
    LONG w = InterlockedCompareExchange(&g_paste_watch, 0, 0);
    int held = 0, state = 0, mode = 0;
    if (seq) *seq = (int)InterlockedCompareExchange(&g_place_seq, 0, 0);
    if (result) *result = (int)InterlockedCompareExchange(&g_place_decided, 0, 0);
    if (reason) *reason = g_place_reason;
    if (!w) return 0;
    {
        const uint8_t *ed = ae_editor_session();
        held = ed && ae_read_u32_safe(ed + ED_ENTITY_MODE_OFF, &state) && state == 2 &&
               ae_read_u32_safe(ed + ED_MODE_OBJ_OFF + AE_MODE_STATE_OFF, &mode) && mode == AE_MODE_STATE_HELD;
    }
    if (held) { InterlockedCompareExchange(&g_paste_watch, 2, 1); return 1; }
    /* Held and let go (Space or Esc), or queued and never picked up. */
    if (w == 2 || GetTickCount64() - g_paste_queued_at > AE_PASTE_HOLD_WAIT_MS)
        InterlockedCompareExchange(&g_paste_watch, 0, w);
    return InterlockedCompareExchange(&g_paste_watch, 0, 0) == 1 ? 2 : 0;
}

/* Polls nav maintenance after a successful native Frame on the main thread. On leaving RUNNING it keeps verified
 * process/persistent allocations and resets our staged slot when lifetime cannot be verified; ownership is a
 * marker and count heuristic, not a unique clipboard identity. */
void sh_apply_prefab_poll_play(void)
{
    if (ae_on_main_thread() != 1) return;
    ae_main_call_poll();
    if (g_paste_finishing) {
        (void)sh_apply_engine_place_watch(NULL, NULL, NULL);
        if (!InterlockedCompareExchange(&g_paste_watch, 0, 0)) {
            g_paste_finishing = 0;
            sh_modscope_prefab_finished();
            if (g_paste_notice) {
                void *cursor;
                int count;
                const uint8_t *session = ae_editor_session();
                if (session && g_paste_context == sh_editor_frame_map_context() &&
                    ae_undo_mark(session, &cursor, &count) &&
                    (cursor != g_paste_cursor || count != g_paste_count))
                    sh_editor_toast("Snapmap+", g_paste_notice);
                free(g_paste_notice);
                g_paste_notice = NULL;
            }
        }
    }
    ae_nav_refresh_poll();
    /* Held published or My Maps launches: the question, its answer, the fetch
     * and the resume. Runs in menus too, where the editor frame does not. */
    sh_modpublished_poll();
    sh_script_game_cvar_recover_poll();   /* once: cvars a script left in the saved settings by a quit or crash mid-map */
    sh_modlobby_poll();     /* a modded map's lobby: the host's line of who is still getting its content */
    sh_modpublish_poll();   /* held publishes, their uploads and claims */
    /* the Workshop: a finished sync's releases swap at a safe point; its notices once the dialogs are idle */
    (void)sh_ws_poll();
    if (sh_modscope_game_busy() == 0) {
        char *notes = sh_ws_take_notices(), *line, *next;
        for (line = notes; line && *line; line = next) {
            next = strchr(line, '\n');
            if (next) *next++ = 0;
            sh_modpublished_notice(line);
        }
        free(notes);
    }
    sh_rawmap_poll_main();  /* a rawmap save's "share the .zip" toast and console line */
    /* Mods: an uninstalled mod the open map needs again (Ctrl+Z, a load, a
     * save): the owed refresh and its toast, and the undo watch. */
    if (sh_modscope_poll_due()) (void)ae_main_call_invoke(sh_modscope_poll_main, NULL);
    if (!g_doom_base) return;


    int cur = 0;
    /* Without the load-state word, skip the staging lifetime watchdog. */
    if (!g_load_state_at) return;
    if (!ae_read_u32_safe(g_load_state_at, &cur)) return;
    LONG prev = InterlockedExchange(&g_last_load_state, (LONG)cur);


    /* Check on leaving RUNNING, before map teardown can invalidate staged storage. */
    if (prev != LOAD_STATE_RUNNING || cur == LOAD_STATE_RUNNING) return;

    const uint8_t *ed = ae_editor_session();
    if (!ed) return;

    int ent_count = 0;
    (void)ae_read_u32_safe(ed + PASTE_PREFAB_ENTCOUNT_OFF, &ent_count);


    /* Only the slot matching our staging marker and count is touched. A process or persistent allocation can
     * survive Play; the header is validated rather than assuming PushHeap succeeded. */
    void *blobArray = NULL;
    int survives = 0;
    if (sh_read_ptr(ed + PASTE_PREFAB_ENTPTR_OFF, &blobArray) && blobArray)
        survives = ae_block_survives_map(blobArray);

    int mine = (InterlockedCompareExchange(&g_we_staged, 0, 1) == 1);
    if (mine && survives && ent_count != 0) {
        /* Keep ownership tracking for the next load transition. */
        InterlockedExchange(&g_we_staged, 1);
        char l[220];
        _snprintf_s(l, sizeof l, _TRUNCATE,
                    "APPLY stage: our %d-entity prefab is in a heap that survives a map teardown "
                    "(process/persist, cookie verified) -> left staged across Play; Ctrl+V should work",
                    ent_count);
        backend_log(l);
    }
    else if (mine && ent_count != 0 && ent_count == (int)g_we_staged_count && g_prefab_ctor) {
        __try {
            g_prefab_ctor((void *)(ed + PASTE_STAGING_OFF));
            char l[200];
            _snprintf_s(l, sizeof l, _TRUNCATE,
                        "APPLY stage: our %d-entity prefab did not survive Play -> slot re-initialised "
                        "(prevents the double-free a later Ctrl+C would hit); re-press Load/Place", ent_count);
            backend_log(l);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            backend_log("APPLY stage: slot re-init faulted (left as-is)");
        }
    } else if (ent_count != 0) {
        char l[200];
        _snprintf_s(l, sizeof l, _TRUNCATE,
                    "APPLY stage: staging slot holds %d entities that are NOT ours (engine clipboard) "
                    "-> left strictly intact", ent_count);
        backend_log(l);
    }


}

/* Prefer a resolved signature; log disagreement with the extraction RVA.
 * Raw-RVA fallback requires an exact reference hash of the backing executable. */
static void *ae_pick_engine_fn(const sig_result *results, size_t n, const char *sig_name,
                               const uint8_t *base, uint32_t fallback_rva, const char *label)
{
    uintptr_t s = sig_addr_by_name(results, n, sig_name);
    uintptr_t r = (base && sh_host_is_supported_build()) ? (uintptr_t)(base + fallback_rva) : 0;
    char l[192];

    if (s && r && s == r) {
        _snprintf_s(l, sizeof l, _TRUNCATE, "APPLY sig: %s sig=%p rva=%p MATCH", label, (void *)s, (void *)r);
        backend_log(l);
        return (void *)s;
    }
    if (s && r) {
        _snprintf_s(l, sizeof l, _TRUNCATE,
                    "APPLY sig: %s sig=%p rva=%p MISMATCH -> TRUSTING SIGNATURE (recorded rva is stale "
                    "for this build; re-derive it)", label, (void *)s, (void *)r);
        backend_log(l);
        return (void *)s;
    }
    if (s) {
        _snprintf_s(l, sizeof l, _TRUNCATE, "APPLY sig: %s sig=%p (no rva to cross-check)", label, (void *)s);
        backend_log(l);
        return (void *)s;
    }
    if (r) {
        _snprintf_s(l, sizeof l, _TRUNCATE, "APPLY sig: %s sig=MISS -> using rva=%p (build-locked)", label, (void *)r);
        backend_log(l);
        return (void *)r;
    }
    _snprintf_s(l, sizeof l, _TRUNCATE,
                "APPLY sig: %s sig=MISS and this is not the pinned extraction build -> DECLINED "
                "(pinned rva 0x%x names a different function here)", label, (unsigned)fallback_rva);
    backend_log(l);
    return NULL;
}

int sh_apply_engine_install(const sig_result *results, size_t n, const uint8_t *module_base, void *cmdsys)
{
    if (InterlockedCompareExchange(&g_installed, 1, 0) != 0) return 0;

    g_doom_base = module_base;
    /* Decode data globals from signed code references; unresolved pointers stay null. */
    if (module_base) {
        glb_status gst = GLB_OK;
        char gl[192];
        g_editor         = (const uint8_t *)glb_resolve(module_base, "editor_singleton", &gst);
        g_load_state_at  = (const uint8_t *)glb_resolve(module_base, "load_state", NULL);
        g_main_thread_at = (const uint8_t *)glb_resolve(module_base, "main_thread_id", NULL);
        _snprintf_s(gl, sizeof gl, _TRUNCATE,
            "APPLY globals: editor=%p (status=%d, pinned 0x%x) load_state=%p main_thread=%p",
            (const void *)g_editor, (int)gst, (unsigned)EDITOR_SINGLETON_PINNED_RVA,
            (const void *)g_load_state_at, (const void *)g_main_thread_at);
        backend_log(gl);
        if (!g_editor)
            backend_log("APPLY globals: the editor singleton did not resolve -- the apply chain will "
                        "refuse every edit rather than write through a pinned address");
    }
    g_cmdsys = cmdsys;

    if (!g_pending_lock_init) { InitializeCriticalSection(&g_pending_lock); g_pending_lock_init = 1; }
    /* A missing completion event refuses off-main synchronous work. */
    if (!g_sync_ev) g_sync_ev = CreateEventW(NULL, TRUE, FALSE, NULL);

    g_entity_clone = (entity_clone_fn)    sig_addr_by_name(results, n, "EntityClone");
    g_def_ctor     = (entity_def_ctor_fn) sig_addr_by_name(results, n, "EntityDefCtor");
    g_def_dtor     = (entity_def_dtor_fn) sig_addr_by_name(results, n, "EntityDefDtor");
    g_ser          = (struct_serialize_fn)sig_addr_by_name(results, n, "StructSerialize");
    g_deser        = (struct_deser_fn)    sig_addr_by_name(results, n, "StructDeserialize");
    g_render       = (tree_render_fn)     sig_addr_by_name(results, n, "TreeRenderJson");
    g_lexer        = (lexer_fn)           sig_addr_by_name(results, n, "Lexer");
    g_lex_ctor     = (lexctx_ctor_fn)     sig_addr_by_name(results, n, "LexCtxCtor");
    g_node_ctor    = (parse_node_ctor_fn) sig_addr_by_name(results, n, "ParseNodeCtor");
    g_node_dtor    = (parse_node_dtor_fn) sig_addr_by_name(results, n, "ParseNodeDtor");
    g_idstr_ctor   = (idstr_ctor_fn)      sig_addr_by_name(results, n, "IdStrCtor");
    g_editor_map_to_json = (void *)sig_addr_by_name(results, n, "EditorMapToJson");
    sh_nav_preview_install(results,n);
    g_idstr_dtor   = (idstr_dtor_fn)      sig_addr_by_name(results, n, "IdStrDtor");
    g_idstr_assign = (idstr_assign_fn)    sig_addr_by_name(results, n, "IdStrAssign");
    g_idstr_cstr_assign = (idstr_cstr_assign_fn)sig_addr_by_name(results, n, "IdStrAssignCStr");
    g_decl_rebuild = (decl_src_rebuild_fn)sig_addr_by_name(results, n, "DeclSourceRebuild");
    g_buffer_cmd   = (buffer_cmd_fn)      sig_addr_by_name(results, n, "BufferCommandText");
    g_add_command  = (add_command_fn)     sig_addr_by_name(results, n, "AddCommand");
    /* Guards an entity edit that turns Static off; without it the edit applies unguarded. */
    g_budget_update = (budget_update_fn)  sig_addr_by_name(results, n, "EditorBudgetUpdate");
    g_refresh_entity_from_def = (refresh_entity_fn)sig_addr_by_name(results, n, "GridRefreshEntityFromDef");

    /* Resolve prefab helpers through signature-first, exact-build fallbacks. */
    if (module_base) {

        g_prefab_ctor     = (prefab_ctor_fn)    ae_pick_engine_fn(results, n, "PrefabCtor",
                                                                  module_base, PREFAB_CTOR_RVA, "prefab ctor");
        g_prefab_populate = (prefab_populate_fn)ae_pick_engine_fn(results, n, "PrefabPopulate",
                                                                  module_base, PREFAB_POPULATE_RVA, "prefab populate");
        (void)sh_process_heap_bind(&g_editor_heap, results, n, module_base);
        g_prefab_dtor     = (prefab_dtor_fn)    ae_pick_engine_fn(results, n, "PrefabDtor",
                                                                  module_base, PREFAB_DTOR_RVA, "prefab dtor");
        g_deshare         = (ent_deshare_fn)    ae_pick_engine_fn(results, n, "EntityDeshare",
                                                                  module_base, ENT_DESHARE_RVA, "entity deshare");
    }

    char line[256];
    _snprintf_s(line, sizeof line, _TRUNCATE,
        "APPLY: apply-engine install -- ser=%d deser=%d commit=%d cmdsys=%p buf_cmd=%p add_cmd=%p "
        "",
        ae_serialize_bound(), ae_deserialize_bound(), ae_commit_bound(),
        g_cmdsys, (void *)g_buffer_cmd, (void *)g_add_command);
    backend_log(line);
    return ae_serialize_bound() && ae_deserialize_bound() && ae_commit_bound();
}
