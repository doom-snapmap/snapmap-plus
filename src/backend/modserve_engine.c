/* modserve_engine.c -- the engine side of modserve.h: decl registration through the registry, the existence
 * probe, the palette points, per-map activation and the serving verbs of sh_mods (status, rescan, palette
 * rebuild), which modcmd.c dispatches here. */
#include "safe_read.h"
#include <windows.h>
#include <stdint.h>
#include <intrin.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>
#include "modserve.h"
#include "modmaterial.h"
#include "decl_descendants.h"
#include "render_reload.h"
#include "modlibrary.h"
#include "modregistry.h"
#include "direct_actor.h"
#include "direct_actor_iter.h"
#include "script/script_api_game.h"
#include "modhud_scene.h"
#include "modscene_place.h"
#include "modbundle.h"
#include "overrides.h"
#include "modstock.h"
#include "weapon_family.h"
#include "signatures.h"
#include "patch.h"
#include "hook.h"
#include "backend_log.h"
#include "text.h"
#include "process_heap_scope.h"
#include "engine_globals.h"
#include "commands.h"
#include "timeline_tile.h"
#include "apply_engine.h"
#include "engine_build.h"
#include "engine_cvar_read.h"
#include "modvt.h"
#include "modsound.h"
#include "imgpreview.h"
#include "strids.h"
#include "editor_delete.h"
#include "modledger.h"
#include "modtypeinfo.h"
#include "companion_engine.h"
#include "script/script_hooks.h"   /* mod scripts' map gates */
#include "clip_events.h"            /* clip events' Play gate */
#include "attach_tags.h"            /* attachment tags' Play gate */
#include "sync_clock.h"             /* the sync clock's Play gate */
#include "phase_sync.h"             /* the phase-sync bounds guard's Play gate */
#include "pose_driver.h"            /* native MD6 pose-driver injection and phase sync */
#include "ai_gore.h"                /* null-goreGraph guards and generic-demon spawn gore init */
#include "../fault_shield/static_model_guard.h"   /* static models reloaded in place rebuild their render models */

/* Offsets (build 13954591): idResource +0x28 lifetime, +0x2c state (bit 0 failed/default, bit 1 unloaded);
 * sedef +0x08 name, +0x1c8 resolved entityDef; palette +0x10 entries, +0x18 count, stride 0x6f0. */
#define ED_ACTIVE_OFF       0x09      /* editor_set_active's byte: clear during SnapMap Play */
#define RES_LIFETIME_OFF    0x28
#define RES_STATE_OFF       0x2c
#define SEDEF_NAME_OFF      0x08
#define SEDEF_ENTITYDEF_OFF 0x1c8
#define PAL_ENTRIES_OFF     0x10
#define PAL_COUNT_OFF       0x18
#define PAL_STRIDE          0x6f0
#define PAL_MAX             100000
#define PROBE_STOLEN        21
#define LOOKUP_STOLEN       19
#define LOAD_STOLEN         20
#define ERROR_TEXT_MAX      200

typedef void *(*str_ctor_fn)(void *, const char *);
typedef void (*str_dtor_fn)(void *);
typedef void *(*type_fn)(void *, const char *);
typedef unsigned char (*register_fn)(void *, const void *, void *);
typedef void *(*source_fn)(void *, const char *);
typedef void *(*find_decl_fn)(void *, const char *, unsigned char);
typedef void (*generic_load_fn)(void *);
typedef unsigned char (*cvar_set_fn)(void *, const char *, unsigned char);
typedef void (*buffer_cmd_fn)(void *, const char *);
typedef unsigned char (*probe_fn)(void *, const char *, void *, void *, void *, void *, uint64_t);
typedef void *(*lookup_fn)(void *, const char *, uint64_t);
typedef void *(*materialize_fn)(void *, const char *, char, char);
typedef union ms_string { void *align; unsigned char bytes[48]; } ms_string;

static str_ctor_fn g_ctor;
static str_dtor_fn g_dtor;
static const unsigned char *g_anchor;
static type_fn g_type;
static register_fn g_register;
static source_fn g_source;
static find_decl_fn g_decl;
static source_fn g_pure_decl;
static generic_load_fn g_generic_load;
static materialize_fn g_materialize;   /* ResourceMaterialize: find-or-load in one resource list */
typedef unsigned char (*resource_excluded_fn)(const char *);
static resource_excluded_fn g_resource_excluded;
static sig_result g_resource_excluded_sig;
static resource_excluded_fn g_image_excluded;
static sig_result g_image_excluded_sig;
static const void *g_model_check_returns[2];
static __declspec(thread) const char *t_model_name;
static __declspec(thread) unsigned t_model_check;
static __declspec(thread) int t_editor_preview_pass;
static __declspec(thread) int t_in_palette_before_build;
static __declspec(thread) int t_palette_changed;
static volatile LONG g_palette_wanted;
static volatile LONG g_palette_reparse_dirty;
static sh_tl_rows *g_palette_rows;  /* game thread only, retired before publishing a new palette */
static sh_process_heap_api g_heap;
static int g_bound;
static const char *g_last_error;
static const uint8_t *g_main_thread_at;
static sh_render_system *const *g_render_system;
static const void *g_res_head;        /* decl_resource_head: the resource list-of-lists (watermark) */
static probe_fn g_probe_orig;
static sig_result g_probe_sig;
static int g_probe_sig_ok;
static lookup_fn g_lookup_orig;
static sig_result g_lookup_sig;
static int g_lookup_sig_ok;
static generic_load_fn g_load_orig;   /* ResourceGenericLoad, detoured with the lookup */
static sig_result g_load_sig;
static int g_load_sig_ok;
static int g_attrib_checked;
static volatile LONG g_editor_pass_done;
static volatile LONG g_resource_tracking;
static DWORD g_fault_code;
static cvar_set_fn g_cvar_set;
static const void *g_cvar_slot;
static buffer_cmd_fn g_buffer_cmd;
static void *g_cmdsys;
static const unsigned char *g_editor;  /* editor_singleton: idSnapEditorLocal, constructed in place */
static void *g_res_lock;               /* resource_lock: the static struct whose first qword is the CRITICAL_SECTION */
static __declspec(thread) int g_peek;  /* a product read of served bytes: not a serve to the engine */

extern volatile LONG g_modserve_editor_ok, g_modserve_editor_failed;   /* modserve.c */

static void me_log(const char *fmt, ...)
{
    char line[1024];
    va_list ap;
    memcpy(line, "MODS: ", 6);
    va_start(ap, fmt);
    _vsnprintf_s(line + 6, sizeof line - 6, _TRUNCATE, fmt, ap);
    va_end(ap);
    backend_log(line);
}

static int me_tracks_content(void) { return (g_resource_tracking & SH_MODSERVE_TRACK_CONTENT) != 0; }
static int me_tracks_loads(void) { return g_load_orig && (g_resource_tracking & SH_MODSERVE_TRACK_LOAD); }

static double me_now_ms(void)
{
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
}

/* 1 main thread, 0 another thread, -1 unknown. */
static int me_on_main(void)
{
    uint32_t id = 0;
    if (!g_main_thread_at) return -1;
    __try { id = *(const uint32_t *)g_main_thread_at; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
    if (!id) return -1;
    return id == GetCurrentThreadId() ? 1 : 0;
}

/* Source publication can call the reparse and raw reload visitors inside
 * the same synchronous plan. They share its fence until the plan returns. */
static __declspec(thread) int *t_plan_sync;

static int me_render_reload_ready(int *batch, const char *work)
{
    if (t_plan_sync) batch = t_plan_sync;
    if (*batch) return *batch > 0; /* All visitors in this pass run synchronously on the same thread. */
    int ready = sh_render_reload_ready(batch, me_on_main(), g_render_system);
    if (ready) me_log("render backend synchronized before %s", work);
    else me_log("%s deferred: render synchronization unavailable", work);
    return ready;
}

static void me_error_text(char *out, size_t cap)
{
    size_t n;
    out[0] = 0;
    if (!g_last_error) return;
    __try { strncpy_s(out, cap, g_last_error, _TRUNCATE); }
    __except (EXCEPTION_EXECUTE_HANDLER) { out[0] = 0; }
    n = strlen(out);
    while (n && (out[n - 1] == '\n' || out[n - 1] == '\r')) out[--n] = 0;
}

static int me_fault_filter(DWORD code) { g_fault_code = code; return EXCEPTION_EXECUTE_HANDLER; }

static void me_log_fault(const char *what, const char *type, const char *name, const char *before)
{
    char after[ERROR_TEXT_MAX];
    me_error_text(after, sizeof after);
    me_log("%s %s '%s' FAULTED (exception 0x%08lx)%s%s", what, type, name, (unsigned long)g_fault_code,
           (after[0] && strcmp(after, before)) ? "; engine error: " : "",
           (after[0] && strcmp(after, before)) ? after : "");
}

/* The engine's resource lock, held for every walk of a resource list because add swap-removes and grows the
 * entry arrays; recursive on one thread. The engine builds the CRITICAL_SECTION on first use, so NULL means no
 * list has been touched yet and nothing can race the walk. */
static CRITICAL_SECTION *me_lock(void)
{
    CRITICAL_SECTION *cs = NULL;
    if (!g_res_lock) return NULL;
    __try { cs = *(CRITICAL_SECTION *const *)g_res_lock; } __except (EXCEPTION_EXECUTE_HANDLER) { cs = NULL; }
    if (cs) EnterCriticalSection(cs);
    return cs;
}

static void me_unlock(CRITICAL_SECTION *cs) { if (cs) LeaveCriticalSection(cs); }

/* Raw resource names: case-insensitive, either slash, and '-' and '_' are
 * one (the engine's binary names spell every '-' of a source path as '_',
 * ms_sanitize in modserve.c). */
#define me_fold sh_material_fold
#define me_name_eq sh_material_equal

/* `name` inside `body` under the same folding. */
static int me_body_names(const unsigned char *body, size_t len, const char *name)
{
    size_t n = strlen(name), i, j;
    if (!n || len < n) return 0;
    for (i = 0; i + n <= len; ++i) {
        for (j = 0; j < n && me_fold((char)body[i + j]) == me_fold(name[j]); ++j) {}
        if (j == n) return 1;
    }
    return 0;
}

/* Overrides already serve files while the installation thread is still binding
 * the resource hooks. The first successful main-thread decl read proves the
 * index is visible, even if index_boot has not yet returned to its caller. */
static LONG volatile g_boot_strings;
static void me_boot_serve(const char *request, const char *bundle_hash, const char *file_hash,
                          const unsigned char *bytes, size_t length, uint64_t source, uintptr_t text)
{
    (void)bundle_hash; (void)file_hash; (void)bytes; (void)length; (void)source; (void)text;
    if (g_peek || !request || strncmp(request, "generated/decls/", 16) || me_on_main() != 1) return;
    if (!InterlockedExchange(&g_boot_strings, 1)) sh_strids_request_refresh();
    (void)sh_strids_refresh_pending();
}

void sh_modserve_boot_strings(const uint8_t *module_base)
{
    g_main_thread_at = (const uint8_t *)glb_resolve(module_base, "main_thread_id", NULL);
    sh_modserve_set_serve_listener(me_boot_serve);
}

/* Records the provider's serves in the ledger (modledger.h); a product read of served bytes sets g_peek and is
 * not recorded. */
static void me_serve_listener(const char *request, const char *bundle_hash, const char *file_hash,
                              const unsigned char *bytes, size_t length, uint64_t source, uintptr_t text)
{
    sh_modledger_ident id;
    if (g_peek) return;
    sh_modvt_served(request);
    if (sh_modledger_ident_of(bundle_hash, file_hash, bytes, length, &id)) {
        id.source = source;
        id.text = text;
        (void)sh_modledger_record(request, &id);
    }
    /* A decl served on the main thread is parsed as soon as this returns and looks up its #str_ names then, so a
     * pending string refresh runs here first; otherwise the engine logs "Attempted to get unknown string ID". */
    if (request && !strncmp(request, "generated/decls/", 16) && me_on_main() == 1) (void)sh_strids_refresh_pending();
}

/* The identity of what the open map serves for `request`; returns 1 when it serves one. */
static int me_now_ident(const char *request, sh_modledger_ident *out)
{
    const char *bundle = NULL, *file = NULL;
    const unsigned char *body = NULL;
    size_t body_len = 0;
    uint64_t size = 0;
    if (!sh_modserve_serve_identity(request, &bundle, &file, &body, &body_len, &size)) return 0;
    if (!file && !body) return 0;
    return sh_modledger_ident_of(bundle, file, body, body ? body_len : (size_t)size, out);
}

/* The ledger's decision for a pending refresh item (sh_modledger_decide). */
static int me_ledger_decision(const sh_modserve_refresh_item *it)
{
    sh_modledger_rec rec;
    sh_modledger_ident now;
    int has = sh_modledger_find(it->request, &rec), have_now = !it->gone && me_now_ident(it->request, &now);
    return sh_modledger_decide(has ? &rec : NULL, have_now ? &now : NULL, it->shadow || it->gone,
                               sh_modledger_complete());
}

/* The served bytes of `request` for a product check, not recorded as a serve. */
static unsigned char *me_peek(const char *request, size_t *len)
{
    unsigned char *bytes = NULL;
    int r;
    *len = 0;
    g_peek = 1;
    r = sh_modserve_open(request, &bytes, len);
    g_peek = 0;
    return r > 0 ? bytes : NULL;
}

/* A .bmd6anim the engine's Load accepts (VK 0x1415c60e0 / GL 0x1415c72d0):
 * the first dword read big-endian is 0x2602414d (magic 0x2602, version
 * 0x414d), two header dwords, then the skeleton name (int32 length, text).
 * A load that fails frees the held anim's data (ResourceReconstruct), so the
 * bytes are checked before the load is asked for. */
#define ME_ANIM_MAGIC 0x2602414du
static int me_anim_bytes_ok(const unsigned char *b, size_t len, char *why, size_t cap)
{
    uint32_t magic, n;
    if (!b || len < 16) { _snprintf_s(why, cap, _TRUNCATE, "%zu bytes, shorter than the header", len); return 0; }
    magic = ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
    if (magic != ME_ANIM_MAGIC) {
        _snprintf_s(why, cap, _TRUNCATE, "magic and version 0x%08x, not 0x%08x", magic, ME_ANIM_MAGIC);
        return 0;
    }
    memcpy(&n, b + 12, 4);
    if (!n || n > 512 || 16u + n > len) {
        _snprintf_s(why, cap, _TRUNCATE, "skeleton name length %u does not fit %zu bytes", n, len);
        return 0;
    }
    return 1;
}

/* The decl registry, read through DeclRegistryAnchor (+0x10 is MOV RCX,[rip]); its vtable [7] is DeclRegisterFile
 * and [11] DeclTypeByName, and NULL is returned when either differs from the bound functions. */
static void *me_registry(void)
{
    int32_t displacement;
    void *r;
    void **vt;
    if (!g_anchor || memcmp(g_anchor + 0x10, "\x48\x8b\x0d", 3)) return NULL;
    memcpy(&displacement, g_anchor + 0x13, 4);
    r = *(void **)(g_anchor + 0x17 + displacement);
    if (!r) return NULL;
    vt = *(void ***)r;
    if (!vt || vt[7] != (void *)g_register || vt[11] != (void *)g_type) return NULL;
    return r;
}

static void *me_manager(const char *type)
{
    void *r = me_registry();
    return r ? g_type(r, type) : NULL;
}

static int op_source_registered(void *context, const char *type, const char *name)
{
    char before[ERROR_TEXT_MAX];
    int found = -1;
    (void)context;
    me_error_text(before, sizeof before);
    __try {
        void *m = me_manager(type);
        found = m ? (g_source(m, name) != NULL) : -1;
    } __except (me_fault_filter(GetExceptionCode())) { me_log_fault("source lookup", type, name, before); found = -1; }
    return found;
}

static int op_register_file(void *context, const char *type, const char *name, const char *reg_path)
{
    char before[ERROR_TEXT_MAX];
    int ok = 0;
    (void)context;
    me_error_text(before, sizeof before);
    __try {
        void *r = me_registry(), *m = r ? g_type(r, type) : NULL;
        if (m) {
            ms_string s;
            unsigned char registered;
            g_ctor(&s, reg_path);
            registered = g_register(r, &s, NULL);
            g_dtor(&s);
            ok = registered && g_source(m, name) != NULL;
        }
    } __except (me_fault_filter(GetExceptionCode())) { me_log_fault("registration", type, name, before); ok = 0; }
    return ok;
}

/* The engine error text a load left when it names the decl's own file (the parse failed). An animWeb's parse
 * catches its own idLexerException (VK FUN_1416e2c10 / GL FUN_1416e3590), so DeclRead succeeds and the state
 * byte shows nothing; the reporter copies the text into last_error_msg before the throw. */
static char g_refusal[ERROR_TEXT_MAX];

static int me_refused(const char *before, const char *type, const char *name)
{
    char after[ERROR_TEXT_MAX];
    me_error_text(after, sizeof after);
    if (!after[0] || !strcmp(after, before) || !sh_modserve_error_names_decl(after, type, name)) return 0;
    strcpy_s(g_refusal, sizeof g_refusal, after);
    return 1;
}

static void op_refusal(void *context, char *out, size_t cap)
{
    (void)context;
    if (out && cap) strncpy_s(out, cap, g_refusal, _TRUNCATE);
}

static int me_palette_entity(const unsigned char *row, const char *expected, int retain);
static void me_palette_mark_decl(const char *type, const void *decl);

static int op_load(void *context, const char *type, const char *name, int persist,
                   unsigned *out_state, unsigned *out_lifetime)
{
    char before[ERROR_TEXT_MAX];
    int ok = 0;
    int one_load = 0;
    *out_state = *out_lifetime = 0;
    g_refusal[0] = 0;
    me_error_text(before, sizeof before);
    __try {
        void *m = me_manager(type), *decl = NULL;
        if (m) {
            decl = g_decl(m, name, 0);
            if (!decl) decl = g_decl(m, name, 1);
        }
        if (decl) {
            unsigned char *d = (unsigned char *)decl;
            unsigned char state = d[RES_STATE_OFF];
            unsigned lifetime = *(unsigned *)(d + RES_LIFETIME_OFF);
            /* DeclFind loads a name the probe admits on demand: a parse it
             * already refused is not run a second time. */
            int refused = me_refused(before, type, name);
            *out_lifetime = lifetime;
            *out_state = state;
            if (!refused && persist == 1 && !sh_modserve_keepable(d)) return 0;
            /* A permanent decl: parsed here it would bind to decls this map
             * pass created at level 1 and keep them after the purge (the menu
             * collectibles' unlockModels). out_* carry the levels before. */
            if (!refused && sh_modserve_load_left_to_engine(lifetime, state, persist)) {
                *out_state = state;
                *out_lifetime = lifetime;
                return SH_MODSERVE_LOAD_LEFT;
            }
            /* Reusing a ready map-owned dependency requires no load. An in-place
             * parse can reuse its old string buffers even in process heap 0.
             * Re-running it would attribute those buffers to the wrong heap.
             * A pending dependency still gets its first parse in this scope. */
            int ready_map_dependency = persist == 2 && !(state & 3) && !sh_modserve_keepable(d);
            if (!refused && !(state & 1) && !ready_map_dependency) {
                if (!(state & 2) && !me_render_reload_ready(context ? (int *)context : &one_load, "plan reload")) return 0;
                if (!(state & 2)) {
                    me_palette_mark_decl(type, d);
                    sh_modtypeinfo_decl_changed(type, name);
                }
                /* A new identity with no consumers takes the native source load once, at the persistent level,
                 * as timeline_tile.c does; only a step that keeps its decl joins the kept set first. */
                if (lifetime != 2) *(unsigned *)(d + RES_LIFETIME_OFF) = 4;
                if (persist && lifetime != 2) sh_modserve_kept_add(d);
                d[RES_STATE_OFF] = (unsigned char)(state & ~2);
                __try { g_generic_load(decl); }
                __finally { *(unsigned *)(d + RES_LIFETIME_OFF) = lifetime; }
                state = d[RES_STATE_OFF];
                refused = me_refused(before, type, name);
            }
            /* Editor rows stay through map purges (by the keepability rule);
             * everything else returns to the engine's own level (1), which the
             * next map unload purges. */
            *(unsigned *)(d + RES_LIFETIME_OFF) = lifetime;
            *out_state = state;
            if (!refused && persist && !sh_modserve_keep(d) && persist == 1) return 0;
            *out_lifetime = *(unsigned *)(d + RES_LIFETIME_OFF);
            ok = refused ? SH_MODSERVE_LOAD_REFUSED : (state & 3) == 0;
            if (ok == 1 && !_stricmp(type, "snapEditorEntityDef") && !me_palette_entity(d, NULL, 1)) {
                me_log("editor row '%s' has no session-held entity definition", name);
                ok = 0;
            }
        }
    } __except (me_fault_filter(GetExceptionCode())) { me_log_fault("load", type, name, before); ok = 0; }
    return ok;
}

/* The lookup an animWeb's parse makes for each model it names: DeclFind without makeDefault (from the resource
 * lists), then the visibility probe, which creates and loads a name it admits. Runs in the pass's heap scope. */
static int op_decl_found(void *context, const char *type, const char *name)
{
    int found = -1;
    (void)context;
    __try {
        void *m = me_manager(type);
        if (m) found = g_decl(m, name, 0) != NULL;
    } __except (EXCEPTION_EXECUTE_HANDLER) { found = -1; }
    return found;
}

/* One DeclFind checks the name twice. Consume the allowance before ResourceMaterialize loads children. */
static int me_model_permits(const char *name, const void *caller)
{
    if (!t_model_name || t_model_check >= 2 || caller != g_model_check_returns[t_model_check] ||
        !name || strcmp(name, t_model_name)) return 0;
    if (++t_model_check == 2) t_model_name = NULL;
    return 1;
}

static int me_editor_preview_active(void)
{
    return t_editor_preview_pass ||
           (sh_modserve_scope_map_open() && sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_EDITOR);
}

static unsigned char me_resource_excluded(const char *name)
{
    if (me_model_permits(name, _ReturnAddress())) return 0;
    if (!me_tracks_content()) return g_resource_excluded(name);
    if (me_editor_preview_active() && sh_mb_snapmap_resource_blacklisted(NULL, name) &&
        sh_modserve_editor_permits_resource(name))
        return 0;
    unsigned char blocked = g_resource_excluded(name);
    if (blocked) sh_modserve_preview_denied();
    return blocked;
}

static unsigned char me_image_excluded(const char *name)
{
    if (!me_tracks_content()) return g_image_excluded(name);
    if (me_editor_preview_active() && sh_mb_snapmap_image_blacklisted(name) &&
        sh_modserve_editor_permits_image(name))
        return 0;
    unsigned char blocked = g_image_excluded(name);
    if (blocked) sh_modserve_preview_denied();
    return blocked;
}

static int me_matcher_call(const unsigned char *call)
{
    int32_t disp;
    if (call[0] != 0xe8) return 0;
    memcpy(&disp, call + 1, sizeof disp);
    return (uintptr_t)(call + 5) + disp == g_resource_excluded_sig.addr;
}

static int me_bind_model_scope(void)
{
    const unsigned char *find_call, *make_call;
    void *tramp;
    if (g_resource_excluded) return 1;
    if (!g_resource_excluded_sig.addr || !g_decl || !g_materialize) return 0;
    find_call = (const unsigned char *)g_decl + 0x73b;
    make_call = (const unsigned char *)g_materialize + 0x55;
    if (!me_matcher_call(find_call) || !me_matcher_call(make_call)) return 0;
    /* 13954591 VK/GL: PUSH RDI, SUB RSP, CMP [RIP+disp32],0, MOV RDI,RCX. */
    tramp = hook_prepare_rip_cmp32((void *)g_resource_excluded_sig.addr, (void *)me_resource_excluded, 16, 6);
    if (!tramp) return 0;
    g_model_check_returns[0] = find_call + 5;
    g_model_check_returns[1] = make_call + 5;
    g_resource_excluded = (resource_excluded_fn)tramp;
    if (sh_commit_detour(tramp) == B2_PATCH_OK) return 1;
    if (sh_uninstall_detour(tramp)) g_resource_excluded = NULL;
    g_resource_excluded_sig.addr = 0;
    return 0;
}

static int me_bind_image_scope(void)
{
    void *tramp;
    if (g_image_excluded) return 1;
    if (!g_image_excluded_sig.addr) return 0;
    /* 13954591 VK/GL: PUSH RDI, SUB RSP, CMP [RIP+disp32],0, MOV RDI,RCX. */
    tramp = hook_prepare_rip_cmp32((void *)g_image_excluded_sig.addr, (void *)me_image_excluded, 16, 6);
    if (!tramp) return 0;
    g_image_excluded = (resource_excluded_fn)tramp;
    if (sh_commit_detour(tramp) == B2_PATCH_OK) return 1;
    if (sh_uninstall_detour(tramp)) g_image_excluded = NULL;
    g_image_excluded_sig.addr = 0;
    return 0;
}

static int me_bind_blacklist_scope(void)
{
    int res_ok = me_bind_model_scope();
    int img_ok = me_bind_image_scope();
    return res_ok && img_ok;
}

static int op_find_supplied_model(void *context, const char *name)
{
    const char *saved_name = t_model_name;
    unsigned saved_check = t_model_check;
    int found = 0;
    if (me_on_main() != 1 || !g_resource_excluded_sig.addr || !me_bind_model_scope()) return 0;
    t_model_name = name;
    t_model_check = 0;
    __try { found = op_decl_found(context, "md6Def", name); }
    __finally { t_model_name = saved_name; t_model_check = saved_check; }
    return found == 1 && op_decl_found(context, "md6Def", name) == 1;
}

#define ME_LIST_TYPE  0x08
#define ME_LIST_CLASS 0x10
#define ME_LIST_NEXT  0x18
#define ME_LIST_ENTRIES 0x20
#define ME_LIST_COUNT   0x28
#define ME_RES_NAME     0x08
#define ME_RES_LIST     0x10

/* DeclPureFind neither creates a missing name nor loads an existing unparsed one. */
static int me_decl_held(const char *type, const char *name, int folded, void **out, unsigned *state,
                        unsigned *lifetime)
{
    unsigned char *m = NULL, *obj = NULL;
    CRITICAL_SECTION *cs;
    int held = 0;
    unsigned s = 0, l = 0;
    if (out) *out = NULL;
    if (state) *state = 0;
    if (lifetime) *lifetime = 0;
    if (!type || !name || !g_bound) return -1;
    __try {
        m = !_stricmp(type, "skeleton") ? sh_modserve_resource_list(g_res_head, type) : me_manager(type);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
    if (!m) return -1;
    cs = me_lock();
    __try {
        if (g_pure_decl && !folded) {
            obj = (unsigned char *)g_pure_decl(m, name);
        } else {
            unsigned char *const *entries = *(unsigned char *const *const *)(m + ME_LIST_ENTRIES);
            int count = *(const int *)(m + ME_LIST_COUNT);
            if (count < 0 || count > (1 << 22) || (count && !entries)) held = -1;
            else for (int i = 0; i < count; ++i) {
                unsigned char *r = entries[i];
                const char *n;
                if (!r || *(const unsigned char *const *)(r + ME_RES_LIST) != m) continue;
                n = *(const char *const *)(r + ME_RES_NAME);
                if (n && (folded ? me_name_eq(n, name) : !strcmp(n, name))) { obj = r; break; }
            }
        }
        if (obj) {
            s = obj[RES_STATE_OFF];
            l = *(const unsigned *)(obj + RES_LIFETIME_OFF);
            held = 1;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { held = -1; }
    me_unlock(cs);
    if (held == 1) {
        if (out) *out = obj;
        if (state) *state = s;
        if (lifetime) *lifetime = l;
    }
    return held;
}

/* Resolve only the requested names. Never hold the engine lock across
 * allocations, provider calls or material binding. */
static int me_material_list(unsigned char *m, sh_material_query *queries, int n, sh_material_query **buckets)
{
    unsigned char *const *entries = *(unsigned char *const *const *)(m + ME_LIST_ENTRIES);
    int count = *(const int *)(m + ME_LIST_COUNT);
    if (count < 0 || count > (1 << 22) || (count && !entries)) return 0;
    int remaining = sh_material_index(queries, n, m, entries, count, buckets);
    for (int i = 0; i < count && remaining; ++i) {
        unsigned char *r = entries[i];
        if (!r || *(const unsigned char *const *)(r + ME_RES_LIST) != m) continue;
        const char *name = *(const char *const *)(r + ME_RES_NAME);
        if (name) remaining -= sh_material_match(buckets, n, i, r, name);
    }
    return 1;
}

int sh_modserve_material_batch(sh_material_query *queries, int n)
{
    unsigned char *manager[2] = { NULL, NULL };
    const char *type[2] = { NULL, NULL };
    int ok = 0, types = 0;
    CRITICAL_SECTION *cs = NULL;
    if (!g_bound || !queries || n < 2 || me_on_main() != 1) return 0;
    sh_material_query **buckets = calloc((size_t)n, sizeof *buckets);
    if (!buckets) return 0;
    __try {
        for (int i = 0; i < n; ++i) {
            if (!queries[i].name) continue;
            int j = 0;
            while (j < types && strcmp(type[j], queries[i].type)) ++j;
            if (j == types) {
                if (types == 2) __leave;
                type[j] = queries[i].type;
                manager[j] = me_manager(type[j]);
                ++types;
            }
            queries[i].manager = manager[j];
        }
        cs = me_lock();
        if (!cs) __leave;
        for (int j = 0; j < types; ++j)
            if (manager[j] && (!j || manager[j] != manager[0]) &&
                !me_material_list(manager[j], queries, n, buckets)) __leave;
        ok = 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { ok = 0; }
    me_unlock(cs);
    free(buckets);
    return ok;
}

int sh_modserve_material_result(const sh_material_query *q, void **out, unsigned *state, unsigned *lifetime)
{
    CRITICAL_SECTION *cs = NULL;
    int held = -1;
    __try {
        unsigned char *m = me_manager(q->type);
        if (!m || m != q->manager || !(cs = me_lock())) __leave;
        unsigned char *const *entries = *(unsigned char *const *const *)(m + ME_LIST_ENTRIES);
        int count = *(const int *)(m + ME_LIST_COUNT);
        unsigned char *r = NULL;
        const char *name = NULL;
        if (q->row >= 0) {
            if (!entries || q->row >= count || !(r = entries[q->row]) ||
                *(const unsigned char *const *)(r + ME_RES_LIST) != m) __leave;
            name = *(const char *const *)(r + ME_RES_NAME);
        }
        if (!sh_material_current(q, m, entries, count, r, name)) __leave;
        *state = r ? r[RES_STATE_OFF] : 0;
        *lifetime = r ? *(const unsigned *)(r + RES_LIFETIME_OFF) : 0;
        *out = r;
        held = r != NULL;
    } __except (EXCEPTION_EXECUTE_HANDLER) { held = -1; }
    me_unlock(cs);
    return held;
}

static int op_held(void *context, const char *type, const char *name, unsigned *state, unsigned *lifetime)
{
    (void)context;
    return me_decl_held(type, name, 0, NULL, state, lifetime);
}

typedef struct me_rig_scope {
    const char *const *hashes;
    int count;
    int rescan;
    int changed;
} me_rig_scope;

static int me_rig_changed(void *context, const sh_modledger_rec *rec)
{
    me_rig_scope *scope = (me_rig_scope *)context;
    sh_modserve_hit hit;
    sh_modledger_ident candidate;
    char type[SH_MB_TYPE_CAP], *name = NULL;
    unsigned state = 0;
    int held;
    /* Rescan can also change a Toybox model before its mod is used by an open map. */
    if (!sh_modserve_lookup(rec->request, &hit) &&
        !(scope->rescan && sh_modserve_lookup_indexed(rec->request, &hit))) return 0;
    if (scope->hashes) {
        int i;
        for (i = 0; i < scope->count; ++i) if (!_stricmp(hit.bundle_hash, scope->hashes[i])) break;
        if (i == scope->count) return 0;
    }
    if (!sh_modledger_ident_of(hit.bundle_hash, hit.file_hash, NULL, (size_t)hit.size, &candidate) ||
        sh_modledger_same(&rec->id, &candidate)) return 0;
    scope->changed = 1;
    if (!sh_mb_logical_name(hit.request, type, &name)) return 0;
    held = me_decl_held(type, name, 1, NULL, &state, NULL);
    free(name);
    return held < 0 || (held && !(state & 2));
}

static const char *me_rig_conflict(const char *const *hashes, int count, int rescan)
{
    /* Main-thread consumers cache only unchanged bytes. An unloaded skeleton can become resident between checks. */
    static struct { long served, selected; } clean[2] = { {-1, -1}, {-1, -1} };
    long served = sh_modledger_skeleton_revision(), selected = sh_modserve_skeleton_revision();
    me_rig_scope scope = { NULL, 0, rescan, 0 };
    const char *conflict;
    if (!g_bound || me_on_main() != 1 || (clean[rescan].served == served && clean[rescan].selected == selected)) return NULL;
    conflict = sh_modledger_conflicting_skeleton(me_rig_changed, &scope);
    if (!scope.changed) {
        clean[rescan].served = served;
        clean[rescan].selected = selected;
    }
    if (!conflict || !hashes) return conflict;
    scope.hashes = hashes;
    scope.count = count;
    return sh_modledger_conflicting_skeleton(me_rig_changed, &scope);
}

int sh_modserve_engine_on_main(void)
{
    return me_on_main();
}

/* Clip events' and attachment tags' carriers (clip_events.h, attach_tags.h): the engine's own find, which loads a name the probe admits. */
#include "player_skin_tile.h"

/* Play can drop a source entry while keeping the parsed resource. Registering
 * that file again would reparse the permanent object on the level heap. */
static int me_skin_source(const char *type, const char *name, const char *path)
{
    unsigned state = 0, life = 0;
    if (op_held(NULL, type, name, &state, &life) == 1 &&
        sh_modserve_load_left_to_engine(life, state, 0)) return 1;
    return op_source_registered(NULL, type, name) == 1 || op_register_file(NULL, type, name, path);
}

void sh_modserve_skin_register(void)
{
    sh_process_heap_scope heap = {0};
    if (!g_bound || !sh_process_heap_enter(&g_heap, &heap)) return;
    __try {
        for (size_t i = 0; i < _countof(sh_player_sources); i++) {
            const sh_player_source *s = &sh_player_sources[i];
            if (!me_skin_source(s->type, s->name, s->path))
                me_log("Player relay source unavailable: %s", s->path);
        }
    } __finally {
        sh_process_heap_leave(&heap);
    }
}

void *sh_modserve_observer_model(void *sync)
{
    char name[1100], path[1150];
    const unsigned char *mesh = sync ? *(const unsigned char **)((char *)sync+0x60) : NULL;
    if (!mesh) return NULL;
    const char *asset = *(const char **)(mesh + ME_RES_NAME);
    if (!asset || _strnicmp(asset, "md6/", 4)) return NULL;
    size_t n = strlen(asset);
    if (n <= 12 || n > 950 || _stricmp(asset+n-8, ".md6mesh")) return NULL;
    char stem[960];
    snprintf(stem, sizeof stem, "%.*s", (int)n-12, asset+4);
    snprintf(name, sizeof name, "snapmapplus/observer/%s.md6", stem);
    snprintf(path, sizeof path, "md6def/%s.decl", name);
    sh_process_heap_scope heap = {0};
    void *observer = NULL;
    unsigned state = 0, life = 0;
    if (op_held(NULL, "md6Def", name, &state, &life) == 1 && !(state & 3))
        return sh_modserve_engine_decl("md6Def", name);
    if (!sh_observer_prepare(stem)) return NULL;
    if (!sh_process_heap_enter(&g_heap, &heap)) { sh_observer_finish(); return NULL; }
    __try {
        if (me_skin_source("md6Def", name, path)) {
            observer = sh_modserve_engine_decl("md6Def", name);
            if (!observer) {
                if (op_load(NULL, "md6Def", name, 0, &state, &life) == 1)
                    observer = sh_modserve_engine_decl("md6Def", name);
            }
        }
        if (observer && !*(void **)((char *)observer+0x60)) observer = NULL;
        if (!observer) me_log("Player Skin observer unavailable: %s", name);
    } __finally {
        sh_observer_finish();
        sh_process_heap_leave(&heap);
    }
    return observer;
}

void *sh_modserve_body_model(const char *model)
{
    char name[1100], path[1150];
    if (!model || strlen(model) > 1019 || !sh_modserve_engine_decl("md6Def", model)) return NULL;
    snprintf(name, sizeof name, "snapmapplus/body/%s", model);
    snprintf(path, sizeof path, "entitydef/%s.decl", name);
    sh_process_heap_scope heap = {0};
    void *body = NULL;
    if (!sh_process_heap_enter(&g_heap, &heap)) return NULL;
    __try {
        if (me_skin_source("entityDef", name, path))
            body = sh_modserve_engine_decl("entityDef", name);
    } __finally {
        sh_process_heap_leave(&heap);
    }
    return body;
}

void *sh_modserve_engine_decl(const char *type, const char *name)
{
    void *decl = NULL;
    if (!type || !name || !g_bound || !g_decl || me_on_main() != 1) return NULL;
    __try {
        void *m = me_manager(type);
        if (m) decl = g_decl(m, name, 0);
        if (decl && (((const unsigned char *)decl)[RES_STATE_OFF] & 3)) decl = NULL;
    } __except (me_fault_filter(GetExceptionCode())) { decl = NULL; }
    return decl;
}

int sh_modserve_engine_decl_held(const char *type, const char *name, void **out, unsigned *state,
                                 unsigned *lifetime)
{
    return me_decl_held(type, name, 1, out, state, lifetime);
}

int sh_modserve_engine_decl_live(const char *type, const void *obj, unsigned *state)
{
    unsigned char *m = NULL;
    CRITICAL_SECTION *cs;
    int found = 0;
    unsigned s = 0;
    if (state) *state = 0;
    if (!type || !obj || !g_bound) return -1;
    __try { m = me_manager(type); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
    if (!m) return -1;
    cs = me_lock();
    __try {
        unsigned char *const *entries = *(unsigned char *const *const *)(m + ME_LIST_ENTRIES);
        int count = *(const int *)(m + ME_LIST_COUNT);
        if (count < 0 || count > (1 << 22) || (count && !entries)) found = -1;
        else {
            for (int i = 0; i < count; ++i) {
                const unsigned char *r = entries[i];
                if (r != (const unsigned char *)obj) continue;
                if (*(const unsigned char *const *)(r + ME_RES_LIST) == m) {
                    s = r[RES_STATE_OFF];
                    found = 1;
                }
                break;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { found = -1; }
    me_unlock(cs);
    if (found == 1 && state) *state = s;
    return found;
}

/* useableComponentDecl names a concrete subclass of propUseComponent. Use
 * pure lookup during inspection and only parse registered sources on admission. */
static void *me_use_component(const char *name, int retain)
{
    unsigned char *list = g_res_head ? *(unsigned char *const *)g_res_head : NULL;
    for (unsigned i = 0; list && i < 4096; i++, list = *(unsigned char *const *)(list + ME_LIST_NEXT)) {
        const char *type = *(const char *const *)(list + ME_LIST_TYPE);
        if (!type || !sh_mb_is_use_component(type)) continue;
        void *resource = g_pure_decl(list, name);
        if (retain && (resource || g_source(list, name))) resource = g_decl(list, name, 0);
        if (resource) return resource;
    }
    return NULL;
}

/* A row can find an already parsed actor. Neither the creation watermark nor
 * the row's own lifetime proves that actor's text or parents survive Play. */
static int me_palette_entity(const unsigned char *row, const char *expected, int retain)
{
    unsigned char *d = *(unsigned char *const *)(row + SEDEF_ENTITYDEF_OFF);
    unsigned char *manager = me_manager("entityDef");
    unsigned state;
    if (!manager || !g_pure_decl || sh_modserve_engine_decl_live("entityDef", d, &state) != 1) return 0;
    if (expected && g_pure_decl(manager, expected) != d) return 0;
    int remaining = *(const int *)(manager + ME_LIST_COUNT);
    while (d && remaining-- > 0) {
        const char *parent = *(const char *const *)(d + 0x58);
        const char *text = *(const char *const *)(d + 0x140);
        int length = *(const int *)(d + 0x138);
        const char *heap = sh_apply_engine_block_heap_name(d);
        const char *text_heap = (const void *)text == d + 0x14c ? heap : sh_apply_engine_block_heap_name(text);
        /* The entityDef manager owns pooled records. Their addresses need not
         * start an allocator block. The constructor's lifetime and the load
         * heap classify the record; a separately allocated string has its
         * own allocator header. An inline string shares the record's life. */
        int inline_text = (const void *)text == d + 0x14c;
        if (length < 0 || !strncmp(heap, "MAP", 3) ||
            (length && !inline_text && strncmp(text_heap, "PROCESS", 7) && strncmp(text_heap, "PERSIST", 7)) ||
            !sh_modserve_palette_reference(d, retain)) {
            me_log("palette entity '%s': lifetime %u, object %s, prepared text %s (%d chars)",
                   *(const char *const *)(d + ME_RES_NAME), *(const unsigned *)(d + RES_LIFETIME_OFF),
                   heap, text_heap, length);
            return 0;
        }
        if (length) {
            char component[1024];
            if (sh_modregistry_decl_string(text, (size_t)length, "useableComponentDecl", component, sizeof component) &&
                component[0]) {
                void *prop = me_use_component(component, retain);
                if (!sh_modserve_palette_reference(prop, retain)) {
                    me_log("palette entity '%s': unresolved useableComponentDecl '%s'",
                           *(const char *const *)(d + ME_RES_NAME), component);
                    return 0;
                }
            }
        }
        if (!parent || !*parent) return 1;
        d = g_pure_decl(manager, parent);
        if (!d) me_log("palette entity: unresolved parent '%s'", parent);
    }
    return 0;
}

/* Every resource of every list (decl_resource_head; list +0x08 type, +0x10
 * class, +0x18 next, +0x20 entries, +0x28 count), copied under the resource
 * lock; the caller works on the copy after it is released. */
typedef struct me_held { const char *type, *cls, *name; void *obj; unsigned lifetime; unsigned char state; } me_held;
typedef struct me_held_set { me_held *v; int n, cap, lists, ok; } me_held_set;

static void me_held_free(me_held_set *s) { free(s->v); memset(s, 0, sizeof *s); }

static int me_held_collect(me_held_set *s, int level4_only)
{
    CRITICAL_SECTION *cs;
    memset(s, 0, sizeof *s);
    if (!g_res_head) return 0;
    cs = me_lock();
    __try {
        const unsigned char *l = *(const unsigned char *const *)g_res_head;
        for (; l && s->lists < 4096; l = *(const unsigned char *const *)(l + ME_LIST_NEXT), s->lists++) {
            unsigned char *const *entries = *(unsigned char *const *const *)(l + ME_LIST_ENTRIES);
            int count = *(const int *)(l + ME_LIST_COUNT), i;
            const char *type = *(const char *const *)(l + ME_LIST_TYPE), *cls = *(const char *const *)(l + ME_LIST_CLASS);
            if (count < 0 || count > (1 << 22) || (count && !entries)) break;
            for (i = 0; i < count; ++i) {
                const unsigned char *r = entries[i];
                unsigned lifetime;
                if (!r) continue;
                lifetime = *(const unsigned *)(r + RES_LIFETIME_OFF);
                if (level4_only && lifetime != 4) continue;
                if (s->n == s->cap) {
                    int cap = s->cap ? s->cap * 2 : 4096;
                    me_held *v = (me_held *)realloc(s->v, (size_t)cap * sizeof *v);
                    if (!v) break;
                    s->v = v;
                    s->cap = cap;
                }
                s->v[s->n].type = type;
                s->v[s->n].cls = cls;
                s->v[s->n].name = *(const char *const *)(r + ME_RES_NAME);
                s->v[s->n].obj = (void *)r;
                s->v[s->n].lifetime = lifetime;
                s->v[s->n].state = r[RES_STATE_OFF];
                s->n++;
            }
        }
        s->ok = !l;
    } __except (EXCEPTION_EXECUTE_HANDLER) { s->ok = 0; }
    me_unlock(cs);
    return s->ok;
}

static int me_name_cmp(const char *a, const char *b)
{
    for (; *a && *b; ++a, ++b) {
        char x = me_fold(*a), y = me_fold(*b);
        if (x != y) return (unsigned char)x < (unsigned char)y ? -1 : 1;
    }
    return *a ? 1 : *b ? -1 : 0;
}

static int me_held_cmp(const void *pa, const void *pb)
{
    const me_held *a = (const me_held *)pa, *b = (const me_held *)pb;
    int c = _stricmp(a->type ? a->type : "", b->type ? b->type : "");
    return c ? c : me_name_cmp(a->name ? a->name : "", b->name ? b->name : "");
}

/* Sorted by type and folded name, for me_held_find. */
static void me_held_sort(me_held_set *s)
{
    if (s->n > 1) qsort(s->v, (size_t)s->n, sizeof *s->v, me_held_cmp);
}

/* The held resource of a type list and name (folded) in a sorted set, or NULL. */
static const me_held *me_held_find(const me_held_set *s, const char *type, const char *name)
{
    int lo = 0, hi = s->n - 1;
    me_held key;
    key.type = type;
    key.name = name;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2, c = me_held_cmp(&key, &s->v[mid]);
        if (!c) return &s->v[mid];
        if (c < 0) hi = mid - 1; else lo = mid + 1;
    }
    return NULL;
}

static const me_held *me_held_find_request(const me_held_set *s, const char *type, const char *name,
                                           const char *request)
{
    const me_held *h = me_held_find(s, type, name);
    int j;
    if (h || !type || _stricmp(type, "model") || !request) return h;
    for (j = 0; j < s->n; ++j)
        if (s->v[j].cls && !_stricmp(s->v[j].cls, "idStaticModel") && s->v[j].name &&
            sh_modserve_static_model_same(request, s->v[j].name))
            return &s->v[j];
    return NULL;
}

/* The player's game archives, read through the engine provider (the same
 * reader the builder's stock check uses), then the installed archives
 * themselves (modstock.c), which also hold campaign-only content. */
static int op_stock_exists(void *context, const char *request)
{
    unsigned char *body = NULL;
    size_t len = 0;
    (void)context;
    __try {
        body = sh_overrides_read_engine_resource(request, &len);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return sh_modstock_exists(request);
    }
    if (!body) return sh_modstock_exists(request) == 1 ? 1 : 0;
    HeapFree(GetProcessHeap(), 0, body);
    return 1;
}

static void op_sources_published(void *context);
static const char *g_reparse_phase = "plan";   /* the running pass, for the early-decl lines */
static const sh_modserve_engine_ops g_ops = { NULL, op_source_registered, op_register_file, op_load, op_stock_exists,
                                              op_sources_published, op_decl_found, op_refusal, op_held, op_find_supplied_model };

static void *me_gate_cvar(const char *name)
{
    return sh_engine_cvar_find(g_cvar_slot, SH_IDCVAR_NAME_FOR_LOOKUP, name);
}

#define ME_CVAR_VALUE_STR  0x10u      /* idCVar value-string data pointer */
#define ME_CVAR_READ_ONLY  0x8000u    /* flags bit 15 */
#define ME_CVAR_INIT_ONLY  0x4000u    /* flags bit 14: command line only */

static int me_plain_int(const char *s)
{
    if (*s == '-') ++s;
    if (!*s) return 0;
    for (; *s; ++s) if (*s < '0' || *s > '9') return 0;
    return 1;
}

/* The cvar's value text, or the int the engine parsed from it when the text is an integer they disagree on. The
 * blacklist matchers read that int (VK resource matcher 0x140395150 on g_useResourceBlackList 0x145b13bd0 +0x30,
 * image matcher 0x140394fc0 on g_useImageBlackList 0x145b13a90 +0x30). */
static int gate_read(void *context, const char *cvar, char **value)
{
    const unsigned char *c = (const unsigned char *)me_gate_cvar(cvar);
    int n = 0;
    char *text = NULL;
    (void)context;
    if (!value) return 0;
    *value = NULL;
    if (!c) return 0;
    __try {
        /* The whole value text, whatever its length. */
        const char *s = *(const char *const *)(c + ME_CVAR_VALUE_STR);
        size_t len = 0;
        if (s) {
            while (s[len]) len++;
            if ((text = (char *)malloc(len + 1)) != NULL) { memcpy(text, s, len); text[len] = 0; }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { free(text); text = NULL; }
    if (!sh_engine_cvar_read_int(c, &n)) { free(text); return 0; }
    if (!text || (me_plain_int(text) && atoi(text) != n)) {
        free(text);
        if (!(text = (char *)malloc(16))) return 0;
        _snprintf_s(text, 16, _TRUNCATE, "%d", n);
    }
    *value = text;
    return 1;
}

/* Sets the cvar through idCVar::Set(cvar, text, force 1) (CvarSetString, VK 0x140295780 / GL 0x1402959a0), which
 * assigns the value string (+0x10) and the int (+0x30) before returning. Force skips the read-only and
 * command-line-only checks, so they are made here from the flags (idCVar+0x68: 0x8000, 0x4000). */
static int gate_set(void *context, const char *cvar, const char *value)
{
    unsigned char *c = (unsigned char *)me_gate_cvar(cvar);
    unsigned flags = 0;
    unsigned char ok = 0;
    (void)context;
    if (!c || !g_cvar_set) return 0;
    __try { flags = *(const unsigned *)(c + SH_IDCVAR_FLAGS); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    if (flags & ME_CVAR_READ_ONLY) return SH_MODSERVE_GATE_READ_ONLY;
    if (flags & ME_CVAR_INIT_ONLY) return SH_MODSERVE_GATE_INIT_ONLY;
    __try { ok = g_cvar_set(c, value, 1); }
    __except (EXCEPTION_EXECUTE_HANDLER) { ok = 0; }
    return ok ? SH_MODSERVE_GATE_SET : 0;
}

/* One console line, for the engine's next command-buffer pass. */
static int gate_command(void *context, const char *line)
{
    size_t n;
    char *text;
    int ok = 1;
    (void)context;
    if (sh_script_dev_locked() || !g_buffer_cmd || !g_cmdsys || !line) return 0;
    n = strlen(line);
    text = (char *)malloc(n + 2);
    if (!text) return 0;
    memcpy(text, line, n);
    text[n] = '\n';
    text[n + 1] = 0;
    __try { g_buffer_cmd(g_cmdsys, text); }
    __except (EXCEPTION_EXECUTE_HANDLER) { ok = 0; }
    free(text);
    return ok;
}

static char *me_language(void)
{
    char *language = NULL;
    gate_read(NULL, "sys_lang", &language);
    return language;
}

static const sh_modserve_gate_ops g_gate_ops = { NULL, gate_read, gate_set, NULL, gate_command, sh_script_game_requirement_allowed };
/* The cvar system unresolved: no cvar is set, the lines still run. */
static const sh_modserve_gate_ops g_lines_ops = { NULL, NULL, NULL, NULL, gate_command };

static const sh_modserve_gate_ops *me_gate_ops(void)
{
    sh_script_game_cvar_recover_poll();
    return g_cvar_set && g_cvar_slot ? &g_gate_ops : &g_lines_ops;
}

/* The editor closure's watermark (modserve.h, SH_MODSERVE_PART_*): the boot editor pass keeps everything its rows
 * lead the engine to create inside one watermark, and later work for those rows (a refresh after an in-session
 * install, a map pass registering a decl a row needs) takes its own. Nested work is covered by the outer one:
 * g_mark_depth counts them, and g_refresh_part limits the refresh inside a kept plan part to the closure. */
static int g_mark_depth;
static int g_refresh_part = SH_MODSERVE_PART_ALL;

typedef struct me_closure { sh_modserve_watermark mark; int counted, stable; } me_closure;

/* What the pass looks up (sh_modserve_lookups_*): recorded from the outermost
 * watermark's start to its end by the ResourceLookup detour, so a kept decl
 * never binds to an object that outlives it by less. */
static void me_lookups_open(void)
{
    if (g_lookup_orig && me_tracks_content()) sh_modserve_lookups_open();
}

static int me_lookups_close(const char *phase, const char *what)
{
    sh_modserve_lookups lk;
    if (!sh_modserve_lookups_recording()) return 0;
    if (!sh_modserve_lookups_close(g_res_head, &lk)) {
        me_log("%s: resource lists could not be walked after the %s; what it looked up was not kept", phase, what);
        return 0;
    }
    if (lk.overflow)
        me_log("%s: the %s looked up more than the product records; the rest were not kept", phase, what);
    if (lk.raised)
        me_log("%s: %u resource(s) the %s looked up kept for the session with it (%u looked up, %u live): %s%s", phase,
               lk.raised, what, lk.looked_up, lk.live, lk.first, strlen(lk.first) + 40 >= sizeof lk.first ? ", ..." : "");
    return !lk.overflow && !lk.raised && lk.live == lk.looked_up;
}

static void me_closure_begin(me_closure *c)
{
    memset(c, 0, sizeof *c);
    if (!g_res_head || !sh_modserve_watermark_take(g_res_head, &c->mark))
        me_log("editor closure: resource watermark unavailable (%s); what the editor rows' decls create now is not kept",
               g_res_head ? "the resource lists could not be walked" : "decl_resource_head unresolved");
    if (!g_mark_depth++) me_lookups_open();
    c->counted = 1;
}

static void me_close_watermark(me_closure *c, const char *phase, const char *what);
static int me_in_play(void);
static int g_placement_partial; /* complete the active Play view before map conversion */

static void me_palette_mark_model(const void *model, const char *name, const char *request)
{
    if (t_in_palette_before_build && !g_palette_rows) return;
    void *palette = sh_timeline_tile_palette();
    if (!palette) return;
    int marked = sh_tl_rows_mark_model(g_palette_rows, palette, model, name, request);
    if (t_in_palette_before_build) {
        if (marked) t_palette_changed = 1;
        return;
    }
    if (marked < 0) InterlockedExchange(&g_palette_wanted, 1);
    if (marked) InterlockedExchange(&g_palette_reparse_dirty, 1);
}

/* Loads the render models kept decls hold while their files serve (sh_modserve_held_models): a model not held yet
 * is created (DeclFind with create, as op_load) and loaded, and a default box or map-heap model is loaded again
 * in place. All inside process heap 0 and a keeper of its own, then held at level 4; a load that still ends in a
 * default stays at the engine's level and is named. */
typedef struct me_held_load {
    me_closure keeper;
    int render_sync;
    int loaded, reloaded, failed, faulted, skipped, map_owned;
    char first[400], bad[300];
} me_held_load;

static void me_held_note(char *buf, size_t cap, const char *name)
{
    size_t at = strlen(buf);
    if (at + strlen(name) + 3 < cap) _snprintf_s(buf + at, cap - at, _TRUNCATE, "%s%s", at ? ", " : "", name);
}

static int me_held_one(void *context, const char *name, void *resource)
{
    me_held_load *r = (me_held_load *)context;
    void *list = NULL;
    char before[ERROR_TEXT_MAX];
    me_error_text(before, sizeof before);
    __try {
        unsigned char *d = (unsigned char *)resource;
        if (d && *(const unsigned *)(d + RES_LIFETIME_OFF) == 2) { r->map_owned++; return 1; }
        if (!d) {
            list = sh_modserve_resource_list(g_res_head, SH_MODSERVE_HELD_MODEL_TYPE);
            if (!list || !g_materialize) { r->skipped++; return 1; }
        }
        if (!g_mark_depth) me_closure_begin(&r->keeper);
        if (!d) {
            d = (unsigned char *)g_materialize(list, name, 1, 1);
            if (!d) { r->failed++; me_held_note(r->bad, sizeof r->bad, name); return 1; }
        } else {
            /* Loaded again in place: the failed, unloaded and default bits
             * cleared first, as op_load does for a new identity. */
            if (!me_render_reload_ready(&r->render_sync, "held model reload")) { r->failed++; return 0; }
            me_palette_mark_model(d, name, NULL);
            d[RES_STATE_OFF] = (unsigned char)(d[RES_STATE_OFF] & ~7);
            g_generic_load(d);
        }
        if (d[RES_STATE_OFF] & 5) {
            /* Still the default: not kept, so the next load can read it whole. */
            *(unsigned *)(d + RES_LIFETIME_OFF) = 1;
            r->failed++;
            me_held_note(r->bad, sizeof r->bad, name);
            return 1;
        }
        if (!sh_modserve_keep(d)) {
            r->failed++;
            me_held_note(r->bad, sizeof r->bad, name);
            return 1;
        }
        if (resource) r->reloaded++; else r->loaded++;
        me_held_note(r->first, sizeof r->first, name);
    } __except (me_fault_filter(GetExceptionCode())) {
        me_log_fault("held model load", SH_MODSERVE_HELD_MODEL_TYPE, name, before);
        r->faulted++;
    }
    return 1;
}

static void me_report_holds(const char *phase, const sh_modserve_holds *h)
{
    if (h->raised)
        me_log("%s: %u resource(s) kept decls hold kept for the session with them (%u kept decl(s), %u name(s) they "
               "need): %s%s", phase, h->raised, h->roots, h->names, h->first,
               strlen(h->first) + 40 >= sizeof h->first ? ", ..." : "");
}

static int me_hold_models(const char *phase, int *raised)
{
    static int busy;
    me_held_load r;
    sh_modserve_holds h;
    sh_process_heap_scope heap = { 0 };
    int n = -1, standalone, named = 0;
    *raised = -1;
    if (busy || !g_bound || !g_res_head || !g_generic_load || !sh_modserve_active() || me_on_main() != 1 ||
        me_in_play() == 1)
        return 0;
    busy = 1;
    memset(&r, 0, sizeof r);
    if (!sh_process_heap_enter(&g_heap, &heap)) {
        me_log("%s: models kept decls hold not loaded (process heap scope unavailable)", phase);
        busy = 0;
        return 0;
    }
    standalone = !g_mark_depth;
    __try { n = sh_modserve_maintain_models(g_res_head, me_held_one, &r, &h, &named); }
    __finally {
        if (r.keeper.counted) me_close_watermark(&r.keeper, phase, "held model load");
        if (!sh_process_heap_leave(&heap)) me_log("%s: held model load heap scope did not balance", phase);
    }
    if (n < 0) me_log("%s: resource lists could not be walked; models kept decls hold were not loaded", phase);
    else if (r.skipped)
        me_log("%s: %d model(s) kept decls hold not loaded: the resource find-or-load is unavailable on this build; "
               "they are loaded per map", phase, r.skipped);
    if (r.map_owned) me_log("%s: %d model(s) constructed on the map heap left to the map", phase, r.map_owned);
    if (n > r.skipped + r.map_owned)
        me_log("%s: %d model(s) kept decls hold loaded for the session while their bundles serve them (%d new, %d "
               "loaded again: a default or a map heap's; %d still a default, %d faulted)%s%s%s%s%s", phase,
               r.loaded + r.reloaded, r.loaded, r.reloaded, r.failed, r.faulted, r.first[0] ? ": " : "", r.first,
               strlen(r.first) + 40 >= sizeof r.first ? ", ..." : "", r.bad[0] ? "; still a default: " : "", r.bad);
    busy = 0;
    if (named) {
        me_report_holds(phase, &h);
        *raised = h.raised != 0;
    }
    return standalone;
}

/* A newly promoted declaration can supply roots for the next pass. */
static int me_raise_holds(const char *phase)
{
    sh_modserve_holds h;
    if (!g_res_head) return 0;
    if (!sh_modserve_holds_raise(g_res_head, &h)) {
        me_log("%s: resource lists could not be walked; what kept decls hold was not checked", phase);
        return 1;
    }
    me_report_holds(phase, &h);
    return h.raised != 0;
}

/* Keep what kept objects loaded or looked up (sh_modserve_attrib_close):
 * after every keep by pass or by name, and before the Play level load's
 * purge, which `forget` marks. */
static int me_keep_attrib(const char *phase, int forget)
{
    sh_modserve_attrib a;
    if (!g_res_head || !me_tracks_loads()) return 0;
    if (!sh_modserve_attrib_close(g_res_head, forget, &a)) {
        me_log("%s: resource lists could not be walked; what kept objects load was not checked", phase);
        return 1;
    }
    if (!g_attrib_checked) {
        g_attrib_checked = 1;
        if (!a.pairs)
            me_log("%s: the resource load hook saw no load inside another since it was installed; what kept objects "
                   "load is kept only by name", phase);
        else me_log("%s: resource load attribution live (%u load(s) and lookup(s) inside another recorded, %u kept)",
                    phase, a.pairs, a.kept);
    }
    if (a.overflow)
        me_log("%s: more loads were recorded than the product keeps track of; some of what kept objects loaded may "
               "not be kept", phase);
    {
        char left[300];
        unsigned n = sh_modserve_left_to_map(left, sizeof left);
        if (n)
            me_log("%s: %u keep(s) left at level 1 because the map's heap holds what their load allocated (the next "
                   "load recreates them): %s%s", phase, n, left, strlen(left) + 40 >= sizeof left ? ", ..." : "");
    }
    if (a.raised || a.raised_at_load)
        me_log("%s: %u resource(s) kept objects loaded or looked up kept for the session with them (%u as they "
               "loaded; %u followed from %u recorded pair(s), %u kept)%s%s%s", phase, a.raised + a.raised_at_load,
               a.raised_at_load, a.followed, a.pairs, a.kept, a.first[0] ? ": " : "", a.first,
               strlen(a.first) + 40 >= sizeof a.first ? ", ..." : "");
    return a.raised || a.raised_at_load || a.overflow;
}

static void me_keep_resources(const char *phase, int forget)
{
    int raised, standalone = me_hold_models(phase, &raised);
    if (raised < 0) raised = me_raise_holds(phase);
    if (g_mark_depth && !forget) return;
    if (standalone) {
        int attributed = me_keep_attrib(phase, 0);
        if (!raised && !attributed && !forget) return;
        /* Promoted declarations can now keep named resources of their own. */
        if (raised || attributed) (void)me_raise_holds(phase);
    }
    (void)me_keep_attrib(phase, forget);
}

static void me_close_watermark(me_closure *c, const char *phase, const char *what)
{
    if (c->counted) g_mark_depth--;
    if (c->mark.ok) {
        sh_modserve_raised raised;
        int ok = sh_modserve_watermark_raise(g_res_head, &c->mark, &raised);
        c->stable = ok && !raised.created;
        if (ok && raised.created)
            me_log("%s: %u resource(s) the %s created kept for the session, as at boot (%u new, %u lists): %s", phase,
                   raised.raised, what, raised.created, raised.lists, raised.summary);
        else if (!raised.lists) me_log("%s: resource lists could not be walked after the %s; not kept", phase, what);
    }
    sh_modserve_watermark_free(&c->mark);
    if (!g_mark_depth && !me_lookups_close(phase, what)) c->stable = 0;
}

static void me_closure_end(me_closure *c, const char *phase, const char *what)
{
    me_close_watermark(c, phase, what);
    if (!g_mark_depth) me_keep_resources(phase, 0);
}

static void me_reparse_early(const char *phase, int in_heap);
static void me_reload_ungated_ex(const char *phase, int in_heap, int preview_surfaces);
static void me_reload_ungated(const char *phase, int in_heap);

static int me_run_plan(sh_modserve_plan *plan, const char *phase)
{
    sh_process_heap_scope heap = { 0 };
    sh_modserve_engine_ops ops = g_ops;
    int render_sync = 0, *outer = t_plan_sync;
    ops.context = &render_sync;
    int ready = -1;
    if (!sh_process_heap_enter(&g_heap, &heap)) { me_log("%s: process heap scope unavailable; nothing registered", phase); return -1; }
    g_reparse_phase = phase;
    t_plan_sync = &render_sync;
    __try { ready = sh_modserve_plan_run(plan, &ops, phase); }
    __finally {
        t_plan_sync = outer;
        if (!sh_process_heap_leave(&heap)) { me_log("%s: process heap scope did not balance", phase); ready = -1; }
    }
    return ready;
}

/* Runs a plan inside process heap 0 (decl objects outlive every map) after applying the bundles' requirements.
 * Outside a watermark, the steps an editor row needs run first inside one (sh_modserve_plan_split) so what they
 * create is kept; the rest runs after, at the engine's own level. */
static int me_run(sh_modserve_plan *plan, const char *phase)
{
    sh_modserve_gates gates;
    if (!g_bound) { me_log("%s: decl registry unavailable on this build", phase); return -1; }
    if (plan->count) {
        sh_modserve_requirements_apply(me_gate_ops(), phase, &gates);
        sh_modserve_plan_block_unmet(plan, &gates);
    }
    if (!g_mark_depth && plan->count) {
        sh_modserve_plan kept, rest;
        int n = sh_modserve_plan_split(plan, &kept, &rest);
        if (n > 0) {
            me_closure c;
            int ra = -1, rb = 0, part = g_refresh_part, saved_preview = t_editor_preview_pass;
            int preview_scope = sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_EDITOR && me_bind_blacklist_scope();
            me_closure_begin(&c);
            __try {
                if (preview_scope) t_editor_preview_pass = 1;
                g_refresh_part = SH_MODSERVE_PART_EDITOR;
                ra = me_run_plan(&kept, phase);
                g_refresh_part = part;
                me_closure_end(&c, phase, "decls editor rows need");
                if (preview_scope) me_reload_ungated_ex(phase, 0, 1);
            } __finally {
                g_refresh_part = part;
                t_editor_preview_pass = saved_preview;
            }
            sh_modserve_plan_merge_ready(plan, &kept);
            if (rest.count) {
                (void)sh_modserve_plan_block_failed_needs(&rest);
                rb = me_run_plan(&rest, phase);
                sh_modserve_plan_merge_ready(plan, &rest);
            } else {
                /* The early shadows and gated reloads a pass's sources hook
                 * runs belong to no row: outside the watermark. */
                me_reparse_early(phase, 0);
                me_reload_ungated(phase, 0);
            }
            sh_modserve_plan_free(&kept);
            sh_modserve_plan_free(&rest);
            return ra < 0 || rb < 0 ? -1 : ra + rb;
        }
    }
    return me_run_plan(plan, phase);
}

static int me_in_play(void);

/* Set while sh_modserve_play_begin runs. The editor already reads as playing there: EditorSaveAndPlay sets the
 * deactivate reason and the session clears the active byte frames before the map is converted. No entity of the
 * level has loaded yet, so a listed build is still registered then, as a map load registers it. */
static int g_play_entry;

/* Where an activation can run: the main thread, the registry bound, a map open, and no Play already running. */
static int me_can_activate(void)
{
    return me_on_main() == 1 && g_bound && sh_modserve_scope_map_open() && (g_play_entry || me_in_play() != 1);
}

/* 1 during SnapMap Play, 0 otherwise, -1 unknown. */
int sh_modserve_engine_in_play(void)
{
    return me_in_play();
}

int sh_modserve_engine_set_cvar(const char *cvar, const char *value)
{
    return gate_set(NULL, cvar, value) == SH_MODSERVE_GATE_SET;
}

/* Stock snapEdit_logicHangTimeLimitSec (1.0s) aborts Play with "Error in map
 * logic detected" whenever synchronous frame-1 decl, model, perk or sound loads
 * exceed one second of wall time. snapEdit_actionActivationFrameLimit (500)
 * still stops genuine synchronous infinite action loops immediately. */
static void me_ensure_play_hang_limit(void)
{
    char *cur = NULL;
    if (!gate_read(NULL, "snapEdit_logicHangTimeLimitSec", &cur) || !cur) return;
    double v = atof(cur);
    free(cur);
    if (v >= 0.99 && v <= 1.01)
        (void)gate_set(NULL, "snapEdit_logicHangTimeLimitSec", "15");
}

void sh_modserve_play_begin(void)
{
    int on_main;
    sh_modhud_scene_play_begin();
    sh_modscene_place_play_begin();
    on_main = me_on_main();
    if (on_main == 1) me_ensure_play_hang_limit();
    /* Companions first: Play precedes every spawn burst of the session
     * and does not parse the map again, so the map gate alone
     * misses a mod installed since the last map load. */
    if (on_main == 1) (void)sh_companions_ensure("play");
    /* Map scope: entities placed since the load or the last save may list a
     * bundle (a mod's build, or the composition of the DOOM content the map
     * places). Its decls are registered as a map load registers them, before
     * the level loads its entities: Play enters lifecycle state 2 only after
     * the map is converted, and a decl no source names is not found before
     * that (an animWeb reads "has no nodes", a material parses to its
     * default). The listing may have been set by a path that only applied it
     * (a save), so what decides is whether a listed build was ever activated,
     * not whether this reading changed the listing. */
    if (on_main == 1) {
        int changed;
        g_play_entry = 1;
        changed = sh_modserve_scope_source(SH_MODSERVE_AT_PLAY);
        if (changed > 0 || g_placement_partial || sh_modserve_scope_activation_owed())
            (void)sh_modserve_scope_activate("play");
        else if (me_can_activate()) {
            /* Switching from the editor catalog back to placed units can
             * change the conductor and encounters before the final listing
             * comparison. Apply those bytes even on a repeat Play. */
            sh_modserve_diff diff;
            sh_modserve_last_diff(&diff);
            if (diff.pending) (void)sh_modserve_scope_apply("play");
        }
        g_play_entry = 0;
    }
    /* Mod scripts: the mods this Play declares (the listing just set) are
     * prepared before its spawns, and the companions' pass arms the spawn
     * chain for them when they need it. */
    if (on_main == 1) {
        sh_script_hooks_gate(SH_SCRIPT_GATE_PLAY);
        if (sh_script_hooks_open()) (void)sh_companions_ensure("play scripts");
    }
    /* Clip events: the rows this Play's mods add to their own clips (clip_events.h), by name. */
    if (on_main == 1) sh_clip_events_play_begin();
    /* Attachment tags: the tag info this Play's mods give for their own attachments (attach_tags.h), by name. */
    if (on_main == 1) sh_attach_tags_play_begin();
    /* The sync clock: a mod demon's syncs on the player's animation clock in a Play that serves mods (sync_clock.h). */
    if (on_main == 1) sh_sync_clock_play_begin();
    if (on_main == 1) sh_phase_sync_play_begin();
    if (on_main == 1) sh_pose_driver_play_begin();
    if (on_main == 1) sh_ai_gore_play_begin();
    /* Keep editor dependencies and forget edges to resources this level load will purge. */
    if (on_main == 1 && g_bound) {
        if (sh_modserve_active()) me_keep_resources("play", 1);
        else (void)me_keep_attrib("play", 1);
    }
    if (!sh_modserve_requirements_held()) return;
    if (on_main != 1) {
        me_log("play: requirements not re-checked (%s)", on_main ? "the main thread is unknown" : "not on the main thread");
        return;
    }
    sh_modserve_requirements_check(me_gate_ops(), "play", NULL);
}

static unsigned char me_probe_hook(void *self, const char *path, void *a, void *b, void *c, void *d, uint64_t quiet)
{
    int ours = 0;
    unsigned char r;
    if (me_tracks_content() && path && (sh_modserve_active() || sh_direct_actor_key(path)))
        ours = sh_modserve_probe_claims(path);
    r = g_probe_orig(self, path, a, b, c, d, ours ? ((quiet & ~(uint64_t)0xff) | 1u) : quiet);
    return r ? r : (unsigned char)(ours ? 1 : 0);
}

/* Records every resource the engine's lookup returns on the main thread while a pass is open
 * (sh_modserve_lookups_note); one returned inside a load is attributed to that load and kept at once when the
 * load is a kept object's. */
static void *me_lookup_hook(void *list, const char *name, uint64_t quiet)
{
    void *r = g_lookup_orig(list, name, quiet);
    if (!me_tracks_content()) return r;
    if (!r) sh_modserve_preview_miss();
    if (r && (sh_modserve_lookups_recording() || sh_modserve_attrib_depth()) && me_on_main() == 1) {
        if (sh_modserve_lookups_recording()) sh_modserve_lookups_note(r);
        sh_modserve_attrib_found(r);
    }
    return r;
}

/* The heap a load on the main thread allocates from with heap -1: the top of
 * idMemLocal's 32-entry stack (ids at +0x44, depth at +0xC4), else 0, as
 * the allocator decides (VK 0x140328530). -1 when it cannot be read. */
static int me_heap_now(void)
{
    const unsigned char *self;
    int depth, id = 0;
    if (!g_heap.get) return -1;
    __try {
        self = (const unsigned char *)g_heap.get();
        if (!self) return -1;
        depth = *(const int *)(self + 0xc4);
        if (depth >= 1 && depth <= 32) id = *(const int *)(self + 0x44 + (depth - 1) * 4);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
    return id;
}

/* A load of a resource the product keeps, run with a map's heap selected,
 * runs in process heap 0 (sh_modserve_kept_load_moves): what it allocates
 * lives as long as the kept object. Named once per resource, at most 16. */
static void me_kept_load_note(const void *res, int moved)
{
    static const void *seen[16];
    static int nseen;
    char name[160];
    int i;
    for (i = 0; i < nseen; ++i) if (seen[i] == res) return;
    if (nseen >= (int)(sizeof seen / sizeof seen[0])) return;
    seen[nseen++] = res;
    name[0] = 0;
    __try {
        const char *n = *(const char *const *)((const unsigned char *)res + SEDEF_NAME_OFF);
        if (n) strncpy_s(name, sizeof name, n, _TRUNCATE);
    } __except (EXCEPTION_EXECUTE_HANDLER) { name[0] = 0; }
    if (moved)
        me_log("kept resource '%s' loaded again with a map heap selected; loaded in process heap 0, which keeps "
               "what it allocates as long as the resource", name);
    else
        me_log("kept resource '%s' loaded again with a map heap selected and process heap 0 unavailable; what it "
               "allocates is released with the map", name);
}

/* Tracks the engine's load nesting on the main thread: a load opened inside another is that one's (a load
 * materializes what its resource uses), so the pair is recorded and a kept parent keeps the child, raised when
 * its own load returns because a failed load reconstructs the object at level 1. The depth is restored however
 * the load leaves. */
static void me_load_hook(void *res)
{
    int depth, kept = 0, heap, moved = 0;
    sh_process_heap_scope scope;
    if (!me_tracks_loads() || me_on_main() != 1) { g_load_orig(res); return; }
    heap = me_heap_now();
    memset(&scope, 0, sizeof scope);
    int held = sh_modserve_kept_load_moves(res, heap);
    int editor = g_editor && g_editor[ED_ACTIVE_OFF];
    if (held || (g_editor_pass_done && (editor || me_in_play() == 1) &&
                 sh_modserve_temporary_load_moves(res, heap, editor))) {
        moved = sh_process_heap_enter(&g_heap, &scope);
        if (held) me_kept_load_note(res, moved);
        if (moved) heap = 0;
    }
    depth = sh_modserve_attrib_enter(res, heap, &kept);
    sh_modserve_preview preview;
    int observe = me_tracks_content() && g_lookup_orig && g_resource_excluded && g_image_excluded && me_editor_preview_active();
    if (observe) {
        sh_modserve_preview_begin(&preview);
        preview.prefetch = !preview.parent && !g_mark_depth && editor && !g_play_entry;
    }
    __try { g_load_orig(res); }
    __finally {
        if (observe) sh_modserve_preview_end(&preview, res,
            !AbnormalTermination() && !(((unsigned char *)res)[RES_STATE_OFF] & 7));
        sh_modserve_attrib_leave(depth);
        if (moved && !sh_process_heap_leave(&scope)) me_log("kept resource reload: heap scope did not balance");
    }
    if (kept) (void)sh_modserve_attrib_keep(res);
}

static void me_bind_load(void)
{
    void *tramp;
    if (g_load_orig || !g_load_sig_ok) return;
    tramp = sh_prepare_detour_sig(&g_load_sig, (void *)me_load_hook, LOAD_STOLEN);
    if (!tramp) {
        me_log("resource load detour refused; what kept objects load is kept only by name");
        g_load_sig_ok = 0;
        return;
    }
    g_load_orig = (generic_load_fn)tramp;
    if (sh_commit_detour(tramp) != B2_PATCH_OK) {
        if (sh_uninstall_detour(tramp)) g_load_orig = NULL;
        g_load_sig_ok = 0;
        me_log("resource load detour commit failed; what kept objects load is kept only by name");
        return;
    }
    me_log("resource load hook installed (rva 0x%X, %d-byte window)", g_load_sig.rva, LOAD_STOLEN);
}

static void me_bind_lookup(void)
{
    void *tramp;
    if (g_lookup_orig || !g_lookup_sig_ok) return;
    tramp = sh_prepare_detour_sig(&g_lookup_sig, (void *)me_lookup_hook, LOOKUP_STOLEN);
    if (!tramp) {
        me_log("resource lookup detour refused; what a mod pass looks up is kept only by name");
        g_lookup_sig_ok = 0;
        return;
    }
    g_lookup_orig = (lookup_fn)tramp;
    if (sh_commit_detour(tramp) != B2_PATCH_OK) {
        if (sh_uninstall_detour(tramp)) g_lookup_orig = NULL;
        g_lookup_sig_ok = 0;
        me_log("resource lookup detour commit failed; what a mod pass looks up is kept only by name");
        return;
    }
    me_log("resource lookup hook installed (rva 0x%X, %d-byte window)", g_lookup_sig.rva, LOOKUP_STOLEN);
}

static void me_bind_probe(void)
{
    void *tramp;
    if (g_probe_orig || !g_probe_sig_ok) return;
    tramp = sh_prepare_detour_sig(&g_probe_sig, (void *)me_probe_hook, PROBE_STOLEN);
    if (!tramp) { me_log("existence probe detour refused; new decl identities cannot load"); g_probe_sig_ok = 0; return; }
    g_probe_orig = (probe_fn)tramp;
    if (sh_commit_detour(tramp) != B2_PATCH_OK) {
        if (sh_uninstall_detour(tramp)) g_probe_orig = NULL;
        g_probe_sig_ok = 0;
        me_log("existence probe detour commit failed; new decl identities cannot load");
        return;
    }
    me_log("existence probe hook installed (rva 0x%X, %d-byte window)", g_probe_sig.rva, PROBE_STOLEN);
}

/* An empty library can acquire its first files during a native paste.
 * Bind once alongside the rest of the provider on the startup worker.
 * Placement must only enable the already bound observers. */
static void me_bind_resources(void)
{
    double start = me_now_ms();
    me_bind_lookup();
    double lookup = me_now_ms();
    me_bind_load();
    double load = me_now_ms();
    (void)me_bind_blacklist_scope();
    double scope = me_now_ms();
    me_bind_probe();
    me_log("resource setup timings lookup=%.2f load=%.2f scope=%.2f probe=%.2f tracking=%s",
           lookup-start, load-lookup, scope-load, me_now_ms()-scope, me_tracks_content() ? "active" : "idle");
}

static void me_enable_resource_tracking(void)
{
    sh_modserve_stats st;
    if (me_tracks_content()) return;
    sh_modserve_get_stats(&st);
    int request = sh_modserve_tracking_needed(st.files, sh_modserve_has_actor_rows(), g_editor_pass_done);
    if (request) InterlockedOr(&g_resource_tracking, request);
}

static void *me_clean(const sig_result *r, size_t n, const char *name)
{
    size_t i;
    for (i = 0; i < n; ++i)
        if (r[i].name && !strcmp(r[i].name, name) && r[i].status == SIG_OK) return (void *)r[i].addr;
    return NULL;
}

/* Main-thread resource reads, editor and map passes drain pending string updates. */
static void me_index_changed(void)
{
    sh_companions_refresh();   /* the companion table follows the index at the next gate or owner spawn */
    if (sh_modserve_strings_unchanged()) (void)sh_strids_scope_check();
    else sh_strids_request_refresh();
    if (me_on_main() == 1) (void)sh_strids_refresh_pending();
}

static void me_console_line(const char *line) { sh_printf("%s\n", line); }

int sh_modserve_install(const sig_result *results, size_t count, const uint8_t *module_base)
{
    size_t i;
    sh_modserve_set_console(me_console_line);
    /* Boot reads use me_boot_serve until the full ledger is ready. */
    sh_modserve_set_index_listener(me_index_changed);
    g_ctor = (str_ctor_fn)me_clean(results, count, "IdStrCtor");
    g_dtor = (str_dtor_fn)me_clean(results, count, "IdStrDtor");
    g_anchor = (const unsigned char *)me_clean(results, count, "DeclRegistryAnchor");
    g_type = (type_fn)me_clean(results, count, "DeclTypeByName");
    g_register = (register_fn)me_clean(results, count, "DeclRegisterFile");
    g_source = (source_fn)me_clean(results, count, "DeclSourceFind");
    g_decl = (find_decl_fn)me_clean(results, count, "DeclFind");
    g_pure_decl = (source_fn)me_clean(results, count, "DeclPureFind");
    g_generic_load = (generic_load_fn)me_clean(results, count, "ResourceGenericLoad");
    /* Optional: without it the held models are loaded only when the engine has created them. */
    g_materialize = (materialize_fn)me_clean(results, count, "ResourceMaterialize");
    for (i = 0; i < count; ++i) {
        if (results[i].status == SIG_OK && results[i].name && !strcmp(results[i].name, "ResourceExcluded"))
            g_resource_excluded_sig = results[i];
        if (results[i].status == SIG_OK && results[i].name && !strcmp(results[i].name, "ImageExcluded"))
            g_image_excluded_sig = results[i];
    }
    /* Requirements: optional, so a build without them still registers every
     * bundle that needs none. */
    g_cvar_set = (cvar_set_fn)me_clean(results, count, "CvarSetString");
    g_buffer_cmd = (buffer_cmd_fn)me_clean(results, count, "BufferCommandText");
    g_cmdsys = sh_resolve_cmdsys(results, count, module_base);
    g_cvar_slot = (const void *)glb_resolve(module_base, "cvar_system_slot", NULL);
    sh_strids_set_language_reader(me_language);
    g_last_error = (const char *)glb_resolve(module_base, "last_error_msg", NULL);
    if (!g_main_thread_at) g_main_thread_at = (const uint8_t *)glb_resolve(module_base, "main_thread_id", NULL);
    g_render_system = (sh_render_system *const *)glb_resolve(module_base, "render_system_slot", NULL);
    g_res_head = (const void *)glb_resolve(module_base, "decl_resource_head", NULL);
    g_editor = (const unsigned char *)glb_resolve(module_base, "editor_singleton", NULL);
    /* The resource lock: every list walk here and in modserve.c holds it. */
    g_res_lock = (void *)glb_resolve(module_base, "resource_lock", NULL);
    sh_modserve_set_resource_lock(g_res_lock);
    if (!g_res_lock) me_log("resource lock unresolved; the resource lists are walked without it");
    /* The editor's type-info cache: the default trees of the rows a mod
     * registers after the game built it come from the product (modtypeinfo.c). */
    sh_modtypeinfo_install(results, count, module_base);
    /* The served-bytes ledger: complete only when nothing was served before this point. */
    {
        sh_modserve_stats st;
        sh_modserve_get_stats(&st);
        sh_modledger_set_complete(st.opens_served == 0);
        sh_modserve_set_serve_listener(me_serve_listener);
        me_log("served-bytes ledger bound (%s)", st.opens_served ? "the provider served files before it; a held name "
               "with no record is refreshed rather than trusted" : "every serve of the session is recorded");
    }
    g_bound = g_ctor && g_dtor && g_anchor && g_type && g_register && g_source && g_decl && g_generic_load &&
              sh_process_heap_bind(&g_heap, results, count, module_base) && g_main_thread_at;
    /* Runtime string passes grow the game's string table in its process heap (strids.h). */
    if (g_heap.get || sh_process_heap_bind(&g_heap, results, count, module_base)) sh_strids_set_process_heap(&g_heap);
    for (i = 0; i < count; ++i)
        if (results[i].name && !strcmp(results[i].name, "DeclResourceProbe") && results[i].status == SIG_OK) {
            g_probe_sig = results[i];
            g_probe_sig_ok = 1;
        }
    for (i = 0; i < count; ++i)
        if (results[i].name && !strcmp(results[i].name, "ResourceLookup") && results[i].status == SIG_OK) {
            g_lookup_sig = results[i];
            g_lookup_sig_ok = 1;
        }
    for (i = 0; i < count; ++i)
        if (results[i].name && !strcmp(results[i].name, "ResourceGenericLoad") && results[i].status == SIG_OK) {
            g_load_sig = results[i];
            g_load_sig_ok = 1;
        }
    if (!g_bound) me_log("decl registration unavailable on this build (registry, heap scope or main thread unresolved)");
    if (!g_probe_sig_ok) me_log("existence probe unavailable (DeclResourceProbe is not a clean match)");
    if (!g_lookup_sig_ok)
        me_log("resource lookup unavailable (ResourceLookup is not a clean match); what a mod pass looks up is kept "
               "only by name");
    if (!g_cvar_set || !g_cvar_slot)
        me_log("bundle cvar requirements unavailable (%s unresolved); bundles that set a cvar are blocked",
               !g_cvar_set ? "CvarSetString" : "the cvar system");
    if (!g_buffer_cmd || !g_cmdsys)
        me_log("bundle requirement commands unavailable (%s unresolved); their lines are not run",
               !g_buffer_cmd ? "BufferCommandText" : "the command system");
    if (g_bound) {
        me_enable_resource_tracking();
        me_bind_resources();
    }
    return g_bound;
}

/* Reloads the shadows the engine parsed from its own bytes before the provider existed
 * (sh_modserve_each_unopened_shadow): each parsed one is loaded again as op_load does for a new identity, so the
 * load reads the bundle's bytes; an unparsed one is left for the provider. Main thread, inside process heap 0. */
typedef struct me_reparse {
    int render_sync;
    sh_modledger_tally tally;   /* per type, for the log (copies the type: dependents pass a stack buffer) */
    double parse_ms;
    int reparsed, through_provider, failed, faulted, pending, skipped, restored;
    int surfaces;               /* surfaces offered and left alone (sh_modserve_is_surface) */
    const void **editor_roots;  /* parsed editor rows rebound in this batch */
    size_t root_count, root_cap;
    int inherited;              /* reparsing because the native parent changed */
    int observe, reasons[12], misses, temporary;
} me_reparse;

static void me_editor_root(me_reparse *r, const void *row)
{
    if (r->root_count == r->root_cap) {
        size_t cap = r->root_cap ? 2 * r->root_cap : 16;
        const void **v = realloc(r->editor_roots, cap * sizeof *v);
        if (!v) { r->failed++; me_log("could not retain a rebound editor declaration"); return; }
        r->editor_roots = v;
        r->root_cap = cap;
    }
    r->editor_roots[r->root_count++] = row;
}

/* Every in-place load keeps the resource's lifetime: ResourceGenericLoad's failure path reconstructs the object
 * (ResourceReconstruct, VK 0x1416c67f0) and idResource's constructor (VK 0x1416c5580) writes level 1 or 2, so a
 * permanent decl that failed a re-parse would be destroyed by the next map unload. */
static void me_load_in_place(unsigned char *d, const char *what, const char *type, const char *name)
{
    unsigned was = 0, left;
    d[RES_STATE_OFF] = (unsigned char)(d[RES_STATE_OFF] & ~3);
    left = sh_modserve_load_keep_lifetime(d, g_generic_load, &was);
    if (left != was)
        me_log("%s: %s '%s' kept at lifetime %u (the load left %u)", what, type, name, was, left);
}

/* GridLoadModule constructs new templates, but Materialize can return the
 * old declaration and collision objects by name. Refresh only held private
 * objects, in process heap 0, before the replacement wrapper borrows them. */
int sh_modserve_refresh_module(const char *name, void *decl, void *world, void *floor)
{
    unsigned char *objects[] = { decl, world, floor };
    int ready = 0, ok = 0;
    sh_process_heap_scope heap = {0};
    me_closure keeper = {0};
    if (!g_bound || !g_generic_load || !name || !decl || me_on_main() != 1 || me_in_play() != 0 ||
        _strnicmp(name, "maps/modules/mods/", 18)) return 0;
    for (int i = 0; i < 3; i++) {
        unsigned char *r = objects[i];
        if (!r) continue;
        const char *key = *(const char **)(r + ME_RES_NAME);
        if (!key || (!i ? _stricmp(key, name) : _strnicmp(key, "maps/modules/mods/", 18)) ||
            *(const unsigned *)(r + RES_LIFETIME_OFF) != 4 || !sh_modserve_keepable(r)) return 0;
    }
    if (!me_render_reload_ready(&ready, "module refresh") || !sh_process_heap_enter(&g_heap, &heap)) return 0;
    __try {
        if (!g_mark_depth) {
            me_closure_begin(&keeper);
            if (!keeper.mark.ok) __leave;
        }
        char before[ERROR_TEXT_MAX];
        for (int i = 0; i < 3; i++) {
            unsigned char *r = objects[i];
            if (!r || (i == 2 && r == world)) continue;
            const char *type = i ? "collisionModel" : "snapModule";
            me_error_text(before, sizeof before);
            me_load_in_place(r, "module refresh", type, name);
            if ((r[RES_STATE_OFF] & 3) || me_refused(before, type, name) || !sh_modserve_keep(r)) __leave;
        }
        ok = 1;
    } __finally {
        if (keeper.counted) me_closure_end(&keeper, "module refresh", "module resources");
        if (!sh_process_heap_leave(&heap)) ok = 0;
    }
    return ok;
}

/* Reloading a held weapon can expand an omitted family to every named stock bit.
 * A fresh declaration inherits the parent's family or starts at NONE. Preserve an
 * explicit all-bits value and recover only the omitted field from the effective text. */
static void me_weapon_family_after_reload(unsigned char *decl, const char *request)
{
    uint32_t *family = (uint32_t *)(decl + SH_WF_DECL_FAMILY_OFF);
    unsigned char *bytes = NULL;
    size_t len = 0;
    if (*family != UINT16_MAX) return;
    int served = sh_modserve_open(request, &bytes, &len);
    if (served < 0) return;
    if (!served) {
        char sha[SH_MB_HASH_HEX + 1];
        unsigned long long size;
        if (sh_modstock_identify(request, sha, &size) != SH_MB_STOCK_OK ||
            sh_modstock_read(request, sha, &bytes, &len) != SH_MB_STOCK_OK) return;
    }
    char *parent = sh_mr_weapon_family_parent((const char *)bytes, len);
    HeapFree(GetProcessHeap(), 0, bytes);
    if (parent) {
        void *base = NULL;
        unsigned state = 0;
        if (!*parent) *family = UINT32_MAX;
        else if (me_decl_held("weapon", parent, 0, &base, &state, NULL) == 1 && !(state & 3))
            *family = *(const uint32_t *)((const unsigned char *)base + SH_WF_DECL_FAMILY_OFF);
        free(parent);
    }
}

/* Entity definitions name their parent. Resolve it without constructing a default.
 * Editor-definition inheritance already runs through me_editor_children. */
static int me_palette_parent(const void *entity, const void **parent)
{
    const unsigned char *d = entity;
    const char *name = *(const char *const *)(d + 0x58);
    *parent = NULL;
    if (!name || !*name) return 1;
    void *manager = *(void *const *)(d + ME_RES_LIST);
    if (!manager || !g_pure_decl) return 0;
    *parent = g_pure_decl(manager, name);
    return *parent != NULL;
}

static int me_palette_check_row(const void *d, const char *name, const char *inherit)
{
    void *found = NULL;
    if (me_decl_held("snapEditorEntityDef", name, 0, &found, NULL, NULL) != 1 ||
        found != d || !sh_modserve_palette_reference(found, 0) || !me_palette_entity(d, inherit, 0)) return 0;
    /* A parent's edit also invalidates the default tree of its dependent target. */
    sh_modtypeinfo_decl_changed("entityDef", inherit);
    return 1;
}

/* Mark before the actual load. A refusal, restoration or exception can also
 * have released a reference held by the old row. No reparse means no mark. */
static void me_palette_mark_decl(const char *type, const void *decl)
{
    int editor = !_stricmp(type, "snapEditorEntityDef"), marked;
    if (!editor && _stricmp(type, "entityDef")) return;
    void *palette = sh_timeline_tile_palette();
    if (!palette) return;
    if (t_in_palette_before_build) {
        /* Only a reparse of a live dependency prevents an addition. A new
         * editor declaration is expected to be absent from the old index. */
        if (g_palette_rows && sh_tl_rows_mark(g_palette_rows, palette, decl, 0)) t_palette_changed = 1;
        return;
    }
    marked = me_on_main() == 1 ? sh_tl_rows_mark(g_palette_rows, palette, decl, editor) : -1;
    /* Without an index the dirty bit already forces a full rebuild.
     * A partial index must also prevent an incremental attempt. */
    if (marked < 0 && g_palette_rows) InterlockedExchange(&g_palette_wanted, 1);
    if (marked) InterlockedExchange(&g_palette_reparse_dirty, 1);
}

static int me_reparse_one(void *context, const char *type, const char *name, const char *request, const char *bundle_id)
{
    me_reparse *r = (me_reparse *)context;
    char before[ERROR_TEXT_MAX];
    int result = 0;
    /* An unchanged surface still needs the SDK route if the engine parsed its original graph during startup. */
    int product_route = sh_overrides_enemy_route_pending(request);
    if (request && !r->inherited && !product_route && sh_modserve_is_surface(request)) { r->surfaces++; return 1; }
    me_error_text(before, sizeof before);
    __try {
        void *decl = NULL;
        unsigned char *d;
        unsigned state, lifetime;
        char *model = NULL, *why = NULL;
        if (me_decl_held(type, name, 0, &decl, &state, &lifetime) != 1) return 0;
        d = (unsigned char *)decl;
        if (state & 2) { r->pending++; return 0; }   /* not parsed yet: the provider will serve it */
        if (r->observe) {
            int misses = 0;
            int match = sh_modserve_preview_matches(request, d, &misses);
            r->reasons[1 - match]++;
            if (misses) ++r->misses;
            if (lifetime != 4) ++r->temporary;
            /* A lookup miss alone is common when creating a new editor
             * definition. Only a matcher refusal can change with these
             * two settings. A failed child also vetoes reuse. */
            if (match == 1 && lifetime == 4 && !(state & 7) && !r->inherited && !product_route &&
                sh_modserve_placement_active()) return 1;
        }
        /* A permanent decl served the game's own bytes: a re-parse would only
         * rebind it to decls a pass may have created at level 1, which the
         * next map unload frees under it (the menu collectibles' unlockModels). */
        if (lifetime == 4 && !r->inherited && !product_route && sh_modserve_is_restore(request) == 1) {
            me_log("reparse: %s '%s' (%s) left as the game parsed it: permanent, and its bundle serves the game's own "
                   "bytes", type, name, bundle_id);
            return 1;
        }
        /* An animWeb naming a model the engine cannot find would come out of
         * its parse empty (its nodes freed first, nothing rebuilt): the
         * game's own web stays. */
        if (!_stricmp(type, "animWeb") && sh_modserve_animweb_check(request, &g_ops, &model) == 1) {
            why = sh_textf("it names the model %s, which SnapMap cannot load",
                           model ? model : "");
            (void)sh_modserve_withdraw(request, type, name, why ? why : "it names a model SnapMap cannot load");
            free(why);
            free(model);
            r->skipped++;
            return 1;
        }
        free(model);
        {
            int refused;
            if (!me_render_reload_ready(&r->render_sync, "decl reparse")) return 0;
            /* Its default tree follows the bytes it is parsed from: the build the open map serves. */
            sh_modtypeinfo_decl_changed(type, name);
            me_palette_mark_decl(type, d);
            double started = me_now_ms();
            me_load_in_place(d, "reparse", type, name);
            r->parse_ms += me_now_ms() - started;
            state = d[RES_STATE_OFF];
            refused = me_refused(before, type, name);
            if (!refused && !(state & 3) && !_stricmp(type, "weapon"))
                me_weapon_family_after_reload(d, request);
            r->reparsed++;
            (void)sh_modledger_tally_add(&r->tally, type, name);
            if (sh_modserve_open_count(request) > 0) r->through_provider++;
            if ((state & 1) || refused) {
                r->failed++;
                me_log("reparse: %s '%s' (%s) failed to parse the bundle's bytes (state 0x%02x)%s%s", type, name,
                       bundle_id, state, refused ? ": " : "", refused ? g_refusal : "");
                /* The bundle's bytes stop being served and the engine parses
                 * its own again, so the decl is whole. */
                {
                    /* The engine's first line of its refusal, whole. */
                    const char *src = refused ? g_refusal : "";
                    size_t fl = strcspn(src, "\r\n");
                    why = sh_textf("the game could not read it%s%.*s",
                                   fl ? ": " : "", (int)fl, src);
                }
                if (sh_modserve_withdraw(request, type, name, why ? why : "the game could not read it") == 2) {
                    me_load_in_place(d, "restore", type, name);
                    r->restored++;
                }
                free(why);
                why = NULL;
            }
            if (!r->inherited && !(d[RES_STATE_OFF] & 3) && !_stricmp(type, "snapEditorEntityDef"))
                me_editor_root(r, d);
        }
        result = 1;
    } __except (me_fault_filter(GetExceptionCode())) {
        me_log_fault("reparse", type, name, before);
        r->faulted++;
        result = 1;   /* not offered again */
    }
    return result;
}

typedef struct me_editor_tree {
    sh_decl_parent_row *rows;
    me_closure *keeper;
    size_t count, cap;
    int oom;
    me_reparse *batch;
} me_editor_tree;

static int me_editor_list(const char *class_name, void *context)
{
    (void)context;
    return class_name && !_stricmp(class_name, "idDeclSnapEditorEntity");
}

static void me_editor_collect(void *context, const char *class_name, void *resource, const char *name)
{
    me_editor_tree *t = context;
    const unsigned char *d = resource;
    (void)class_name;
    (void)name;
    if (t->oom || (d[RES_STATE_OFF] & 3)) return;
    if (t->count == t->cap) {
        size_t cap = t->cap ? 2 * t->cap : 128;
        sh_decl_parent_row *v = realloc(t->rows, cap * sizeof *v);
        if (!v) { t->oom = 1; return; }
        t->rows = v;
        t->cap = cap;
    }
    /* idDeclSnapEditorEntity derives from idDeclTypeInfo. Its parsed parent is at +0x58
     * in both 13954591 renderers. The type's own Parse resolves it in the same registry. */
    t->rows[t->count++] = (sh_decl_parent_row){d, *(const void *const *)(d + 0x58)};
}

static void me_editor_child(void *context, size_t index)
{
    me_editor_tree *t = context;
    const unsigned char *d = t->rows[index].resource;
    const char *name = *(const char *const *)(d + ME_RES_NAME);
    char *request = sh_textf("generated/decls/snapeditorentitydef/%s.decl", name);
    if (request) {
        if (t->keeper && !t->keeper->counted) me_closure_begin(t->keeper);
        (void)me_reparse_one(t->batch, "snapEditorEntityDef", name, request, "changed editor parent");
        free(request);
    } else t->oom = 1;
}

/* Native Parse copies inherited properties into each row. A stock row can already be
 * parsed before the mod index is published and never appear in that index at all. */
static void me_editor_children(me_reparse *r, const char *phase)
{
    me_editor_tree tree = {0};
    me_closure keeper;
    int own = !g_mark_depth;
    if (!r->root_count) return;
    tree.batch = r;
    int before = r->reparsed;
    memset(&keeper, 0, sizeof keeper);
    if (own) tree.keeper = &keeper;
    r->inherited = 1;
    __try {
        if (!sh_modserve_resource_each(g_res_head, me_editor_list, me_editor_collect, &tree) ||
            tree.oom || !sh_decl_reload_descendants(tree.rows, tree.count, r->editor_roots, r->root_count,
                                                     me_editor_child, &tree) || tree.oom) {
            r->failed++;
            me_log("%s: could not refresh all parsed editor descendants", phase);
        }
    } __finally {
        r->inherited = 0;
        free(tree.rows);
        free(r->editor_roots);
        r->editor_roots = NULL;
        r->root_count = r->root_cap = 0;
        if (keeper.counted) me_closure_end(&keeper, phase, "editor descendants");
    }
    if (r->reparsed > before)
        me_log("%s: reparsed %d held editor descendant(s) after their parents changed", phase, r->reparsed - before);
}

static int me_reparse_default(void *context, const char *request)
{
    char type[SH_MB_TYPE_CAP], *name = NULL;
    int done = sh_mb_logical_name(request, type, &name) && me_reparse_one(context, type, name, request, "Snapmap+");
    free(name);
    return done;
}

/* Inside process heap 0: from me_run's scope, or entered here. */
static void me_reparse_early(const char *phase, int in_heap)
{
    me_reparse r;
    sh_process_heap_scope heap = { 0 };
    double t0 = me_now_ms();
    int offered = 0, i;
    if (!g_bound || me_on_main() != 1 || me_rig_conflict(NULL, 0, 0)) return;
    memset(&r, 0, sizeof r);
    if (!in_heap && !sh_process_heap_enter(&g_heap, &heap)) {
        me_log("%s: early decls not re-parsed (process heap scope unavailable)", phase);
        return;
    }
    __try {
        offered = sh_overrides_repair_enemy_route(me_reparse_default, &r, &r.through_provider);
        if (!strcmp(phase, "editor"))
            offered += sh_overrides_repair_defaults(me_reparse_default, &r, &r.through_provider);
        r.observe = sh_modserve_placement_active() && (!strcmp(phase, "editor placement") ||
                    !strcmp(phase, "place in map") || !strcmp(phase, "prefab placement"));
        offered += !strcmp(phase, "map") ? sh_modserve_each_map_shadow(me_reparse_one, &r)
                                        : sh_modserve_each_unopened_shadow(me_reparse_one, &r);
        if (r.observe) me_log("%s: preview: exact=%d other=%d unknown=%d changed=%d denied=%d failed=%d both=%d multiple=%d misses=%d temporary=%d parse=%.1f elapsed=%.1f", phase,
            r.reasons[0],r.reasons[1],r.reasons[2],r.reasons[3],r.reasons[4],r.reasons[5],r.reasons[6],
            r.reasons[7]+r.reasons[8]+r.reasons[9]+r.reasons[10],r.misses,r.temporary,r.parse_ms,me_now_ms()-t0);
        r.observe = 0;
        me_editor_children(&r, phase);
    }
    __finally {
        if (!in_heap && !sh_process_heap_leave(&heap)) me_log("%s: early-decl re-parse heap scope did not balance", phase);
    }
    if (!r.reparsed && !r.faulted && !r.skipped) return;
    for (i = 0; i < r.tally.ntypes; ++i)
        me_log("reparsed %d %s decl(s) the engine parsed before the serving index (%s%s)", r.tally.types[i].count,
               r.tally.types[i].type, r.tally.types[i].names,
               sh_modledger_tally_truncated(&r.tally.types[i]) ? ", ..." : "");
    me_log("%s: early decls: %d re-parsed in %.1f ms (%d read through the provider, %d failed, %d restored, %d faulted, "
           "%d withdrawn unparsed); %d of %d unserved shadow(s) not parsed yet", phase, r.reparsed, me_now_ms() - t0,
           r.through_provider, r.failed, r.restored, r.faulted, r.skipped, r.pending, offered);
}

/* Reloads in place the models and images a gated bundle serves that the engine loaded before the gates were live
 * (sh_modserve_each_ungated_raw), with the blacklists off. Matched by name within the list of the resource's
 * class (idMD6Model, idImage), since a material and an image can share one. */
#define ME_RAW_MODEL 0
#define ME_RAW_IMAGE 1
#define ME_RAW_ANIM  2
#define ME_RAW_SMODEL 3   /* a static model: the "model" list (idStaticModel) */
typedef struct me_raw_name { const char *name, *request; int kind, hit, done; } me_raw_name;
typedef struct me_raw {
    int render_sync;
    int probe, loaded;
    me_raw_name *names; int n, cap;
    double load_ms;
    int reloaded, models, images, anims, failed, faulted;
    int smodels;          /* static models reloaded: the list's reload counter is moved once after the walk */
    int refused;          /* anims whose served bytes the engine's Load would refuse: the held one is kept */
    int anims_level1;     /* anims held below level 4: read from the current bytes at their next load */
    int dropped;          /* names not kept for want of memory (logged) */
    char first[700];
} me_raw;

static int me_raw_kind(const char *type)
{
    if (type && !_stricmp(type, "image")) return ME_RAW_IMAGE;
    if (type && !_stricmp(type, "anim")) return ME_RAW_ANIM;
    if (type && !_stricmp(type, "model")) return ME_RAW_SMODEL;
    return ME_RAW_MODEL;
}

static int me_raw_collect(void *context, const char *type, const char *name, const char *request, const char *bundle_id)
{
    me_raw *r = (me_raw *)context;
    (void)bundle_id;
    /* A surface model or image is collected like any other: the gated reload is the one pass that loads the
     * game's own bytes again inside its keeper. */
    if (r->n == r->cap) {
        /* Every name is kept: the list grows (no count of the product's own). */
        int cap = r->cap ? r->cap * 2 : 256;
        me_raw_name *grown = (me_raw_name *)realloc(r->names, sizeof *grown * (size_t)cap);
        if (!grown) { r->dropped++; return 0; }
        r->names = grown;
        r->cap = cap;
    }
    {
        r->names[r->n].name = name;
        r->names[r->n].request = request;
        r->names[r->n].kind = me_raw_kind(type);
        r->names[r->n].hit = 0;
        r->names[r->n].done = 0;
        r->n++;
    }
    return 0;
}

static int me_raw_settle_done(void *context, const char *type, const char *name, const char *request,
                              const char *bundle_id)
{
    const me_raw *r = (const me_raw *)context;
    int i, kind = me_raw_kind(type);
    (void)bundle_id;
    for (i = 0; i < r->n; ++i) {
        if (!r->names[i].done || r->names[i].kind != kind) continue;
        if (request && r->names[i].request && !strcmp(r->names[i].request, request)) return 1;
        if (me_name_eq(r->names[i].name, name)) return 1;
    }
    return 0;
}

static void me_raw_note(me_raw *r, const char *name)
{
    if (strlen(r->first) + strlen(name) + 3 < sizeof r->first)
        _snprintf_s(r->first + strlen(r->first), sizeof r->first - strlen(r->first), _TRUNCATE, "%s%s",
                    r->first[0] ? ", " : "", name);
}

/* An anim is reloaded only when held for the session (level 4: stock, or raised with the editor closure); a
 * level-1 anim is freed at every map transition. Its served bytes are checked first, since a failed Load frees
 * the data the held anim points at. */
static int me_anim_ready(me_raw *r, unsigned char *d, const me_raw_name *n)
{
    char why[160];
    unsigned char *bytes;
    size_t len = 0;
    int ok;
    if (*(const unsigned *)(d + RES_LIFETIME_OFF) != 4) { r->anims_level1++; return 0; }
    bytes = n->request ? me_peek(n->request, &len) : NULL;
    if (!bytes) _snprintf_s(why, sizeof why, _TRUNCATE, "its served bytes could not be read");
    ok = bytes && me_anim_bytes_ok(bytes, len, why, sizeof why);
    if (bytes) HeapFree(GetProcessHeap(), 0, bytes);
    if (!ok) {
        r->refused++;
        me_log("reload: anim '%s' kept as the engine holds it: the served %s is not one its Load accepts (%s)", n->name,
               n->request ? n->request : "file", why);
    }
    return ok;
}

/* A walk that may reload static models starts a reload pass of the static model guard (its render models rebuild). */
static void me_raw_smodel_begin(const me_raw *r)
{
    int i;
    for (i = 0; i < r->n; ++i)
        if (r->names[i].kind == ME_RAW_SMODEL) { sh_static_model_reload_begin(); return; }
}

static int me_raw_list_kind(const char *list_class)
{
    static const char *const classes[] = {"idMD6Model", "idImage", "idMD6Anim", "idStaticModel"};
    for (int i = 0; list_class && i < (int)(sizeof classes / sizeof classes[0]); i++)
        if (!_stricmp(list_class, classes[i])) return i;
    return -1;
}

static int me_raw_list_needed(const char *list_class, void *context)
{
    const me_raw *r = (const me_raw *)context;
    int kind = me_raw_list_kind(list_class);
    if (kind < 0) return 0;
    for (int i = 0; i < r->n; i++) if (r->names[i].kind == kind) return 1;
    return 0;
}

static void me_raw_one(void *context, const char *list_class, void *resource, const char *name)
{
    me_raw *r = (me_raw *)context;
    int i, kind = me_raw_list_kind(list_class);
    if (kind < 0) return;
    for (i = 0; i < r->n; ++i) {
        unsigned char *d;
        if (r->names[i].hit || r->names[i].kind != kind) continue;
        if (kind == ME_RAW_SMODEL ? !sh_modserve_static_model_same(r->names[i].request ? r->names[i].request
                                                                                      : r->names[i].name, name)
                                  : !me_name_eq(r->names[i].name, name))
            continue;
        r->names[i].hit = 1;
        d = (unsigned char *)resource;
        __try {
            if (d[RES_STATE_OFF] & 2) return;   /* not loaded: its next load sees the live gates and bytes */
            if (r->probe) {
                if (!(d[RES_STATE_OFF] & 7) && *(const unsigned *)(d + RES_LIFETIME_OFF) == 4 &&
                    sh_modserve_preview_matches(r->names[i].request, d, NULL) == 1)
                    r->names[i].done = 1;
                else r->loaded++;
                return;
            }
            if (kind == ME_RAW_ANIM && !me_anim_ready(r, d, &r->names[i])) return;
            if (!me_render_reload_ready(&r->render_sync, "raw resource reload")) return;
            if (kind == ME_RAW_MODEL || kind == ME_RAW_SMODEL)
                me_palette_mark_model(d, name, r->names[i].request);
            double start = me_now_ms();
            /* Retry the real source even if the previous load installed MakeDefault. */
            d[RES_STATE_OFF] &= (unsigned char)~4;
            __try { me_load_in_place(d, "reload", list_class, name); }
            __finally { r->load_ms += me_now_ms() - start; }
            if (d[RES_STATE_OFF] & 5) {
                r->failed++;
                me_log("reload: %s '%s' failed or defaulted", list_class, name);
                return;
            }
            r->reloaded++;
            r->names[i].done = 1;
            if (r->names[i].request) (void)sh_modledger_bind(r->names[i].request, d);
            if (kind == ME_RAW_IMAGE) r->images++;
            else if (kind == ME_RAW_ANIM) r->anims++;
            else r->models++;
            /* The backing keeps its pointer: its render models rebuild their copies at their next update. */
            if (kind == ME_RAW_SMODEL) { r->smodels++; (void)sh_static_model_reloaded(d); }
            me_raw_note(r, name);
        } __except (me_fault_filter(GetExceptionCode())) {
            r->faulted++;
            me_log("reload: %s '%s' FAULTED (exception 0x%08lx)", list_class, name, (unsigned long)g_fault_code);
        }
        return;
    }
}

/* After anims reload in place, the md6Def and animWeb decls the open map serves that name one are parsed again,
 * rebuilding what they built from the old data. Inside process heap 0, main thread. */
typedef struct me_dep {
    const me_raw *raw;
    me_reparse *decls;
    int found;
    const char **seen;   /* the decls re-parsed so far, each once (grows) */
    int nseen, cseen;
} me_dep;

static void me_dep_visit(void *context, const char *request, uint64_t size, const char *bundle_id,
                         const char *bundle_hash)
{
    me_dep *c = (me_dep *)context;
    unsigned char *body;
    size_t len = 0;
    int i;
    (void)size; (void)bundle_hash;
    if (strncmp(request, "generated/decls/md6def/", 23) && strncmp(request, "generated/decls/animweb/", 24)) return;
    if (sh_modserve_is_surface(request)) return;
    for (i = 0; i < c->nseen; ++i) if (!strcmp(c->seen[i], request)) return;
    body = me_peek(request, &len);
    if (!body) return;
    for (i = 0; i < c->raw->n; ++i) {
        char type[SH_MB_TYPE_CAP], *name = NULL;
        if (c->raw->names[i].kind != ME_RAW_ANIM || !c->raw->names[i].done ||
            !me_body_names(body, len, c->raw->names[i].name))
            continue;
        if (sh_mb_logical_name(request, type, &name)) {
            if (c->nseen == c->cseen) {
                int cap = c->cseen ? c->cseen * 2 : 64;
                const char **grown = (const char **)realloc((void *)c->seen, sizeof *grown * (size_t)cap);
                if (grown) { c->seen = grown; c->cseen = cap; }
            }
            if (c->nseen < c->cseen) c->seen[c->nseen++] = request;
            (void)me_reparse_one(c->decls, type, name, request, bundle_id);
            c->found++;
        }
        free(name);
        break;
    }
    HeapFree(GetProcessHeap(), 0, body);
}

static int me_anim_dependents(const me_raw *raw, me_reparse *decls)
{
    me_dep c;
    if (!raw->anims) return 0;
    memset(&c, 0, sizeof c);
    c.raw = raw;
    c.decls = decls;
    sh_modserve_each_served(me_dep_visit, &c);
    free((void *)c.seen);
    return c.found;
}

static void me_reload_ungated_ex(const char *phase, int in_heap, int preview_surfaces)
{
    me_raw r;
    sh_process_heap_scope heap = { 0 };
    me_closure keeper;
    int own;
    double t0 = me_now_ms();
    if (!g_bound || !g_res_head || !sh_modserve_active() || me_on_main() != 1) return;
    memset(&r, 0, sizeof r);
    (void)sh_modserve_each_ungated_raw_preview(me_raw_collect, &r, preview_surfaces);
    if (r.n && me_rig_conflict(NULL, 0, 0)) { free(r.names); return; }
    if (r.dropped) me_log("%s: out of memory: %d gated model(s) and image(s) not reloaded", phase, r.dropped);
    if (!r.n) { free(r.names); return; }
    /* Avoid opening a process-heap keeper when none of these assets
     * have a live native instance. A real load still gets the full pass. */
    if (sh_modserve_placement_active()) {
        r.probe = 1;
        int walked = sh_modserve_resource_each(g_res_head, me_raw_list_needed, me_raw_one, &r);
        if (walked && !r.faulted) {
            (void)sh_modserve_each_ungated_raw_preview(me_raw_settle_done, &r, preview_surfaces);
            if (!r.loaded) { free(r.names); return; }
        }
        r.probe = 0;
        for (int i = 0; i < r.n; ++i) r.names[i].hit = walked && !r.faulted && r.names[i].done;
    }
    if (!in_heap && !sh_process_heap_enter(&g_heap, &heap)) {
        me_log("%s: gated models and images not reloaded (process heap scope unavailable)", phase);
        free(r.names);
        return;
    }
    /* A reload in place of a held model resolves its materials and images again, and what that creates must live
     * as long as the held model or the next purge frees images a permanent material points at. Outside an editor
     * pass's watermark it opens its own keeper (sh_modserve_inplace_keeper). */
    own = sh_modserve_inplace_keeper(g_mark_depth, r.n);
    if (own) me_closure_begin(&keeper);
    me_raw_smodel_begin(&r);
    __try { (void)sh_modserve_resource_each(g_res_head, me_raw_list_needed, me_raw_one, &r); }
    __finally {
        if (own) {
            me_close_watermark(&keeper, phase, "gated reload");
            /* In-place model/image repair cannot introduce new named
             * roots if nothing was created or promoted and every load
             * and lookup was observed. Keep the normal scan on a miss. */
            if (!sh_modserve_placement_active() || !keeper.stable || !me_tracks_loads() ||
                r.failed || r.faulted || me_keep_attrib(phase, 0))
                me_keep_resources(phase, 0);
        }
        if (!in_heap && !sh_process_heap_leave(&heap)) me_log("%s: gated reload heap scope did not balance", phase);
    }
    /* Unheld resources will load under the current gates. A failed resource still needs a successful reload. */
    if (!preview_surfaces)
        for (int i = 0; i < r.n; ++i) if (!r.names[i].hit) r.names[i].done = 1;
    (void)sh_modserve_each_ungated_raw_preview(me_raw_settle_done, &r, preview_surfaces);
    if (!preview_surfaces || r.reloaded || r.failed || r.faulted)
        me_log("%s: reloaded %d model(s) and %d image(s) loaded before their bundles' requirements were live in %.1f ms "
               "(%.1f ms in native loads; %d failed, %d faulted; %d of %d not held)%s%s%s", phase, r.models, r.images,
               me_now_ms() - t0, r.load_ms, r.failed,
               r.faulted, r.n - r.reloaded - r.failed - r.faulted, r.n, r.first[0] ? ": " : "", r.first,
               r.reloaded > 0 && strlen(r.first) + 40 >= sizeof r.first ? ", ..." : "");
    free(r.names);
}

static void me_reload_ungated(const char *phase, int in_heap)
{
    me_reload_ungated_ex(phase, in_heap, 0);
}

/* Applies what a rescan changed (sh_modserve_each_refresh): changed or gone-shadow decls the engine holds parsed
 * are re-parsed with me_reparse_one, and changed models and images it holds loaded are reloaded in place with
 * me_raw_one. Main thread, inside process heap 0; never during Play (the next pass applies it). */

/* `sh_mods rescan` prints every refresh line to the console as well. */
static int g_refresh_echo;
static void me_rlog(const char *fmt, ...)
{
    char line[1024];
    va_list ap;
    memcpy(line, "MODS: ", 6);
    va_start(ap, fmt);
    _vsnprintf_s(line + 6, sizeof line - 6, _TRUNCATE, fmt, ap);
    va_end(ap);
    backend_log(line);
    if (g_refresh_echo) sh_printf("%s\n", line);
}
#define ED_DEACT_REASON_OFF 0x2366c   /* 3: deactivated for Play */

/* 1 during SnapMap Play, 0 otherwise, -1 unknown. */
static int me_in_play(void)
{
    unsigned char active = 1;
    int reason = 0;
    if (!g_editor) return -1;
    __try {
        active = g_editor[ED_ACTIVE_OFF];
        reason = *(const int *)(g_editor + ED_DEACT_REASON_OFF);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
    return !active && reason == 3;
}

/* A map pass (modserve_activate_bundles): the engine's purge has run, the departed map's entities are gone and the
 * next map's are not spawned, so a held anim may be reloaded in place; anims marked at any other point wait. */
static int g_anim_pass;
/* Anims the last refresh outside a map pass left waiting: the map pass says
 * when it has settled them, so the count does not read as stuck. */
static int g_anims_waited;

typedef struct me_refresh {
    me_reparse decls;
    me_raw raw;
    int stage;            /* 0 decls and collect, 1 settle the collected models, images and anims */
    int not_held, gated;
    int kept;             /* held with the bytes served (the ledger): nothing to reload */
    int game;             /* never served by a mod this session (the ledger): not refreshed */
    int anims_waiting;    /* anims marked outside a map pass */
    int dependents;       /* md6Def and animWeb decls re-parsed after their anims reloaded */
} me_refresh;

static int me_refresh_visit(void *context, const sh_modserve_refresh_item *it)
{
    me_refresh *c = (me_refresh *)context;
    if (!it->gates_live) { if (!c->stage) c->gated++; return 0; }
    if (it->kind == SH_MODSERVE_RF_ANIM && !g_anim_pass) { if (!c->stage) c->anims_waiting++; return 0; }
    if (it->kind == SH_MODSERVE_RF_DECL) {
        int before = c->decls.reparsed + c->decls.faulted;
        (void)me_reparse_one(&c->decls, it->type, it->name, it->request, it->bundle_id);
        if (c->decls.render_sync < 0) return 0;
        if (c->decls.reparsed + c->decls.faulted == before) c->not_held++;   /* its next parse reads the current bytes */
        return 1;
    }
    if (c->stage) return c->raw.render_sync >= 0;  /* Retry the batch if the renderer was unavailable. */
    /* Raw resources: the ledger says whether the bytes the engine was given under this name differ from the bytes
     * served. (Decls keep the marks alone: a child is marked for its parent's change, not its own.) */
    switch (me_ledger_decision(it)) {
    case SH_MODLEDGER_KEEP: c->kept++; return 1;
    case SH_MODLEDGER_GAME: c->game++; return 1;
    default: break;
    }
    (void)me_raw_collect(&c->raw, it->type, it->name, it->request, it->bundle_id);
    return 0;
}

static int me_refresh_pending(void *context, const sh_modserve_refresh_item *it)
{
    (void)context; (void)it;
    return 0;
}

static void me_refresh_apply_part(const char *phase, int in_heap, sh_modserve_refresh *out, int part)
{
    me_refresh c;
    sh_process_heap_scope heap = { 0 };
    me_closure keeper;
    double t0 = me_now_ms(), t1, expanded, keep_ms = 0.0;
    int i, own;
    if (!g_bound || me_on_main() != 1) return;
    (void)sh_modserve_refresh_expand();
    expanded = me_now_ms();
    /* An enclosing watermark already protects this pass. Otherwise open one only for actual changes. */
    own = !g_mark_depth;
    if (own && !sh_modserve_each_refresh_part(me_refresh_pending, NULL, part)) return;
    memset(&c, 0, sizeof c);
    if (!in_heap && !sh_process_heap_enter(&g_heap, &heap)) {
        me_rlog("refresh: changes not applied at the %s (process heap scope unavailable)", phase);
        free(c.raw.names);
        return;
    }
    if (own) me_closure_begin(&keeper);
    __try {
        if (sh_modserve_each_refresh_part(me_refresh_visit, &c, part) && c.raw.n && g_res_head) {
            me_raw_smodel_begin(&c.raw);
            (void)sh_modserve_resource_each(g_res_head, me_raw_list_needed, me_raw_one, &c.raw);
            c.dependents = me_anim_dependents(&c.raw, &c.decls);
        }
        me_editor_children(&c.decls, phase);
    } __finally {
        if (own) {
            double started = me_now_ms();
            me_closure_end(&keeper, phase, "refresh");
            keep_ms = me_now_ms() - started;
        }
        if (!in_heap && !sh_process_heap_leave(&heap)) me_rlog("refresh: heap scope did not balance at the %s", phase);
    }
    t1 = me_now_ms();
    c.stage = 1;
    if (c.raw.n && g_res_head) (void)sh_modserve_each_refresh_part(me_refresh_visit, &c, part);
    if (c.decls.reparsed || c.decls.faulted || c.not_held) {
        for (i = 0; i < c.decls.tally.ntypes; ++i)
            me_rlog("refresh: re-parsed %d %s decl(s) whose served bytes or parent changed (%s%s)",
                   c.decls.tally.types[i].count, c.decls.tally.types[i].type, c.decls.tally.types[i].names,
                   sh_modledger_tally_truncated(&c.decls.tally.types[i]) ? ", ..." : "");
        me_rlog("refresh: decls: %d re-parsed at the %s in %.1f ms (native parse %.1f, inheritance %.1f, keep %.1f ms; %d read through the provider, %d failed, %d faulted; "
               "%d not held, read at their next parse%s)", c.decls.reparsed, phase, t1 - t0, c.decls.parse_ms, expanded - t0, keep_ms, c.decls.through_provider,
               c.decls.failed, c.decls.faulted, c.not_held, c.dependents ? "; includes the md6Def and animWeb decls "
               "naming a reloaded anim" : "");
    }
    if (c.raw.n)
        me_rlog("refresh: models, images and anims: reloaded %d model(s), %d image(s) and %d anim(s) at the %s (%d failed, "
               "%d faulted, %d anim(s) refused before loading, %d anim(s) below level 4 read at their next load; %d of %d "
               "not held, read at their next load)%s%s%s", c.raw.models, c.raw.images, c.raw.anims, phase, c.raw.failed,
               c.raw.faulted, c.raw.refused, c.raw.anims_level1, c.raw.n - c.raw.reloaded - c.raw.faulted, c.raw.n,
               c.raw.first[0] ? ": " : "", c.raw.first,
               c.raw.reloaded > 0 && strlen(c.raw.first) + 40 >= sizeof c.raw.first ? ", ..." : "");
    if (c.raw.dropped)
        me_rlog("refresh: out of memory: %d model(s), image(s) and anim(s) not reloaded at the %s", c.raw.dropped, phase);
    if (c.dependents)
        me_rlog("refresh: %d md6Def and animWeb decl(s) naming a reloaded anim re-parsed at the %s", c.dependents, phase);
    if (c.kept || c.game)
        me_rlog("refresh: ledger: %d model(s), image(s) and anim(s) already hold the bytes served now, %d were never "
               "given a mod's bytes; not reloaded", c.kept, c.game);
    if (c.anims_waiting) {
        g_anims_waited = c.anims_waiting;
        if (!strcmp(phase, "map load"))
            me_rlog("refresh: %d anim(s) wait for this load's map pass, where held anims are reloaded in place",
                    c.anims_waiting);
        else
            me_rlog("refresh: %d anim(s) wait for the next map load, where held anims are reloaded in place", c.anims_waiting);
    }
    if (!g_res_head && c.raw.n)
        me_rlog("refresh: %d model(s), image(s) and anim(s) not reloaded (decl_resource_head unresolved)", c.raw.n);
    if (c.gated)
        me_rlog("refresh: %d change(s) wait for their bundles' requirements, applied at the next editor pass or map load",
               c.gated);
    if (out) {
        out->reparsed += c.decls.reparsed;
        out->reloaded += c.raw.reloaded;
        out->failed += c.decls.failed + c.decls.faulted + c.raw.failed + c.raw.faulted + c.raw.refused;
    }
    free(c.raw.names);
}

/* Applies a refresh. Outside a watermark, the editor closure's changes (rows and what they need, modserve.h)
 * apply first inside one so what they create is kept as at boot, then the rest at the engine's own level; inside
 * a watermark, the part it covers. */
static void me_refresh_apply(const char *phase, int in_heap, sh_modserve_refresh *out)
{
    if (me_rig_conflict(NULL, 0, 0)) return;
    if (g_mark_depth) { me_refresh_apply_part(phase, in_heap, out, g_refresh_part); return; }
    if (g_bound && me_on_main() == 1 && sh_modserve_refresh_editor_pending() > 0) {
        me_closure c;
        int saved_preview = t_editor_preview_pass;
        int preview_scope = sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_EDITOR && me_bind_blacklist_scope();
        me_closure_begin(&c);
        __try {
            if (preview_scope) t_editor_preview_pass = 1;
            me_refresh_apply_part(phase, in_heap, out, SH_MODSERVE_PART_EDITOR);
            me_closure_end(&c, phase, "editor rows' refresh");
            if (preview_scope) me_reload_ungated_ex(phase, in_heap, 1);
        } __finally {
            t_editor_preview_pass = saved_preview;
        }
        me_refresh_apply_part(phase, in_heap, out, SH_MODSERVE_PART_REST);
        return;
    }
    me_refresh_apply_part(phase, in_heap, out, SH_MODSERVE_PART_ALL);
}

static void me_refresh_note(sh_modserve_refresh *r, const char *fmt, ...)
{
    size_t at = strlen(r->note);
    va_list ap;
    if (at + 3 >= sizeof r->note) return;
    if (at) { memcpy(r->note + at, "; ", 3); at += 2; }
    va_start(ap, fmt);
    _vsnprintf_s(r->note + at, sizeof r->note - at, _TRUNCATE, fmt, ap);
    va_end(ap);
}

/* A deferred refresh waits for the editor: a watcher thread hands it to the main-thread call slot, which drains
 * in editor frames only, once Play has ended; the next registration pass applies it too. Changes still waiting
 * for their bundles' gates stay for the next pass. */
static volatile LONG g_refresh_watch;

/* The editor side of a refresh (main thread, not in Play): new gameplay decls of mods in use are registered as a
 * map's activation would, and changed editor rows rebuild the live palette (the 'sh_mods palette rebuild' path).
 * With no palette yet, the first editor entry builds it with every row. */
static volatile LONG g_refresh_listing;
static volatile LONG g_palette_revision;
static __declspec(thread) LONG g_building_revision;

static int me_palette_pending(void)
{
    return InterlockedCompareExchange(&g_palette_wanted, 0, 0) ||
           InterlockedCompareExchange(&g_palette_reparse_dirty, 0, 0) ||
           InterlockedCompareExchange(&g_palette_revision, 0, 0) != sh_modserve_row_revision();
}

static void me_keep_rows(const char *phase);
static int me_editor_rows(const char *phase, int first, int *todo, int *complete);

/* A local map follows its author folders when a rebuild publishes their new hashes. */
static void me_refresh_listing(const char *phase)
{
    if (InterlockedExchange(&g_refresh_listing, 0) && sh_modserve_scope_source(SH_MODSERVE_AT_RESCAN) > 0)
        (void)sh_modserve_scope_apply(phase);
}

static int me_refresh_ready_for_apply(void)
{
    return InterlockedCompareExchange(&g_editor_pass_done, 0, 0) ||
           sh_timeline_tile_palette() != NULL ||
           sh_modserve_scope_map_open();
}

static int me_build_palette(int extend);

static int me_can_extend(const sh_modserve_diff *d)
{
    return d->added_rows > 0 && !d->changed_rows && !d->gone_rows &&
           (unsigned)InterlockedCompareExchange(&g_palette_revision, 0, 0) + 1 == (unsigned)sh_modserve_row_revision();
}

static void me_refresh_editor(const char *phase, sh_modserve_refresh *r, const sh_modserve_diff *diff)
{
    sh_modserve_plan plan;
    int ready;
    if (sh_modserve_plan_refresh(&plan) > 0) {
        double t0 = me_now_ms();
        ready = me_run(&plan, "refresh");
        r->registered += ready > 0 ? ready : 0;
        me_rlog("refresh: registered %d of %d new decl(s) of mods in use at the %s in %.1f ms (%d blocked)",
                ready < 0 ? 0 : ready, plan.count, phase, me_now_ms() - t0, plan.blocked);
    }
    sh_modserve_plan_free(&plan);
    if (!me_palette_pending()) return;
    if (!sh_timeline_tile_palette()) {
        if (InterlockedCompareExchange(&g_editor_pass_done, 0, 0) && sh_modserve_active())
            (void)me_editor_rows(phase, 0, NULL, NULL);
        me_rlog("refresh: the first editor entry will build the palette with the available rows");
        return;
    }
    /* Rebuild the palette (or register its rows first inside sh_modserve_palette_before_build) before any changed
     * picker shadow such as weapon_inspector.decl is re-parsed; re-parsing weapon_inspector before new weapon decls
     * are registered creates permanent MakeDefault idDeclInventory stubs that shadow idDeclWeapon for the session. */
    /* A single addition-only publication can use the placement path.
     * It checks every old binding and falls back to the native builder. */
    if (me_build_palette(me_can_extend(diff))) {
        r->palette = 1;
        me_rlog("refresh: editor rows changed; palette rebuilt at the %s (see the palette line above)", phase);
    } else {
        InterlockedExchange(&g_palette_wanted, 1);
        r->palette = -1;
        me_rlog("refresh: editor rows changed; palette rebuild refused at the %s (see the line above); "
                "'sh_mods palette rebuild' retries it", phase);
    }
}

static void me_rebuild_palette_after_reparse(const char *phase, sh_modserve_refresh *r)
{
    if (t_in_palette_before_build || !sh_timeline_tile_palette() ||
        !InterlockedExchange(&g_palette_reparse_dirty, 0))
        return;
    if (me_on_main() == 1 && !me_palette_pending() && g_palette_rows &&
        sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_EDITOR && me_in_play() != 1) {
        double started = me_now_ms();
        int changed = sh_timeline_tile_refresh_rows(g_palette_rows, me_palette_check_row);
        if (changed && !me_palette_pending()) {
            me_rlog("refresh: %d palette row(s) reconstructed at the %s in %.1f ms",
                    changed, phase, me_now_ms() - started);
            if (r && !r->palette) r->palette = 1;
            return;
        }
    }
    if (modserve_palette_rebuild_requested()) {
        if (r && r->palette == 0) r->palette = 1;
        me_rlog("refresh: palette-referenced definitions changed; palette rebuilt at the %s", phase);
    } else {
        InterlockedExchange(&g_palette_wanted, 1);
        if (r) r->palette = -1;
        me_rlog("refresh: palette-referenced definitions changed; palette rebuild refused at the %s; "
                "'sh_mods palette rebuild' retries it", phase);
    }
}

static int me_refresh_main(void *context)
{
    sh_modserve_refresh r;
    sh_modserve_diff d;
    int rows;
    (void)context;
    if (me_on_main() != 1 || me_in_play() == 1 || sh_timeline_tile_rebuild_busy()) return 0;
    if (!me_refresh_ready_for_apply()) return 1;
    me_refresh_listing("return to the editor");
    if (me_rig_conflict(NULL, 0, 1)) return 1;
    (void)sh_companions_ensure("return to the editor");
    sh_modserve_last_diff(&d);
    rows = d.added_rows + d.changed_rows + d.gone_rows;
    memset(&r, 0, sizeof r);
    me_refresh_editor("return to the editor", &r, &d);
    sh_modserve_last_diff(&d);
    if (r.palette >= 0 && d.pending) {
        me_refresh_apply("return to the editor", 0, &r);
        if (rows && sh_timeline_tile_palette()) me_keep_rows("return to the editor");
        me_rebuild_palette_after_reparse("return to the editor", &r);
    }
    sh_modserve_last_diff(&d);
    me_rlog("refresh: deferred changes applied at the return to the editor: %d re-parsed, %d reloaded, %d registered, "
            "palette %s, %d failed, %d still pending", r.reparsed, r.reloaded, r.registered,
            r.palette > 0 ? "rebuilt" : r.palette < 0 ? "refused" : "unchanged", r.failed, d.pending);
    /* A refused palette rebuild is tried again on a later pass. */
    return r.palette < 0 ? 0 : 1;
}

static DWORD WINAPI me_refresh_watcher(LPVOID unused)
{
    sh_run_on_main_fn run = NULL;
    int i, tries, result = 0;
    (void)unused;
    sh_apply_engine_get_run_on_main(&run);
    /* Polls up to an hour; any registration pass in between applies the same marks. A palette rebuild the editor
     * refuses (a held entity or wire, or a native edit still committing) is retried when it is free, 40 times. */
    do {
        /* A publication arriving while this pass returns requests another check. */
        InterlockedExchange(&g_refresh_watch, 1);
        for (i = 0, tries = 0; run && i < 7200 && tries < 40; ++i) {
            sh_modserve_diff d;
            Sleep(500);
            sh_modserve_last_diff(&d);
            if (!d.pending && !sh_modserve_refresh_new_pending() && !me_palette_pending()) break;
            if (me_in_play() == 1 || sh_editor_delete_native_pending()) continue;
            tries++;
            if (run(NULL, me_refresh_main, NULL, 1000, &result) == 1 && result == 1) break;
        }
    } while (InterlockedCompareExchange(&g_refresh_watch, 0, 1) != 1);
    return 0;
}

static void me_refresh_watch(void)
{
    HANDLE h;
    if (InterlockedExchange(&g_refresh_watch, 2)) return;
    h = CreateThread(NULL, 0, me_refresh_watcher, NULL, 0, NULL);
    if (h) CloseHandle(h);
    else InterlockedExchange(&g_refresh_watch, 0);
}

static int me_refresh_direct_actors(void);
static void me_rebuild_actor_rows(int changed);

int sh_modserve_boot_finished(int rebuilt)
{
    int admitted = rebuilt ? sh_modserve_index_rescan() : 0;
    if (rebuilt && admitted >= 0) (void)sh_modserve_refresh_after_rescan(NULL);
    if (g_bound && me_palette_pending() && sh_timeline_tile_palette()) me_refresh_watch();
    return admitted;
}

int sh_modserve_refresh_owed(void)
{
    sh_modserve_diff d;
    if (InterlockedCompareExchange(&g_refresh_listing, 0, 0) || me_palette_pending() ||
        me_rig_conflict(NULL, 0, 1)) return 1;
    /* An unchanged table retains its previous diff. Only live marks still
     * require work, not the historical added/changed counts. */
    sh_modserve_last_diff(&d);
    return d.pending || sh_modserve_refresh_new_pending();
}

static void me_refresh_diff(sh_modserve_diff *d, int deferred)
{
    sh_modserve_last_diff(d);
    if (deferred) {
        int pending = d->pending;
        memset(d, 0, sizeof *d);
        d->pending = pending;
    }
}

static int me_apply_rescan(sh_modserve_refresh *out, int deferred)
{
    sh_modserve_refresh r;
    sh_modserve_diff d;
    int play, main = me_on_main(), rows, later;
    const char *why = NULL;
    memset(&r, 0, sizeof r);
    if (main == 1) me_enable_resource_tracking();
    if (!deferred) InterlockedExchange(&g_refresh_listing, 1);
    if (main == 1 && me_in_play() != 1) me_refresh_listing("rescan");
    if (main == 1) (void)sh_modserve_refresh_expand();
    if (main == 1) (void)sh_companions_ensure("rescan");
    /* Requirements follow the new table at once: a mod uninstalled or dropped
     * has its cvars restored and its deactivate lines run, a new one is set.
     * During Play, or off the main thread, the next pass does it. */
    if (main == 1 && me_in_play() != 1 && sh_modserve_requirements_held()) {
        sh_modserve_gates g;
        (void)sh_modserve_requirements_apply(me_gate_ops(), "rescan", &g);
    }
    me_refresh_diff(&d, deferred);
    rows = d.added_rows + d.changed_rows + d.gone_rows;
    if (main == 1 && me_rig_conflict(NULL, 0, 1)) {
        r.state = 2;
        r.needs_restart = 1;
        r.pending = d.pending;
        strcpy_s(r.note, sizeof r.note, SH_MODSERVE_RIG_RESTART);
        me_rlog("refresh: %s", r.note);
        if (out) *out = r;
        return r.state;
    }
    if (main == 1 && me_in_play() != 1 && (d.changed || d.gone || d.added_decls) && me_refresh_direct_actors())
        InterlockedExchange(&g_palette_wanted, 1);
    later = d.added_decls - d.added_rows - d.added_active;   /* new names of mods no map has used yet */
    if (!d.changed && !d.gone && !d.added_decls && !d.pending && !d.changed_scripts &&
        !me_palette_pending() && !sh_modserve_refresh_new_pending()) {
        strncpy_s(r.note, sizeof r.note, "nothing changed", _TRUNCATE);
        me_rlog("refresh: no served file changed");
        if (out) *out = r;
        return 0;
    }
    play = me_in_play();
    if (!g_bound) why = "decl registration is unavailable on this build";
    else if (main != 1) why = "not on the main thread";
    else if (play == 1) why = "Play is running";
    else if (!me_refresh_ready_for_apply()) why = "waiting for the first editor entry or map load";
    if (!why) {
        me_refresh_editor("rescan", &r, &d);
        me_refresh_diff(&d, deferred);
        if (r.palette >= 0 && d.pending) {
            me_refresh_apply("rescan", 0, &r);
            if ((rows || r.palette > 0) && sh_timeline_tile_palette()) me_keep_rows("rescan");
            me_rebuild_palette_after_reparse("rescan", &r);
            me_refresh_diff(&d, deferred);
        }
    }
    r.pending = d.pending + (why ? sh_modserve_refresh_new_pending() : 0) + (why && me_palette_pending() ? 1 : 0);
    r.needs_map_reload = d.changed_map + d.changed_anims + (r.palette < 0 ? rows : 0);
    /* A removed decl name stays registered (the engine cannot unregister a
     * name) but nothing serves it: said as such, not as a needed restart. */
    r.needs_restart = d.changed_restart;
    r.state = why && r.pending ? 2 : 1;
    if (!why && r.palette < 0 && g_bound) {
        /* The editor refused the palette rebuild: retried when it is free. */
        me_refresh_watch();
        me_refresh_note(&r, "the Toybox updates when you let go of the object you are holding");
    }
    if (why && r.pending) {
        if (g_bound && me_refresh_ready_for_apply()) me_refresh_watch();
        me_rlog("refresh: deferred: %d change(s) wait for the return to the editor or the next map load (%s)", r.pending,
                why);
        if (!g_bound) me_refresh_note(&r, "Snapmap+ cannot load mod changes on this copy of DOOM");
        else me_refresh_note(&r, "%d changes apply when you return to the editor", r.pending);
    } else {
        if (r.reparsed + r.reloaded || r.failed)
            me_refresh_note(&r, "%d changed files are in use now%s", r.reparsed + r.reloaded,
                            r.failed ? " (some could not be loaded; the log names them)" : "");
        if (r.registered) me_refresh_note(&r, "%d new files are in use now", r.registered);
        if (r.palette > 0) me_refresh_note(&r, "the Toybox shows the changed objects");
        if (d.pending) me_refresh_note(&r, "%d changes apply when a map that uses the mod opens", d.pending);
    }
    if (later)
        me_rlog("refresh: %d new decl name(s) of mods no map has used this session register when a map that uses the "
                "mod loads", later);
    if (r.needs_map_reload) {
        me_rlog("refresh: needs a map reload: %d changed movie or module files, %d changed anim(s) (reloaded in place at the next map "
                "load)%s", d.changed_map, d.changed_anims,
                r.palette < 0 ? ", and the editor rows until the palette is rebuilt" : "");
        me_refresh_note(&r, "%d changes apply the next time you open the map%s", r.needs_map_reload,
                        r.palette < 0 ? "; the Toybox updates after you reopen the editor" : "");
    }
    if (r.needs_restart) {
        me_rlog("refresh: needs a restart: %d changed file(s) nothing reloads in this process%s%s", d.changed_restart,
                d.restart_first[0] ? ": " : "", d.restart_first);
        me_refresh_note(&r, "%d resource changes require a DOOM restart", r.needs_restart);
    }
    if (d.changed_scripts) {
        /* A Play reads its scripts when it starts (script_source.c): a change
         * during Play runs at the next one, with no restart. */
        me_rlog("refresh: %d changed mod script file(s) run from the next Play", d.changed_scripts);
        me_refresh_note(&r, "%d script changes run from the next Play", d.changed_scripts);
    }
    if (d.gone_names) {
        me_rlog("refresh: %d removed decl name(s) stay registered until the game restarts; nothing serves them",
                d.gone_names);
    }
    me_rlog("refresh: summary: %d changed, %d new, %d gone, %d inheriting decl(s) follow their parents; %d "
            "re-parsed, %d reloaded, %d registered, palette %s, %d need a map reload, %d need a restart, %d removed "
            "name(s) stay registered until the game restarts, %d pending",
            d.changed, d.added, d.gone, d.dependents, r.reparsed, r.reloaded, r.registered,
            r.palette > 0 ? "rebuilt" : r.palette < 0 ? "refused" : rows ? "deferred" : "unchanged",
            r.needs_map_reload, r.needs_restart, d.gone_names, r.pending);
    if (out) *out = r;
    return r.state;
}

int sh_modserve_refresh_after_rescan(sh_modserve_refresh *out)
{
    return me_apply_rescan(out, 0);
}

int sh_modserve_refresh_deferred(sh_modserve_refresh *out)
{
    return me_apply_rescan(out, 1);
}

/* A map-scope change (modserve.h): requirements first, so a bundle whose
 * shadows come in has its gates live before its models reload, then what the
 * listing marked. */
int sh_modserve_scope_apply(const char *phase)
{
    sh_modserve_refresh r;
    sh_modserve_diff d;
    sh_modserve_gates g;
    int held;
    if (!phase) phase = "map";
    if (me_on_main() != 1) {
        me_log("scope: %s: not applied here (not on the main thread); the next registration pass applies it", phase);
        return -1;
    }
    memset(&r, 0, sizeof r);
    memset(&g, 0, sizeof g);
    (void)sh_strids_scope_check();
    (void)sh_strids_refresh_pending();
    held = sh_modserve_requirements_held();
    if (held) (void)sh_modserve_requirements_apply(me_gate_ops(), phase, &g);
    if (me_rig_conflict(NULL, 0, 0)) return SH_MODSERVE_RESTART_REQUIRED;
    if (sh_modserve_scope_map_open() && me_in_play() != 1) me_rebuild_actor_rows(me_refresh_direct_actors());
    sh_modvt_request_sync();
    (void)sh_modsound_apply_rows();
    /* The stock banks the declared bundles' borrowed sound events need: a mod
     * added to the open map (Use in this map) has its sounds at the next Play
     * without a map load, as the map pass gives a loaded map (modsound.h). */
    if (g_bound) {
        int n = sh_modserve_scope_hashes(NULL, 0);
        if (n > 0) {
            char (*h)[SH_MODSERVE_HASH_HEX + 1] = (char (*)[SH_MODSERVE_HASH_HEX + 1])calloc((size_t)n, sizeof *h);
            const char **list = (const char **)calloc((size_t)n, sizeof *list);
            if (h && list) {
                int i;
                n = sh_modserve_scope_hashes(h, n);
                for (i = 0; i < n; ++i) list[i] = h[i];
                (void)sh_modsound_stock_before_map(list, n);
            }
            free(list);
            free(h);
        }
    }
    sh_modserve_last_diff(&d);
    if (!d.pending && !held) return 0;
    if (g_bound && d.pending) {
        me_refresh_apply(phase, 0, &r);
        me_reload_ungated(phase, 0);
        if (!t_in_palette_before_build && !g_play_entry && me_in_play() != 1 &&
            InterlockedCompareExchange(&g_palette_reparse_dirty, 0, 0) && sh_timeline_tile_palette()) {
            if (sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_EDITOR) {
                me_rebuild_palette_after_reparse(phase, NULL);
                if (me_palette_pending()) me_refresh_watch();
            } else {
                me_refresh_watch();
            }
        }
    }
    sh_modserve_last_diff(&d);
    me_log("scope: %s: %d decl(s) re-parsed, %d model(s) and image(s) reloaded, %d requirement cvar(s) changed, "
           "%d command(s) run, %d still pending%s", phase, r.reparsed, r.reloaded, g.changed, g.commands, d.pending,
           g_bound ? "" : " (decl registration is unavailable on this build)");
    return 1;
}

static int me_activate_bundles(const char *const *bundle_hashes, int n, const char *phase, int map_load);

/* The builds the last activation was attempted for (main thread only). */
static char (*g_activated)[SH_MODSERVE_HASH_HEX + 1];
static int g_activated_n;

static void me_activated_set(const char *const *hashes, int n)
{
    char (*list)[SH_MODSERVE_HASH_HEX + 1] = NULL;
    int i, kept = 0;
    if (n > 0 && hashes && (list = (char (*)[SH_MODSERVE_HASH_HEX + 1])calloc((size_t)n, sizeof *list)) != NULL)
        for (i = 0; i < n; ++i)
            if (hashes[i] && strlen(hashes[i]) == SH_MODSERVE_HASH_HEX) strcpy_s(list[kept++], sizeof *list, hashes[i]);
    free(g_activated);
    g_activated = list;
    g_activated_n = list ? kept : 0;
    g_placement_partial = 0;
}

int sh_modserve_scope_activation_owed(void)
{
    char (*h)[SH_MODSERVE_HASH_HEX + 1];
    int n, i, k, owed = 0;
    /* Only where an activation can run (sh_modserve_scope_activate): asked elsewhere, the answer would stay 1. */
    if (!me_can_activate()) return 0;
    n = sh_modserve_scope_hashes(NULL, 0);
    if (n <= 0) return 0;
    if (!(h = (char (*)[SH_MODSERVE_HASH_HEX + 1])calloc((size_t)n, sizeof *h))) return 0;
    n = sh_modserve_scope_hashes(h, n);
    for (i = 0; i < n && !owed; ++i) {
        for (k = 0; k < g_activated_n; ++k) if (!_stricmp(h[i], g_activated[k])) break;
        owed = k == g_activated_n;
    }
    free(h);
    return owed;
}

int sh_modserve_scope_activate(const char *phase)
{
    char (*h)[SH_MODSERVE_HASH_HEX + 1] = NULL;
    const char **list = NULL;
    int n, i, ready = 0;
    if (!phase) phase = "map";
    if (!me_can_activate()) return sh_modserve_scope_apply(phase);
    n = sh_modserve_scope_hashes(NULL, 0);
    if (n > 0) {
        h = (char (*)[SH_MODSERVE_HASH_HEX + 1])calloc((size_t)n, sizeof *h);
        list = (const char **)calloc((size_t)n, sizeof *list);
    }
    if (n > 0 && h && list) {
        n = sh_modserve_scope_hashes(h, n);
        for (i = 0; i < n; ++i) list[i] = h[i];
        ready = me_activate_bundles(list, n, phase, 0);
    } else if (n > 0) { me_log("scope: %s: activation skipped (out of memory)", phase); ready = -1; }
    free(list);
    free(h);
    return ready < 0 ? -1 : sh_modserve_scope_apply(phase);
}

/* The plan's sources are registered; its loads have not run (me_run). A
 * rescan's pending changes are applied first, so a file whose bytes changed
 * is re-parsed as a change, not as an early decl. */
static void op_sources_published(void *context)
{
    (void)context;
    me_refresh_apply(g_reparse_phase, 1, NULL);
    /* Inside a kept plan part (me_run) only the editor closure is applied;
     * the early shadows and gated reloads run with the rest of the plan. */
    if (g_mark_depth && g_refresh_part == SH_MODSERVE_PART_EDITOR) return;
    me_reparse_early(g_reparse_phase, 1);
    me_reload_ungated(g_reparse_phase, 1);
}

/* Keeps the decls an editor row points at for the session (modserve.h, sh_modserve_editor_refs): an object the
 * engine created at level 1 after boot is raised to 4, as everything a stock row names was at boot. The row's
 * parse normally made the object and one it did not is created by name first; only the level changes. */
typedef struct me_keep {
    int catalog;
    int kept, permanent, created, missing, loaded;
    int older;                            /* kept from level 1 although it predates the watermark */
    int left;                             /* left at level 1 by the keepability rule */
    const sh_modserve_watermark *mark;    /* the pass's watermark, or NULL */
} me_keep;

static void me_keep_ref(void *context, const char *type, const char *name, const char *row)
{
    me_keep *k = (me_keep *)context;
    char before[ERROR_TEXT_MAX];
    me_error_text(before, sizeof before);
    __try {
        int lazy = k->catalog && g_pure_decl && _stricmp(type, "material");
        void *m = me_manager(type), *decl = m ? (lazy ? g_pure_decl(m, name) : g_decl(m, name, 0)) : NULL;
        /* An actual pointer must survive Play. A name alone needs no
         * allocation until the editor first constructs its preview. */
        if (lazy && !decl) return;
        /* Not created by the row's parse yet: create it now, so it is born
         * before the first purge and kept like the others. */
        if (!decl && m) { decl = g_decl(m, name, 1); if (decl) k->created++; }
        if (!decl) { k->missing++; return; }
        /* Created by reference and not parsed yet: parse it now, inside the
         * pass's watermark, so the resources it creates are raised with it. */
        if (!lazy && (((unsigned char *)decl)[RES_STATE_OFF] & 3) == 2) {
            ((unsigned char *)decl)[RES_STATE_OFF] &= (unsigned char)~2;
            g_generic_load(decl);
            k->loaded++;
        }
        unsigned level = *(unsigned *)((unsigned char *)decl + RES_LIFETIME_OFF);
        if (level == 1) {
            /* Created before the watermark (by an open map's own load, say): what its parse created is not new to
             * it and stays at the engine's level. A row names an md6Def by name only (the editor finds it at
             * entity Init, VK FUN_14123b340 / GL FUN_14123a7e0, without creating it), so it is left whole at
             * level 1: kept alone it would outlive its MD6 model and the next Play would build an animator on the
             * freed model. An animWeb or material the row holds by pointer is kept. */
            int older = k->mark && sh_modserve_watermark_has(k->mark, decl);
            if (older) k->older++;
            if (older && !_stricmp(type, "md6Def")) {
                me_log("editor: %s '%s' left at level 1 (editor row '%s' names it): it was created before this pass, "
                       "and keeping it without the resources its parse created would outlive them", type, name, row);
                return;
            }
            /* The keepability rule: a decl whose load ran with a map's heap
             * selected (an in-editor reload after a Play exit) stays at the
             * engine's level; the next load recreates it whole. */
            if (!sh_modserve_keep(decl)) {
                k->left++;
                me_log("editor: %s '%s' left at level 1 (editor row '%s' points at it): its load ran with the map's heap "
                       "selected, so keeping it would outlive what that heap holds for it", type, name, row);
                return;
            }
            k->kept++;
            if (older)
                me_log("editor: %s '%s' kept for the session (editor row '%s' points at it); it was created at level 1 "
                       "before this pass, so what its parse created is kept by the names its file needs", type, name, row);
            else me_log("editor: %s '%s' kept for the session (editor row '%s' points at it)", type, name, row);
        } else if (level == 4 && sh_modserve_keepable(decl)) k->permanent++;
        else {
            k->left++;
            me_log("editor: %s '%s' has lifetime %u and cannot be kept for row '%s'", type, name, level, row);
        }
    } __except (me_fault_filter(GetExceptionCode())) { me_log_fault("keep", type, name, before); }
}

/* The keeper of an editor pass for the rows this session registered, inside
 * a watermark of its own (a refresh whose rows changed, before the palette
 * rebuild, which may be refused and retried later). */
static void me_keep_rows(const char *phase)
{
    sh_modserve_plan plan;
    me_closure c;
    me_keep keep = { 0 };
    sh_process_heap_scope heap = { 0 };
    int refs = 0;
    if (!g_bound || me_on_main() != 1 || g_mark_depth) return;
    if (sh_modserve_plan_editor(&plan) <= 0) { sh_modserve_plan_free(&plan); return; }
    sh_modserve_plan_mark_registered(&plan);
    me_closure_begin(&c);
    keep.mark = c.mark.ok ? &c.mark : NULL;
    keep.catalog = me_editor_preview_active() && g_resource_excluded && g_image_excluded;
    if (sh_process_heap_enter(&g_heap, &heap)) {
        __try { refs = sh_modserve_editor_refs(&plan, me_keep_ref, &keep); }
        __finally { if (!sh_process_heap_leave(&heap)) me_log("%s: process heap scope did not balance", phase); }
    }
    me_closure_end(&c, phase, "editor rows' references");
    if (refs && (keep.kept || keep.missing))
        me_rlog("refresh: %d decl(s) editor rows point at kept for the session at the %s (%d created here, %d parsed "
                "here, %d older), %d already permanent, %d not found", keep.kept, phase, keep.created, keep.loaded,
                keep.older, keep.permanent, keep.missing);
    sh_modserve_plan_free(&plan);
}

static void me_ledger_sweep(const char *phase);

/* Registers every row the scope serves plus the decls it needs, for an editor entry and for a hub launch's gate
 * (sh_modserve_launch_preload), inside a watermark and process heap 0, kept for the session. `*todo` receives
 * the steps no previous pass had settled; returns the plan's step count, or -1. */
static int me_editor_rows(const char *phase, int first, int *todo, int *complete)
{
    sh_modserve_plan plan;
    sh_modserve_watermark mark = { 0 };
    double t0;
    int ready, i, rows_ok = 0, rows_failed = 0, count, editor = !strcmp(phase, "editor");
    if (complete) *complete = 0;
    if (todo) *todo = 0;
    if (me_rig_conflict(NULL, 0, 0)) return SH_MODSERVE_RESTART_REQUIRED;
    t0 = me_now_ms();
    /* Native map validation uses this palette as well. The picker applies
     * the narrower authoring rule even for already registered rows. */
    int preview_scope = g_pure_decl && g_load_orig && g_lookup_orig &&
                        sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_EDITOR && me_bind_blacklist_scope();
    if ((preview_scope ? sh_modserve_plan_preview(&plan) : sh_modserve_plan_palette(&plan)) < 0) {
        me_log("%s rows: plan refused (out of memory)", phase);
        return -1;
    }
    if (!plan.count) {
        sh_modserve_plan_free(&plan);
        me_refresh_apply(phase, 0, NULL);
        me_reparse_early(phase, 0);
        me_reload_ungated(phase, 0);
        if (first) me_log("%s%seditor rows registered in 0.0 ms (0 rows)", editor ? "" : phase, editor ? "" : ": ");
        return 0;
    }
    if (todo) *todo = sh_modserve_plan_unvisited(&plan);
    /* Everything the pass creates from here on is the rows' closure. */
    if (!g_res_head || !sh_modserve_watermark_take(g_res_head, &mark))
        me_log("%s: resource watermark unavailable (%s); only the decls rows name are kept", phase,
               g_res_head ? "the resource lists could not be walked" : "decl_resource_head unresolved");
    /* The pass's watermark covers its registration, the refresh its sources
     * publish, and the keeper (me_run neither splits nor nests another). */
    {
        int part = g_refresh_part, saved_preview = t_editor_preview_pass;
        if (!g_mark_depth++) me_lookups_open();
        __try {
            if (preview_scope) t_editor_preview_pass = 1;
            g_refresh_part = SH_MODSERVE_PART_ALL;
            ready = me_run(&plan, phase);
            g_refresh_part = part;
            {
                me_keep keep = { 0 };
                sh_process_heap_scope heap = { 0 };
                int refs = 0;
                keep.mark = mark.ok ? &mark : NULL;
                keep.catalog = preview_scope && !plan.blocked;
                /* Inside process heap 0, as registration: an object created here outlives every map. */
                if (sh_process_heap_enter(&g_heap, &heap)) {
                    __try { refs = sh_modserve_editor_refs(&plan, me_keep_ref, &keep); }
                    __finally { if (!sh_process_heap_leave(&heap)) me_log("%s: process heap scope did not balance", phase); }
                }
                if (refs && (keep.kept || keep.missing))
                    me_log("%s: %d decl(s) editor rows point at kept for the session (%d created here, %d parsed here, %d older), %d already permanent, %d not found",
                           phase, keep.kept, keep.created, keep.loaded, keep.older, keep.permanent, keep.missing);
            }
            g_mark_depth--;
            if (mark.ok) {
                sh_modserve_raised raised;
                if (sh_modserve_watermark_raise(g_res_head, &mark, &raised) && raised.created)
                    me_log("%s: %u resource(s) the rows' closure created kept for the session (%u new, %u lists): %s",
                           phase, raised.raised, raised.created, raised.lists, raised.summary);
                else if (!raised.lists) me_log("%s: resource lists could not be walked after the pass; closure not raised", phase);
            }
            sh_modserve_watermark_free(&mark);
            if (!g_mark_depth) me_lookups_close(phase, "rows' closure");
            if (preview_scope) me_reload_ungated_ex(phase, 0, 1);
        } __finally {
            g_refresh_part = part;
            t_editor_preview_pass = saved_preview;
        }
    }
    me_keep_resources(phase, 0);
    for (i = 0; i < plan.count; ++i) {
        if (plan.steps[i].rank != SH_MODSERVE_RANK_SEDEF) continue;
        if (plan.steps[i].ready == 1) rows_ok++;
        else rows_failed++;
    }
    InterlockedExchange(&g_modserve_editor_ok, rows_ok);
    InterlockedExchange(&g_modserve_editor_failed, rows_failed);
    if (complete) *complete = ready == plan.count && !plan.blocked && !rows_failed;
    me_log("%s%seditor rows registered in %.1f ms (%d rows; %d of %d steps ready, %d blocked; %d new to this pass)",
           editor ? "" : phase, editor ? "" : ": ", me_now_ms() - t0, rows_ok, ready < 0 ? 0 : ready, plan.count,
           plan.blocked, todo ? *todo : 0);
    count = plan.count;
    sh_modserve_plan_free(&plan);
    return count;
}

/* The passes' common start: mod virtual-texture families first (a material binds to its family only if the
 * record exists when the material is parsed), mod sound banks once the sound system is up (modsound.h), then
 * bundle strings of an index published off the main thread. */
static void me_pass_prelude(const char *phase)
{
    /* Retired index tables are freed at the start of an outermost pass. */
    if (me_on_main() == 1 && !g_mark_depth) {
        (void)sh_modserve_index_retire();
        me_ensure_play_hang_limit();
    }
    sh_modvt_before_pass(phase);
    sh_modsound_before_pass(phase);
    (void)sh_strids_scope_check();   /* string edits follow the open map's declared mods */
    (void)sh_strids_refresh_pending();
}

/* Snapshot the builder's complete editor registry. Release its lock before
 * admission, construction or any call that can publish another resource. */
static int me_extend_palette(void *palette)
{
    const unsigned char *m;
    void **decls = NULL;
    int n = 0, added = 0;
    __try { m = me_manager("snapEditorEntityDef"); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    if (!m) return 0;
    CRITICAL_SECTION *lock = me_lock();
    if (!lock) return 0;
    __try {
        void *const *items = *(void *const *const *)(m + ME_LIST_ENTRIES);
        n = *(const int *)(m + ME_LIST_COUNT);
        if (items && n > 0 && n <= PAL_MAX) {
            decls = malloc((size_t)n * sizeof *decls);
            if (decls) memcpy(decls, items, (size_t)n * sizeof *decls);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { n = 0; }
    me_unlock(lock);
    if (decls && n)
        added = sh_timeline_tile_extend_rows(g_palette_rows, palette, decls, n, me_palette_check_row);
    free(decls);
    return added;
}

int sh_modserve_palette_before_build(void *extend)
{
    int first = !InterlockedExchange(&g_editor_pass_done, 1), todo = 0, saved_building = t_in_palette_before_build;
    int added = 0, saved_changed = t_palette_changed;
    t_in_palette_before_build = 1;
    t_palette_changed = 0;
    __try {
        if (first && me_on_main() == 1) {
            /* Even stock rooms query the catalog for model bounds after
             * palette construction. Overlap the first read with that work. */
            sh_imgpreview_prepare();
            sh_ms_boot_wait_for_map();
        }
        g_building_revision = g_bound ? sh_modserve_row_revision() : 0;
        int forced = InterlockedExchange(&g_palette_wanted, 0);
        int dirty = InterlockedExchange(&g_palette_reparse_dirty, 0);
        if (!extend || first || saved_building || forced || dirty || me_on_main() != 1 || me_in_play() != 0 ||
            g_play_entry || sh_modserve_scope_mode_get() != SH_MODSERVE_MODE_EDITOR) {
            sh_tl_rows_free(g_palette_rows);
            g_palette_rows = NULL;
        }
        me_pass_prelude("editor");
        if (!g_bound) __leave;
        if (!sh_modserve_active()) { me_reparse_early("editor", 0); __leave; }
        me_enable_resource_tracking();
        (void)sh_companions_ensure("editor");
        /* A palette pass is the editor's: the PLAY mode a hub launch set at its launch boundary (modpublished.c),
         * which nothing ends, must not refuse undeclared rows' sources here (the editor's tick resets it too). */
        if (sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_PLAY && me_in_play() != 1 && me_on_main() == 1 &&
            sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR) > 0)
            (void)sh_modserve_scope_apply("editor");
        int complete = 0;
        int ready = me_editor_rows("editor", first, &todo, &complete);
        if (first) sh_modserve_boot_reads_done();
        if (ready < 0) g_building_revision = 0;
        if (ready == SH_MODSERVE_RESTART_REQUIRED) __leave;
        (void)me_refresh_direct_actors();
        if (complete && g_palette_rows && !t_palette_changed && g_building_revision == sh_modserve_row_revision())
            added = me_extend_palette(extend);
    } __finally {
        sh_tl_rows_free(g_palette_rows);
        g_palette_rows = NULL;
        t_palette_changed = saved_changed;
        t_in_palette_before_build = saved_building;
    }
    return added;
}

int sh_modserve_launch_preload(const char *why)
{
    const char *phase = "launch";
    char (*h)[SH_MODSERVE_HASH_HEX + 1] = NULL;
    const char **list = NULL;
    double t0 = me_now_ms();
    int n, i, rows_todo = 0, map_todo = 0, map_steps = 0, unknown = 0;
    if (!why || !why[0]) why = "hub launch";
    if (!g_bound || !sh_modserve_active()) return 0;
    if (me_on_main() != 1) {
        me_log("%s: %s: decls not parsed at the gate (not on the main thread); the level load parses them", phase, why);
        return -1;
    }
    if (me_in_play() == 1) return 0;
    me_pass_prelude(phase);
    me_enable_resource_tracking();
    (void)sh_companions_ensure(phase);
    /* The hub's own mode, as the palette pass resets it: a PLAY mode left from a previous launch would refuse
     * undeclared rows' sources and the level load's palette pass would register them anyway. The launch sets PLAY
     * right after this pass (sh_modui_scope_launch). */
    if (sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_PLAY && sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR) > 0)
        (void)sh_modserve_scope_apply(phase);
    /* 1. The editor rows and their closure, as an editor entry registers
     * them; otherwise the level load's palette pass is the first to. */
    if (me_rig_conflict(NULL, 0, 0)) return SH_MODSERVE_RESTART_REQUIRED;
    InterlockedExchange(&g_editor_pass_done, 1);
    (void)me_editor_rows(phase, 0, &rows_todo, NULL);
    /* 2. The launched map's declared builds (the listing its parse made):
     * normally its parse's map pass settled all of it this frame. */
    n = sh_modserve_scope_hashes(NULL, 0);
    if (n > 0) {
        h = (char (*)[SH_MODSERVE_HASH_HEX + 1])calloc((size_t)n, sizeof *h);
        list = (const char **)calloc((size_t)n, sizeof *list);
    }
    if (n > 0 && h && list) {
        sh_modserve_plan plan;
        n = sh_modserve_scope_hashes(h, n);
        for (i = 0; i < n; ++i) list[i] = h[i];
        (void)sh_modsound_stock_before_map(list, n);
        if (sh_modserve_plan_bundles(list, n, &plan, &unknown) >= 0) {
            if (sh_modserve_map_prune(&plan)) g_placement_partial = 1;
            map_steps = plan.count;
            map_todo = plan.count ? sh_modserve_plan_unvisited(&plan) : 0;
            if (map_todo) {
                g_anim_pass = 1;
                (void)me_run(&plan, phase);
                me_ledger_sweep(phase);
                g_anim_pass = 0;
            }
            sh_modserve_plan_free(&plan);
        }
    } else if (n > 0) me_log("%s: %s: the declared builds were not checked (out of memory)", phase, why);
    free(list);
    free(h);
    me_log("%s: %s: decls parsed at the gate, before the level load, in %.1f ms: %d editor-row step(s) and %d of the "
           "map's %d declared step(s) were new (%d declared build(s), %d not installed); the level load's passes find "
           "them parsed", phase, why, me_now_ms() - t0, rows_todo, map_todo, map_steps, n > 0 ? n : 0, unknown);
    return rows_todo + map_todo;
}


static int me_count_mod_rows(void *palette, int *rows)
{
    void *entries = NULL;
    int count = 0, i, mods = 0;
    *rows = -1;
    if (!palette || !sh_read_ptr((unsigned char *)palette + PAL_ENTRIES_OFF, &entries) ||
        !sh_read_i32((unsigned char *)palette + PAL_COUNT_OFF, &count)) return -1;
    *rows = count;
    if (!entries || count <= 0 || count > PAL_MAX) return 0;
    for (i = 0; i < count; ++i) {
        void *sedef = NULL, *name = NULL;
        const unsigned char *entry = (const unsigned char *)entries + (size_t)i * PAL_STRIDE;
        int is_mod = 0;
        if (!sh_read_ptr(entry, &sedef) || !sedef || !sh_read_ptr((unsigned char *)sedef + SEDEF_NAME_OFF, &name) || !name)
            continue;
        __try { is_mod = sh_modserve_note_palette_row((const char *)name); }
        __except (EXCEPTION_EXECUTE_HANDLER) { is_mod = 0; }
        mods += is_mod;
    }
    return mods;
}

#ifdef SH_DIAG   /* developer diagnostics: the diagnostic build only */
/* 'sh_mods palette check': where each palette row's owned strings live. The Play build sorts the palette in place
 * and copies every row through the row copy constructor, so a row string outside the process heap is read after
 * the Play transition frees it (for example clipModelName, entry+0x228). */
#define PAL_STR_FIELDS 6
#define PAL_CHECK_LIST 16
static const unsigned me_pal_str_off[PAL_STR_FIELDS] = { 0x168, 0x1a0, 0x1f8, 0x228, 0x258, 0x350 };
static const char *const me_pal_str_name[PAL_STR_FIELDS] =
    { "display name", "model", "+0x1f8", "clipModelName", "clipModel type", "door lock message" };


/* 0 none, 1 process, 2 persist, 3 map, 4 not committed (released), 5 no
 * recognisable allocator header. */
static int me_ptr_class(const void *data, char *why, size_t cap)
{
    MEMORY_BASIC_INFORMATION mbi;
    const char *h;
    why[0] = 0;
    if (!data) return 0;
    memset(&mbi, 0, sizeof mbi);
    if (!VirtualQuery(data, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT) {
        _snprintf_s(why, cap, _TRUNCATE, "not committed (state 0x%lx)", (unsigned long)mbi.State);
        return 4;
    }
    h = sh_apply_engine_block_heap_name(data);
    strncpy_s(why, cap, h, _TRUNCATE);
    if (!strncmp(h, "MAP", 3)) return 3;
    if (!strncmp(h, "PERSIST", 7)) return 2;
    if (!strncmp(h, "PROCESS", 7)) return 1;
    return 5;
}

static void me_palette_check(void)
{
    static const char *const cls[] = { "none", "process heap", "persistent heap", "MAP heap", "released memory", "unknown header" };
    unsigned char *palette = (unsigned char *)sh_timeline_tile_palette();
    void *entries = NULL;
    int count = 0, i, f, c, listed = 0, rows_bad = 0, rec_bad = 0, targets_bad = 0, sorts = 0, unscoped = 0, guarded = 0;
    unsigned inline_n = 0, by_class[6] = { 0 };
    char why[96], line[400];
    if (!palette || !sh_read_ptr(palette + PAL_ENTRIES_OFF, &entries) || !sh_read_i32(palette + PAL_COUNT_OFF, &count) ||
        !entries || count <= 0 || count > PAL_MAX) {
        sh_printf("sh_mods palette check: no editor palette yet\n");
        return;
    }
    {
        int ac = me_ptr_class(entries, why, sizeof why);
        _snprintf_s(line, sizeof line, _TRUNCATE, "palette check: %d rows; the array at %p is in %s (%s)", count, entries,
                    cls[ac], why);
        sh_printf("sh_mods %s\n", line);
        me_log("%s", line);
    }
    for (i = 0; i < count; ++i) {
        const unsigned char *entry = (const unsigned char *)entries + (size_t)i * PAL_STRIDE;
        void *sedef = NULL, *name = NULL, *record = NULL;
        const char *sedef_name = "?";
        int row_bad = 0;
        if (sh_read_ptr(entry, &sedef) && sedef && sh_read_ptr((unsigned char *)sedef + SEDEF_NAME_OFF, &name) && name)
            sedef_name = (const char *)name;
        if (sedef && (sh_modserve_is_mod_sedef(sedef_name) ||
                      !_strnicmp(sedef_name, SH_DIRECT_ACTOR_ID, sizeof SH_DIRECT_ACTOR_ID - 1)) &&
            !me_palette_entity(sedef, NULL, 0)) {
            ++targets_bad;
            row_bad = 1;
        }
        for (f = 0; f < PAL_STR_FIELDS; ++f) {
            const unsigned char *s = entry + me_pal_str_off[f];
            void *data = NULL;
            unsigned len = 0;
            if (!sh_read_ptr(s + 0x10, &data) || !sh_read_u32(s + 8, &len)) continue;
            if (!data || data == (const void *)(s + 0x1c)) { ++inline_n; continue; }
            c = me_ptr_class(data, why, sizeof why);
            ++by_class[c];
            if (c >= 3) {
                row_bad = 1;
                if (listed < PAL_CHECK_LIST) {
                    ++listed;
                    __try {
                        _snprintf_s(line, sizeof line, _TRUNCATE, "palette check: row %d %s: %s (+0x%x) data %p, %u chars: %s", i,
                                    sedef_name, me_pal_str_name[f], me_pal_str_off[f], data, len, why);
                    } __except (EXCEPTION_EXECUTE_HANDLER) {
                        _snprintf_s(line, sizeof line, _TRUNCATE, "palette check: row %d: %s (+0x%x) data %p: %s", i,
                                    me_pal_str_name[f], me_pal_str_off[f], data, why);
                    }
                    sh_printf("sh_mods %s\n", line);
                    me_log("%s", line);
                }
            }
        }
        /* The record is an interior pointer (no header of its own): only a
         * released or map-heap block start counts. */
        if (sh_read_ptr(entry + 0x150, &record) && record && (c = me_ptr_class(record, why, sizeof why)) >= 3 && c <= 4) {
            ++rec_bad;
            row_bad = 1;
            if (listed < PAL_CHECK_LIST) {
                ++listed;
                __try {
                    _snprintf_s(line, sizeof line, _TRUNCATE, "palette check: row %d %s: record (+0x150) %p: %s", i, sedef_name,
                                record, why);
                } __except (EXCEPTION_EXECUTE_HANDLER) {
                    _snprintf_s(line, sizeof line, _TRUNCATE, "palette check: row %d: record (+0x150) %p: %s", i, record, why);
                }
                sh_printf("sh_mods %s\n", line);
                me_log("%s", line);
            }
        }
        rows_bad += row_bad;
    }
    _snprintf_s(line, sizeof line, _TRUNCATE,
                "palette check: strings: %u inline, %u process heap, %u persistent heap, %u MAP heap, %u released, %u unknown; "
                "%d unsafe row(s), %d records, %d entity definition targets%s",
                inline_n, by_class[1], by_class[2], by_class[3], by_class[4], by_class[5], rows_bad, rec_bad, targets_bad,
                rows_bad ? "; the next Play build would read them after the map heap is freed" : "");
    sh_printf("sh_mods %s\n", line);
    me_log("%s", line);
    sh_timeline_tile_sorts(&sorts, &unscoped, &guarded);
    _snprintf_s(line, sizeof line, _TRUNCATE, "palette check: sort guard %s; %d sort(s) this session, %d outside process heap 0",
                guarded ? "installed" : "NOT installed", sorts, unscoped);
    sh_printf("sh_mods %s\n", line);
    me_log("%s", line);
}
#endif

void sh_modserve_palette_after_build(void *palette)
{
    int rows, mods;
    sh_modserve_palette_rebuilt();
    InterlockedExchange(&g_palette_revision, g_building_revision);
    if (g_bound && me_on_main() == 1) {
        g_palette_rows = sh_tl_rows_capture(palette, me_palette_parent);
        if (!g_palette_rows) me_log("palette: row dependencies unavailable; using complete builds");
    }
    if (!sh_modserve_active() && !sh_modserve_has_actor_rows()) return;
    mods = me_count_mod_rows(palette, &rows);
    me_log("palette built: %d rows, %d from installed bundles", rows, mods);
    /* A mod row the game's type-info cache lacks is served its default tree
     * by the product; one line says how many rows that is. */
    if (mods > 0) sh_modtypeinfo_after_palette(palette);
}

int modserve_palette_rebuild_requested(void) { return me_build_palette(0); }

static int me_build_palette(int extend)
{
    int before = -1, after = -1, r, main = me_on_main();
    double t0;
    if (main != 1) {
        me_log("palette rebuild refused: %s", main ? "the main thread is unknown" : "not on the main thread");
        return 0;
    }
    /* The module palette (editor+0x206c0, FUN_141213220) is built against the entity palette and is not re-run
     * here; whether it keeps entity-row pointers across this rebuild is not established. */
    t0 = me_now_ms();
    r = extend ? sh_timeline_tile_sync_palette(&before, &after) : sh_timeline_tile_rebuild_palette(&before, &after);
    switch (r) {
    case SH_TL_REBUILD_OK:
        me_log("palette rebuilt in %.1f ms: %d rows before, %d after", me_now_ms() - t0, before, after);
        return 1;
    case SH_TL_REBUILD_BUSY:
        me_log("palette rebuild refused: the editor holds an entity or a wire (%d rows)", before);
        return 0;
    case SH_TL_REBUILD_HEAP:
        me_log("palette rebuild refused: process heap 0 could not be entered (%d rows)", before);
        return 0;
    case SH_TL_REBUILD_DISABLED:
        me_log("palette rebuild refused: disabled after an unbalanced heap scope earlier this session");
        return 0;
    case SH_TL_REBUILD_FAULTED:
        me_log("palette rebuild FAULTED inside the builder: %d rows before, %d after", before, after);
        return 0;
    case SH_TL_REBUILD_HEAP_LEAVE:
        me_log("palette rebuild ran but the heap scope did not balance; rebuilds are disabled (%d -> %d rows)", before, after);
        return 0;
    default:
        me_log("palette rebuild unavailable: no editor seen yet or the palette build hook is not installed");
        return 0;
    }
}

static const char *me_rebuild_reason(int r)
{
    switch (r) {
    case SH_TL_REBUILD_BUSY: return "the editor holds an entity or a wire";
    case SH_TL_REBUILD_HEAP: return "process heap 0 could not be entered";
    case SH_TL_REBUILD_DISABLED: return "disabled after an unbalanced heap scope earlier this session";
    case SH_TL_REBUILD_FAULTED: return "the builder FAULTED";
    case SH_TL_REBUILD_HEAP_LEAVE: return "the heap scope did not balance; rebuilds are now disabled";
    default: return "no palette build hook";
    }
}

static int pal_ready(void *context)
{
    const unsigned char *palette = sh_timeline_tile_palette();
    int rows;
    void *entries;
    (void)context;
    return palette && sh_read_ptr(palette + PAL_ENTRIES_OFF, &entries) && entries &&
           sh_read_i32(palette + PAL_COUNT_OFF, &rows) && rows > 0 && rows <= PAL_MAX;
}

/* Linear over the rows (about 1,300 on 13954591): the array is sorted by the
 * synthesized record's inherit name, not by sedef name. */
static int pal_contains(const char *key, int inherit)
{
    const unsigned char *palette = sh_timeline_tile_palette();
    void *entries = NULL;
    int count = 0;
    if (!palette || !key || !sh_read_ptr(palette + PAL_ENTRIES_OFF, &entries) || !entries ||
        !sh_read_i32(palette + PAL_COUNT_OFF, &count) || count <= 0 || count > PAL_MAX) return 0;
    for (int i = 0; i < count; i++) {
        const unsigned char *entry = (const unsigned char *)entries + (size_t)i * PAL_STRIDE;
        void *record = NULL, *name = NULL;
        /* The native pasted entity matches the prototype's inherit; registration matches the editor declaration. */
        if (!sh_read_ptr(entry + (inherit ? 0x150 : 0), &record) || !record ||
            !sh_read_ptr((const unsigned char *)record + (inherit ? 0x58 : SEDEF_NAME_OFF), &name) || !name) continue;
        __try { if (!_stricmp(key, name)) return 1; }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    return 0;
}

static int pal_has(void *context, const char *sedef_name)
{
    (void)context;
    return pal_contains(sedef_name, 0);
}

/* Refresh can register an entityDef before the palette is rebuilt.
 * Check the current declarations too, skipping rows the mod removed or replaced. */
static int pal_has_actor(const char *actor)
{
    const unsigned char *manager;
    int found = 0;
    CRITICAL_SECTION *lock;
    __try { manager = me_manager("snapEditorEntityDef"); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    if (!manager) return 0;
    void *wanted = NULL;
    if (me_decl_held("entityDef", actor, 0, &wanted, NULL, NULL) != 1) return 0;
    lock = me_lock();
    __try {
        const unsigned char *const *items = *(const unsigned char *const *const *)(manager + ME_LIST_ENTRIES);
        int count = *(const int *)(manager + ME_LIST_COUNT);
        for (int i = 0; items && i < count && count <= PAL_MAX && !found; ++i) {
            const unsigned char *d = items[i], *target;
            const char *row;
            if (!d || *(const void *const *)(d + ME_RES_LIST) != manager || d[RES_STATE_OFF] & 3) continue;
            row = *(const char *const *)(d + SEDEF_NAME_OFF);
            target = *(const unsigned char *const *)(d + SEDEF_ENTITYDEF_OFF);
            if (!row || !target || !_strnicmp(row,SH_DIRECT_ACTOR_ID,sizeof(SH_DIRECT_ACTOR_ID)-1)) continue;
            if (target != wanted) continue;
            if (!_strnicmp(row,"mods/",5)) {
                char *request = sh_textf("generated/decls/snapeditorentitydef/%s.decl",row);
                found = request && sh_modserve_lookup(request, NULL);
                free(request);
            } else found = 1;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { found = 0; }
    me_unlock(lock);
    return found;
}

static int pal_admit_actor(const char *actor, const char *row)
{
    const char *type = "snapEditorEntityDef";
    char path[160];
    unsigned state = 0, lifetime = 0;
    int loaded = 0;
    sh_process_heap_scope heap = {0};
    me_closure kept = {0};
    void *sedef = NULL;
    me_enable_resource_tracking();
    if (!sh_process_heap_enter(&g_heap, &heap)) return 0;
    __try {
        snprintf(path, sizeof path, "snapeditorentitydef/%s.decl", row);
        if (sh_modserve_actor_enabled(row) && me_decl_held(type, row, 0, &sedef, &state, &lifetime) == 1 &&
            lifetime == 4 && !(state & 3) && me_palette_entity(sedef, actor, 0)) loaded = 1;
        else {
            me_closure_begin(&kept);
            if (op_source_registered(NULL, type, row) == 1 || op_register_file(NULL, type, row, path)) {
                loaded = op_load(NULL, type, row, 1, &state, &lifetime) == 1 &&
                         me_decl_held(type, row, 0, &sedef, NULL, NULL) == 1 && me_palette_entity(sedef, actor, 0);
            }
        }
        if (loaded) {
            char request[192], fx[1024];
            size_t length = 0;
            snprintf(request, sizeof request, "generated/decls/%s", path);
            unsigned char *bytes = me_peek(request, &length);
            if (!bytes) loaded = 0;
            else {
                if (sh_modregistry_decl_string((const char *)bytes, length, "fxDecl", fx, sizeof fx) && fx[0]) {
                    void *list = me_manager("fx");
                    unsigned char *effect = list ? g_decl(list, fx, 0) : NULL;
                    loaded = sh_modserve_palette_reference(effect, 1);
                }
                HeapFree(GetProcessHeap(), 0, bytes);
            }
        }
    } __finally {
        if (kept.counted) me_closure_end(&kept, "direct actor", "editor row references");
        if (!sh_process_heap_leave(&heap)) loaded = 0;
    }
    me_log("direct actor: %s editor identity for '%s'", loaded ? "registered" : "could not register", actor);
    return loaded;
}

static int me_refresh_direct_actors(void)
{
    if (!g_bound || !sh_timeline_actor_filter_ready() || me_on_main() != 1) return 0;
    return sh_modserve_refresh_actor_rows(pal_has_actor, pal_admit_actor);
}

int sh_modserve_direct_actor_map_uses(const char *json, size_t len)
{
    return g_bound && sh_timeline_actor_filter_ready() && me_on_main() == 1 &&
        sh_modserve_uses_stock_actor(json, len, pal_has_actor);
}

void sh_modserve_prepare_direct_actors(const char *json, size_t len)
{
    if (!g_bound || !sh_timeline_actor_filter_ready() || me_on_main() != 1) return;
    sh_direct_iter_reset();
    me_rebuild_actor_rows(sh_modserve_direct_actor_rows(json, len, pal_has_actor, pal_admit_actor));
}

static void me_rebuild_actor_rows(int changed)
{
    int before, after;
    if (changed && pal_ready(NULL) && sh_timeline_tile_rebuild_palette(&before,&after) != SH_TL_REBUILD_OK)
        InterlockedExchange(&g_palette_wanted, 1);
}

void sh_modserve_prepare_prefab_actors(const char *json, size_t len, const struct sh_modmanifest_list *rows)
{
    if (!g_bound || !sh_timeline_actor_filter_ready() || me_on_main() != 1) return;
    me_rebuild_actor_rows(sh_modserve_prefab_actor_rows(json, len, rows, pal_has_actor, pal_admit_actor));
}

void sh_modserve_finish_prefab_actors(const char *json, size_t len)
{
    if (!g_bound || !sh_timeline_actor_filter_ready() || me_on_main() != 1) return;
    me_rebuild_actor_rows(sh_modserve_finish_actor_rows(json, len, pal_has_actor, pal_admit_actor));
}

void sh_modserve_restore_direct_actors(void)
{
    if (!g_bound || !sh_timeline_actor_filter_ready() || me_on_main() != 1) return;
    me_rebuild_actor_rows(sh_modserve_restore_actor_rows(pal_has_actor, pal_admit_actor));
}

void sh_modserve_ensure_direct_actor(const char *cls, const char *actor)
{
    if (!g_bound || !sh_timeline_actor_filter_ready() || me_on_main() != 1) return;
    me_rebuild_actor_rows(sh_modserve_ensure_actor_row(cls, actor, pal_has_actor, pal_admit_actor));
}

const void *sh_modserve_find_actor_sedef(const char *actor)
{
    const unsigned char *manager, *found_stock = NULL, *found_direct = NULL;
    CRITICAL_SECTION *lock;
    if (!actor || !*actor) return NULL;
    __try { manager = me_manager("snapEditorEntityDef"); } __except (EXCEPTION_EXECUTE_HANDLER) { return NULL; }
    if (!manager) return NULL;
    void *wanted = NULL;
    if (me_decl_held("entityDef", actor, 0, &wanted, NULL, NULL) != 1) return NULL;
    lock = me_lock();
    __try {
        const unsigned char *const *items = *(const unsigned char *const *const *)(manager + ME_LIST_ENTRIES);
        int count = *(const int *)(manager + ME_LIST_COUNT);
        for (int i = 0; items && i < count && count <= PAL_MAX && !found_stock; ++i) {
            const unsigned char *d = items[i], *target;
            const char *row;
            if (!d || *(const void *const *)(d + ME_RES_LIST) != manager || d[RES_STATE_OFF] & 3) continue;
            row = *(const char *const *)(d + SEDEF_NAME_OFF);
            target = *(const unsigned char *const *)(d + SEDEF_ENTITYDEF_OFF);
            if (!row || !target) continue;
            if (target != wanted) continue;
            if (!_strnicmp(row, SH_DIRECT_ACTOR_ID, sizeof(SH_DIRECT_ACTOR_ID) - 1)) {
                if (!found_direct && sh_modserve_actor_enabled(row)) found_direct = d;
            } else if (!_strnicmp(row, "mods/", 5)) {
                char *request = sh_textf("generated/decls/snapeditorentitydef/%s.decl", row);
                if (request && sh_modserve_lookup(request, NULL)) found_stock = d;
                free(request);
            } else {
                found_stock = d;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { found_stock = NULL; found_direct = NULL; }
    me_unlock(lock);
    return found_stock ? found_stock : found_direct;
}

int sh_modserve_prefab_rows(const char *const *inherits, size_t count, const char **missing)
{
    int rebuilt = 0, before = -1, after = -1;
    if (missing) *missing = NULL;
    for (size_t i = 0; i < count; i++) {
        if (pal_contains(inherits[i], 1)) continue;
        if (!rebuilt && me_on_main() == 1 && g_bound) {
            rebuilt = 1;
            int r = sh_timeline_tile_rebuild_palette(&before, &after);
            if (r == SH_TL_REBUILD_OK && pal_contains(inherits[i], 1)) continue;
            me_log("prefab: palette %d -> %d; %s is missing (%s)", before, after, inherits[i],
                   r == SH_TL_REBUILD_OK ? "row not admitted" : me_rebuild_reason(r));
        }
        if (missing) *missing = inherits[i];
        return 0;
    }
    return 1;
}

static int pal_rebuild(void *context, int *before, int *after)
{
    (void)context;
    return sh_timeline_tile_rebuild_palette(before, after);
}

static int pal_extend(void *context, int *before, int *after)
{
    (void)context;
    return sh_timeline_tile_sync_palette(before, after);
}

/* Inside the load gate, after activation and before the map parses: rows the
 * built palette lacks are registered by the rebuild's editor pass, so the
 * validator's palette lookup finds them. One call per activation. */
static void me_sync_rows(const char *const *bundle_hashes, int n, const char *phase)
{
    int placement = !strcmp(phase, "place in map") || !strcmp(phase, "editor placement") ||
                    !strcmp(phase, "prefab placement");
    const sh_modserve_palette_ops ops = { NULL, pal_ready, pal_has, placement ? pal_extend : pal_rebuild };
    sh_modserve_rows_sync res;
    double t0 = me_now_ms();
    int r = sh_modserve_map_rows_sync(bundle_hashes, n, &ops, &res);
    if (r < 0) { me_log("map rows: check refused (out of memory)"); return; }
    if (!r) return;
    if (res.rebuild == SH_TL_REBUILD_OK)
        me_log("map rows: %d of %d editor row(s) missing from the palette; %d registered, %d now in the palette; "
               "palette rebuilt in %.1f ms (%d -> %d rows)", res.missing, res.rows, res.registered, res.admitted,
               me_now_ms() - t0, res.rows_before, res.rows_after);
    else
        me_log("map rows: %d of %d editor row(s) missing from the palette; rebuild refused after %.1f ms: %s "
               "(%d rows); the map's placed rows will not validate", res.missing, res.rows, me_now_ms() - t0,
               me_rebuild_reason(res.rebuild), res.rows_before);
}

/* The ledger's backstop at a map pass (modledger.h): a name the provider served whose bytes differ from what the
 * open map serves, that the engine holds and the scope marks did not settle, is refreshed in place by its type's
 * mechanism (decls re-parsed; models, images and anims reloaded); a held skeleton or other raw type has no
 * in-place route and is reported. Stock paths and paths the map does not serve are left to the marks. Main
 * thread, inside process heap 0. */
typedef struct me_sweep_item { const char *request; } me_sweep_item;
typedef struct me_sweep { me_sweep_item *v; int n, cap, dropped; } me_sweep;

static void me_sweep_collect(void *context, const sh_modledger_rec *rec)
{
    me_sweep *s = (me_sweep *)context;
    sh_modledger_ident now;
    sh_modserve_hit hit;
    if (!rec->request) return;
    if (sh_modserve_source_current(rec->id.source, rec->id.text, rec->id.length)) return;
    if (!sh_modserve_placement_tracks(rec->request)) return;
    if (!me_now_ident(rec->request, &now) || sh_modledger_same(&rec->id, &now)) return;
    if (sh_modserve_is_surface(rec->request)) return;   /* the game's own bytes: never refreshed */
    if (!sh_modserve_lookup(rec->request, &hit) || hit.is_shadow) return;
    if (s->n == s->cap) {
        /* Every name is checked: the list grows (no count of the product's own). */
        int cap = s->cap ? s->cap * 2 : 256;
        me_sweep_item *grown = (me_sweep_item *)realloc(s->v, sizeof *grown * (size_t)cap);
        if (!grown) { s->dropped++; return; }
        s->v = grown;
        s->cap = cap;
    }
    s->v[s->n++].request = rec->request;
}

static void me_ledger_sweep(const char *phase)
{
    me_sweep *s;
    me_held_set held;
    me_reparse decls;
    me_raw raw;
    sh_process_heap_scope heap = { 0 };
    int i, restart = 0;
    char restart_first[300] = "";
    if (!g_bound || me_on_main() != 1 || !g_res_head || me_rig_conflict(NULL, 0, 0)) return;
    s = (me_sweep *)calloc(1, sizeof *s);
    if (!s) return;
    sh_modserve_read_begin();
    __try { (void)sh_modledger_each(me_sweep_collect, s); }
    __finally { sh_modserve_read_end(); }
    if (!s->n) { free(s->v); free(s); return; }
    if (!me_held_collect(&held, 0)) { me_log("%s: ledger: resource lists could not be walked", phase); me_held_free(&held); free(s->v); free(s); return; }
    me_held_sort(&held);
    memset(&decls, 0, sizeof decls);
    memset(&raw, 0, sizeof raw);
    raw.cap = s->n;
    raw.names = (me_raw_name *)calloc((size_t)raw.cap, sizeof *raw.names);
    if (!raw.names || !sh_process_heap_enter(&g_heap, &heap)) {
        me_log("%s: ledger: %d held name(s) with other bytes not refreshed (%s)", phase, s->n,
               raw.names ? "process heap scope unavailable" : "out of memory");
        free(raw.names); me_held_free(&held); free(s->v); free(s);
        return;
    }
    __try {
        char *name = NULL;
        int smodel_started = 0;
        for (i = 0; i < s->n; ++i) {
            char type[SH_MB_TYPE_CAP];
            const me_held *h;
            sh_modserve_hit hit;
            const char *rq = s->v[i].request;
            free(name);
            name = NULL;
            if (!sh_mb_logical_name(rq, type, &name)) continue;
            h = me_held_find_request(&held, type, name, rq);
            if (!h || (h->state & 2)) continue;   /* not held loaded: its next load reads the current bytes */
            if (!strncmp(rq, "generated/decls/", 16)) {
                if (sh_modserve_lookup(rq, &hit)) (void)me_reparse_one(&decls, type, name, rq, hit.bundle_id);
                continue;
            }
            if (!_stricmp(type, "baseModel") || !_stricmp(type, "model") || !_stricmp(type, "image") ||
                (!_stricmp(type, "anim") && g_anim_pass)) {
                if (!_stricmp(type, "model") && !smodel_started) {
                    sh_static_model_reload_begin();
                    smodel_started = 1;
                }
                raw.names[raw.n].name = h->name;
                raw.names[raw.n].request = rq;
                raw.names[raw.n].kind = me_raw_kind(type);
                raw.n++;
                me_raw_one(&raw, h->cls, h->obj, h->name);
                continue;
            }
            restart++;
            if (strlen(restart_first) + strlen(name) + 16 < sizeof restart_first)
                _snprintf_s(restart_first + strlen(restart_first), sizeof restart_first - strlen(restart_first),
                            _TRUNCATE, "%s%s %s", restart_first[0] ? ", " : "", type, name);
        }
        free(name);
        if (raw.anims) (void)me_anim_dependents(&raw, &decls);
        me_editor_children(&decls, phase);
    } __finally {
        if (!sh_process_heap_leave(&heap)) me_log("%s: ledger: heap scope did not balance", phase);
    }
    for (i = 0; i < decls.tally.ntypes; ++i)
        me_log("%s: ledger: re-parsed %s (%s%s)", phase, decls.tally.types[i].type, decls.tally.types[i].names,
               sh_modledger_tally_truncated(&decls.tally.types[i]) ? ", ..." : "");
    me_log("%s: ledger: %d held name(s) carried other bytes than the open map serves: %d decl(s) re-parsed, %d model(s), "
           "%d image(s) and %d anim(s) reloaded (%d failed, %d refused)%s%s%s", phase, s->n + s->dropped,
           decls.reparsed, raw.models, raw.images, raw.anims, decls.failed + raw.failed + raw.faulted, raw.refused,
           restart ? "; needs a restart (no in-place route): " : "", restart_first,
           s->dropped ? "; out of memory: more not checked" : "");
    free(raw.names);
    me_held_free(&held);
    free(s->v);
    free(s);
}

int modserve_activate_bundles(const char *const *bundle_hashes, int n)
{
    int main = me_on_main();
    /* A new map: the last one's mod scripts end (they start at its Play). */
    if (main == 1) sh_script_hooks_gate(SH_SCRIPT_GATE_MAP_LOAD);
    if (main == 1) sh_clip_events_map_end();
    if (main == 1) sh_attach_tags_map_end();
    if (main == 1) sh_sync_clock_map_end();
    if (main == 1) sh_phase_sync_map_end();
    if (main == 1) sh_pose_driver_map_end();
    if (main == 1) sh_ai_gore_map_end();
    /* Companions follow the index at every map load, a map with no rows included. */
    if (main == 1) (void)sh_companions_ensure("map");
    /* Request a VT sync even for vanilla maps so exited boards release VT records and resident locks. */
    if (main == 1) sh_modvt_request_sync();
    /* A map without manifest rows: nothing to do, nothing logged. */
    if (n <= 0 || !bundle_hashes) { if (main == 1) me_activated_set(NULL, 0); return 0; }
    if (main != 1) {
        me_log(main < 0 ? "activation refused: main thread identity unavailable" :
                          "activation refused: not on the main thread");
        return -1;
    }
    if (!g_bound) { me_log("activation refused: decl registry unavailable"); return -1; }
    return me_activate_bundles(bundle_hashes, n, "map", 1);
}

/* A plan of only permanent parsed objects is a no-op for registration
 * and load. Consult the live registry every time. Stay on the regular
 * path if even one entry might need a source, a check or a native load. */
static int me_placement_held(const sh_modserve_plan *plan)
{
    if (!sh_modserve_placement_active() || plan->blocked) return 0;
    for (int i = 0; i < plan->count; ++i) {
        const sh_modserve_step *s = &plan->steps[i];
        unsigned state = 0, lifetime = 0;
        if (s->blocked || s->shadow || me_decl_held(s->type, s->name, 0, NULL, &state, &lifetime) != 1 ||
            (state & 7) || !sh_modserve_load_left_to_engine(lifetime, state, s->persist)) return 0;
        if (!_stricmp(s->type, "animWeb")) {
            char *model = NULL;
            char *request = sh_textf("generated/decls/%s", s->reg_path);
            int check = request ? sh_modserve_animweb_check(request, &g_ops, &model) : -1;
            free(request);
            free(model);
            if (check) return 0;
        }
    }
    return 1;
}

static int me_activate_bundles(const char *const *bundle_hashes, int n, const char *phase, int map_load)
{
    sh_modserve_plan plan;
    int unknown = 0, ready;
    double t0;
    double start = me_now_ms();
    const char *rig = me_rig_conflict(bundle_hashes, n, 0);
    /* The attempt is what is recorded: a refused or failed activation is not owed again until the listing names
     * another build, so the placement poll does not repeat it every second. */
    me_activated_set(bundle_hashes, n);
    if (rig) {
        me_log("%s: loaded skeleton changed: %s. %s", phase, rig, SH_MODSERVE_RIG_RESTART);
        return SH_MODSERVE_RESTART_REQUIRED;
    }
    double checked = me_now_ms();
    sh_modvt_before_pass(phase);
    double vt = me_now_ms();
    sh_modsound_before_pass(phase);
    double banks = me_now_ms();
    /* Stock banks the declared bundles' borrowed sound events need (modsound.h). */
    (void)sh_modsound_stock_before_map(bundle_hashes, n);
    double sound = me_now_ms();
    (void)sh_strids_scope_check();
    (void)sh_strids_refresh_pending();
    double strings = me_now_ms();
    me_enable_resource_tracking();
    t0 = me_now_ms();
    if (sh_modserve_plan_bundles(bundle_hashes, n, &plan, &unknown) < 0) { me_log("activation refused: out of memory"); return -1; }
    if (map_load && sh_modserve_map_prune(&plan)) g_placement_partial = 1;
    if (!map_load && (!strcmp(phase, "editor placement") ||
        (sh_modserve_placement_active() && (!strcmp(phase, "place in map") || !strcmp(phase, "prefab placement"))))) {
        int skipped = sh_modserve_placement_prune(&plan);
        if (plan.count && me_placement_held(&plan)) {
            skipped += plan.count;
            plan.count = 0;
        }
        if (skipped) g_placement_partial = 1;
        if (skipped && !plan.count) {
            sh_modserve_gates gates;
            sh_modserve_requirements_apply(me_gate_ops(), phase, &gates);
        }
        me_log("%s: %d plan steps retained, %d already registered or outside the placed rows", phase, plan.count, skipped);
    }
    /* Only a map load can reload held animations in place. */
    double planned = me_now_ms();
    g_anim_pass = map_load && me_in_play() != 1;
    if (plan.count) ready = me_run(&plan, phase);
    else { me_refresh_apply(phase, 0, NULL); me_reparse_early(phase, 0); me_reload_ungated(phase, 0); ready = 0; }
    double ran = me_now_ms();
    me_ledger_sweep(phase);
    double swept = me_now_ms();
    g_anim_pass = 0;
    if (map_load && g_anims_waited) {
        int left = sh_modserve_refresh_pending_anims();
        if (!left) {
            me_log("map: the %d anim(s) that waited for a map load are settled (reloaded in place or already held); "
                   "none wait now", g_anims_waited);
            g_anims_waited = 0;
        } else if (left != g_anims_waited) {
            me_log("map: %d of the %d anim(s) that waited are settled; %d still wait", g_anims_waited - left,
                   g_anims_waited, left);
            g_anims_waited = left;
        }
    }
    me_log("%s: activated %d bundles (%d steps, %d ready, %d blocked, %d not installed) in %.1f ms", phase, n - unknown,
           plan.count, ready < 0 ? 0 : ready, plan.blocked, unknown, me_now_ms() - t0);
    sh_modserve_plan_free(&plan);
    if (ready >= 0) {
        me_sync_rows(bundle_hashes, n, phase);
        me_log("%s: activation timings prelude=%.2f strings=%.2f plan=%.2f run=%.2f ledger=%.2f rows=%.2f resources=%.2f "
               "rig=%.2f vt=%.2f banks=%.2f stockbanks=%.2f", phase,
               sound-start, strings-sound, planned-t0, ran-planned, swept-ran, me_now_ms()-swept, t0-strings,
               checked-start, vt-checked, banks-vt, sound-banks);
        if (!t_in_palette_before_build && !g_play_entry && me_in_play() != 1 &&
            InterlockedCompareExchange(&g_palette_reparse_dirty, 0, 0) && sh_timeline_tile_palette()) {
            me_rebuild_palette_after_reparse(phase, NULL);
            if (me_palette_pending()) me_refresh_watch();
        }
    }
    return ready;
}

static void me_print_bundle(void *context, const char *id, const char *hash, int admitted, const char *cause,
                            int files, int place)
{
    (void)context;
    char *name;
    (void)id;
    name = sh_modserve_bundle_label(hash);
    sh_printf("  %s%s: %s%s  %d files\n", name ? name : "a mod", place ? " (a map's own copy)" : "",
              admitted ? "in use" : "cannot be used: ", admitted ? "" : cause, files);
    free(name);
}

static void me_print_line(void *context, const char *line) { (void)context; sh_printf("  %s\n", line); }

static int me_rebuild_main(void *context) { (void)context; return modserve_palette_rebuild_requested(); }

#ifdef SH_DIAG   /* developer diagnostics: the diagnostic build only */
/* `sh_mods held [filter]`: the census of level-4 resources whose names the product served, by type, then the
 * ledger itself. */
#define ME_HELD_TYPES 24
#define ME_HELD_LINES 200
typedef struct me_census_type { char type[40]; int count; char names[240]; } me_census_type;
typedef struct me_census {
    const me_held_set *held;
    const char *filter;
    me_census_type types[ME_HELD_TYPES];
    int ntypes, records, held4, held1, lines, skipped;
} me_census;

static me_census_type *me_census_slot(me_census *c, const char *type)
{
    int i;
    for (i = 0; i < c->ntypes; ++i) if (!_stricmp(c->types[i].type, type)) return &c->types[i];
    if (c->ntypes == ME_HELD_TYPES) return &c->types[ME_HELD_TYPES - 1];
    strncpy_s(c->types[c->ntypes].type, sizeof c->types[c->ntypes].type, type, _TRUNCATE);
    return &c->types[c->ntypes++];
}

static void me_census_visit(void *context, const sh_modledger_rec *rec)
{
    me_census *c = (me_census *)context;
    char type[SH_MB_TYPE_CAP], *name = NULL;
    const me_held *h = NULL;
    c->records++;
    if (rec->request && sh_mb_logical_name(rec->request, type, &name))
        h = me_held_find_request(c->held, type, name, rec->request);
    if (h) {
        (void)sh_modledger_bind(rec->request, h->obj);
        if (h->lifetime == 4) {
            me_census_type *t = me_census_slot(c, type);
            size_t at = strlen(t->names);
            c->held4++;
            t->count++;
            if (at + strlen(name) + 3 < sizeof t->names)
                _snprintf_s(t->names + at, sizeof t->names - at, _TRUNCATE, "%s%s", at ? ", " : "", name);
        } else c->held1++;
    }
    free(name);
    if (c->filter && c->filter[0] && !sh_modledger_name_contains(rec->request, c->filter)) return;
    if (c->lines >= ME_HELD_LINES) { c->skipped++; return; }
    c->lines++;
    sh_printf("  %s  bundle %016llx  %s %016llx  %llu bytes  served %ld  %s%s\n", rec->request ? rec->request : "?",
              (unsigned long long)rec->id.bundle, rec->id.kind == SH_MODLEDGER_ID_SHA ? "sha256" : "fnv64",
              (unsigned long long)rec->id.file, (unsigned long long)rec->id.length, rec->serves,
              !h ? "not held" : h->lifetime == 4 ? "held at level 4" : "held at level 1",
              h && (h->state & 2) ? " (not loaded)" : h && (h->state & 1) ? " (failed or default)" : "");
}

static void me_print_held(const char *filter)
{
    me_held_set held;
    me_census c;
    sh_modledger_stats st;
    int i;
    sh_modledger_get_stats(&st);
    if (!me_held_collect(&held, 0)) {
        sh_printf("sh_mods held: the resource lists could not be walked%s\n",
                  g_res_head ? "" : " (decl_resource_head unresolved)");
        me_held_free(&held);
        return;
    }
    me_held_sort(&held);
    memset(&c, 0, sizeof c);
    c.held = &held;
    c.filter = filter;
    sh_printf("sh_mods held: ledger: %u of %u request path(s) recorded, %lu serve(s), %s%s; %d resource(s) in %d list(s)%s\n",
              st.records, st.cap, st.serves, st.complete ? "complete" : "incomplete",
              st.overflow ? " (no memory for more records)" : !st.complete ? " (the provider served before the ledger was bound)" : "",
              held.n, held.lists, g_res_lock ? "" : " (walked without the resource lock)");
    sh_printf("sh_mods held: ledger records%s%s:\n", filter && filter[0] ? " matching " : "", filter && filter[0] ? filter : "");
    (void)sh_modledger_each(me_census_visit, &c);
    if (c.skipped) sh_printf("  ... %d more\n", c.skipped);
    sh_printf("sh_mods held: level 4 names the product served: %d (%d more held at level 1); by type:%s\n", c.held4,
              c.held1, c.ntypes ? "" : " none");
    for (i = 0; i < c.ntypes; ++i)
        sh_printf("  %s %d: %s%s\n", c.types[i].type, c.types[i].count, c.types[i].names,
                  strlen(c.types[i].names) + 8 >= sizeof c.types[i].names ? ", ..." : "");
    {
        int skel = 0;
        for (i = 0; i < c.ntypes; ++i) if (!_stricmp(c.types[i].type, "skeleton")) skel = c.types[i].count;
        sh_printf("sh_mods held: skeletons a mod serves held at level 4: %d (%s)\n", skel,
                  skel ? "a changed one keeps its bytes until a restart" : "none; a mod skeleton is read again at each map load");
    }
    me_held_free(&held);
}
#endif

int sh_modserve_command(void *args, const char *verb)
{
    idCmdArgs *a = (idCmdArgs *)args;
    const char *arg = cmd_argv(a, 2);
    if (!verb || !_stricmp(verb, "status")) {
        sh_modserve_stats st;
        sh_modserve_get_stats(&st);
        sh_printf("sh_mods: %d of %d mods in use, %d files; %d game files replaced; %d files several mods provide\n",
                  st.bundles_admitted, st.bundles_seen, st.files, st.shadows, st.conflicts);
        me_log("status: %d paths, %d composed; index %.1f ms; served %lu opens (%lu cache hits, %lu read failures), "
               "%lu probe answers; editor rows %d ready, %d failed; registry %s, probe %s",
               st.keys, st.conflicts_composed, st.build_ms, st.opens_served, st.cache_hits, st.open_failures,
               st.probe_claims, st.editor_rows_registered, st.editor_rows_failed, g_bound ? "bound" : "unavailable",
               !g_probe_orig ? "not hooked" : me_tracks_content() ? "hooked" : "idle");
        sh_modserve_each_bundle(me_print_bundle, NULL);
        (void)sh_modserve_scope_report(me_print_line, NULL);
        (void)sh_modserve_requirements_report(me_print_line, NULL);
        {
            sh_modserve_diff d;
            sh_modserve_last_diff(&d);
            if (d.pending)
                sh_printf("sh_mods: refresh: %d change(s) pending%s; they apply on returning to the editor or at the next "
                          "map load ('sh_mods refresh' in the editor applies them now)\n", d.pending,
                          me_in_play() == 1 ? " (Play is running)" : "");
        }
        sh_modvt_print_status();
        sh_modsound_print_status();
        return 1;
    }
#ifdef SH_DIAG
    if (!_stricmp(verb, "held")) {
        me_print_held(arg);
        return 1;
    }
#endif
    if (!_stricmp(verb, "rescan") || !_stricmp(verb, "refresh")) {
        sh_modserve_refresh r;
        int n = sh_modserve_index_rescan();
        me_enable_resource_tracking();
        if (me_on_main() == 1) (void)sh_companions_ensure("rescan");
        if (n < 0) sh_printf("sh_mods: the mods folder could not be read; try again.\n");
        else sh_printf("sh_mods: mods folder read again: %d mods in use.\n", n);
        if (n >= 0) {
            g_refresh_echo = 1;
            (void)sh_modserve_refresh_after_rescan(&r);
            g_refresh_echo = 0;
            sh_printf("sh_mods: refresh: %s\n", r.note);
        }
        return 1;
    }
    if (!_stricmp(verb, "palette")) {
        sh_run_on_main_fn run = NULL;
        int result = 0;
#ifdef SH_DIAG
        if (arg && !_stricmp(arg, "check")) { me_palette_check(); return 1; }
#endif
        if (!arg || _stricmp(arg, "rebuild")) { sh_printf("usage: sh_mods palette rebuild\n"); return 1; }
        if (me_on_main() == 1) result = modserve_palette_rebuild_requested();
        else {
            sh_apply_engine_get_run_on_main(&run);
            if (!run || run(NULL, me_rebuild_main, NULL, 3000, &result) != 1) {
                sh_printf("sh_mods: the Toybox could not be rebuilt now; try again.\n");
                return 1;
            }
        }
        if (result) sh_printf("sh_mods: the Toybox was rebuilt.\n");
        else sh_printf("sh_mods: the Toybox could not be rebuilt now (let go of the object you are holding and try "
                       "again).\n");
        return 1;
    }
    return 0;
}
