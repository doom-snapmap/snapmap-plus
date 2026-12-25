/* Editor operations behind the shared UI interface. Field offsets are build-dependent; SEH contains access
 * faults, but a readable incompatible layout can still produce incorrect engine state. */
#include "script/script_runtime.h"
#include "safe_read.h"
#include "../common/profile_dir.h"
#include <windows.h>
#include <shlobj.h>
#include <knownfolders.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "snapmap_plus_iface.h"
#include "iface_engine.h"
#include "editor_placed_names.h"
#include "edit_pair.h"
#include "engine_cvar_read.h"
#include "apply_engine.h"
#include "nav_bake.h"
#include "signatures.h"
#include "engine_globals.h"
#include "backend_log.h"
#include "typeinfo.h"
#include "decl_text.h"
#include "preview.h"
#include "imgpreview.h"
#include "megapreview.h"
#include "soundpreview.h"
#include "prefabpreview.h"
#include "valid_class_map.h"
#include "wiring_cleandirect.h"
#include "snapstack.h"
#include "rawmap.h"
#include "grid_room_native.h"
#include "diag_status.h"
#include "module_observe.h"
#include "editor_delete.h"
#include "editor_undo.h"
#include "module_prefab.h"
#include "timeline_tile.h"
#include "budget_table.h"
#include "modscope.h"
#include "modui.h"
#include "commands.h"
#include "process_heap_scope.h"
#include "modserve.h"
#include "modpublish.h"
#include "engine_build.h"
#include "feature_health.h"
#include "config_json.h"
#include "map_settings.h"
#include "asset_inspect.h"
#include "asset_explorer_scene.h"
#include "asset_explorer_output.h"
#include "map_render.h"
#include "map_bounds.h"
#include "editor_settings.h"
#include "sdk_logic_node.h"
#include "player_skin.h"
#include "player_hud.h"
#include "../common/text.h"

/* Editor layout. */
/* RVA for re-derivation only; runtime uses editor_singleton. The editor is an inline object, not a pointer
 * slot: recover the this address passed to its in-place constructor. */
#define EDITOR_SINGLETON_PINNED_RVA   SH_RVA(0x2F6AD18u, 0x2FB2C08u)
#define ED_SEL_OBJ_OFF         0x204d0      /* editor+0x204d0 -> selection object ptr */
#define ED_CAMERA_ORIGIN_OFF   0x170        /* camera origin vec3 (returned by the method at editor vtable +0xD8) */
#define ED_MAP_OBJ_OFF         0x204c8      /* editor+0x204c8 -> loaded-map object ptr (null off-editor) */
#define ED_SCREEN_OFF          0x21088      /* editor+0x21088 -> menu-screen object (Toast arg0) */
#define ED_ENTITY_MODE_OFF     0x23618      /* Editor state: 1 ModuleMode, 2 EntityMode. */
/* EntityMode is inline at editor +0x22330. Native selection changes also update mode +0x1AC and dirty
 * +0xBB8; array-only changes break native deselect/Delete/Move. */
#define ED_MODE_OBJ_OFF        0x22330      /* editor+0x22330 -> inline EntityMode object (= GetMode(editor, 2)) */
#define MODE_SEL_STATE_OFF     0x1ac        /* mode+0x1ac -> 1 = idle/nothing selected, 2 = an entity is selected */
#define MODE_DIRTY_OFF         0xBB8        /* mode+0xBB8 -> redraw/dirty flag (set alongside every state write) */
#define MODE_STATE_IDLE        1
#define MODE_STATE_SELECTED    2

#define SEL_IDS_OFF            0x80         /* selObj+0x80 -> int* selected ids */
#define SEL_COUNT_OFF          0x88         /* selObj+0x88 -> int selected count */
#define SEL_HOVERED_OFF        0x2c         /* selObj+0x2c -> looked-at/hovered entity id */
/* Manipulation capture moves selected entities to the scratch layer and stores the original layers
 * positionally, so changing the selection makes Escape restore records onto the wrong entities. */
#define MAP_ENT_LAYER_ARR_OFF  0x6f0        /* mapObj+0x6f0 -> int* per-entity layer/module index */
#define MAP_SCRATCH_LAYER_OFF  0x758        /* mapObj+0x758 -> int, the scratch/working layer id */
/* Loaded-map tables that format module-qualified entity references. */
#define LM_ENTINST_ARR_OFF     0x6f0        /* per-entity instance index; == module count means no module */

/* Lists hide non-base-layer entities unless the dev-layer cvar (snapEdit_enableDevLayer) is enabled;
 * native picking also intersects a dev-layer mask. */
#define ENT_LAYER_BITS_OFF     0x160        /* entity[id]+0x160 -> layer bitmask (uint) */
#define DEVL_CVAR_VALUE_OFF    0x30         /* idCVar+0x30 -> current integer value (== cvars.c value note) */
/* Audit RVA only; runtime resolves cvar_system_slot from a signed code reference. */
#define DEVL_CVAR_NAME         "snapEdit_enableDevLayer"
#define ENT_DECL_OFF           0x8          /* *(ent+8) -> the entity's decl object (classname blob root) */
#define IDSTR_SIZE             0x30         /* sizeof(idStr) for the toast title/text temporaries */

/* Entity-state fields. */
#define ENT_DISPLAYNAME_LEN_OFF 0x178      /* Display name length. */
#define ENT_DISPLAYNAME_PTR_OFF 0x180      /* entity[id]+0x180 -> displayname data ptr */
#define ENT_DISPLAYNAME_FIELD   0x170      /* entity[id]+0x170 -> displayname idStr field (SET target) */
#define DEFSUB_SRC_PTR_OFF      0x140      /* defsub+0x140 -> canonical decl-source text data ptr (vt+0x30 get) */
#define DEFSUB_SRC_LEN_OFF      0x138      /* defsub+0x138 -> canonical decl-source text len (s32) */
#define DEFSUB_CLASS_OFF        0x60       /* Interned classname pointer slot. */

/* The display name is a full idStr, assigned through IdStrAssignCStr to keep length, data and SSO/heap
 * ownership; class/inherit are pooled pointer slots and use IdStrAssign instead. Audit RVA only. */

/* Asset registry node layout; decl dropdowns use the separate typeinfo walk. */
#define DECL_NAME_OFF           0x08        /* decl object -> name char* (*decl + 8) */

#define SEL_MAX_IDS            65536        /* sanity cap on a selection/array count (stale-obj guard) */

/* Engine call signatures. */
typedef void  (*add_to_sel_fn)(void *selObj, int id);
typedef void  (*clear_sel_fn)(void *selObj);
typedef void  (*toast_fn)(void *screen, void *titleIdStr, void *textIdStr);
typedef void *(*idstr_ctor_fn)(void *self, const char *cstr);
typedef void  (*idstr_dtor_fn)(void *self);

typedef void  (*idstr_assign_fn)(void *dstField, const char *cstr);          /* Interned pointer assignment for class/inherit. */
typedef void  (*idstr_opassign_fn)(void *idStrField, const char *cstr);      /* Full idStr assignment for display name. */
typedef void  (*decl_src_rebuild_fn)(void *defsub, const char *src, int one);
typedef void *(*get_decls_fn)(const char *type_name);

/* Resolved engine state. */
static const uint8_t *g_editor   = NULL;   /* glb_resolve("editor_singleton"); NULL = unresolved */
static add_to_sel_fn  g_add_sel  = NULL;
static clear_sel_fn   g_clear_sel= NULL;
static toast_fn       g_toast    = NULL;
static idstr_ctor_fn  g_idstr_ctor = NULL;
static idstr_dtor_fn  g_idstr_dtor = NULL;

static idstr_assign_fn    g_idstr_assign = NULL;   /* +0x78/+0x80 set className/inherit (idPoolStr fields) */
static idstr_opassign_fn  g_idstr_opassign = NULL; /* +0x128 set displayName (FULL idStr field entity+0x170) */
static decl_src_rebuild_fn g_decl_rebuild = NULL;  /* +0x40 Save-to-Decl rebuild */
static get_decls_fn       g_get_decls     = NULL;  /* +0x110 enum-decls-of-resclass (GetDeclsOfType) */
static const uint8_t     *g_cvarsys_slot  = NULL;  /* glb_resolve("cvar_system_slot"); NULL = unresolved */
static void              *g_devlayer_cvar = NULL;  /* cached snapEdit_enableDevLayer idCVar* (lazy; dev-layer gate) */
static sh_process_heap_api g_mods_heap;
static volatile LONG  g_installed = 0;

/* Fault Shield recovery uses the same bound process-heap API for SetState. */
extern void sh_recovery_set_process_heap(const sh_process_heap_api *api);

const uint8_t *sh_iface_engine_editor_base(void)
{
    return g_editor;
}

/* Guarded primitive reads. */

/* Return the editor when its loaded-map pointer is readable and nonnull.
 * This pointer can persist in the HUB; it is not a visibility/readiness gate. */
static const uint8_t *editor_session(void)
{
    if (!g_editor || sh_script_dev_locked()) return NULL;
    void *mapObj = NULL;
    if (!sh_read_ptr(g_editor + ED_MAP_OBJ_OFF, &mapObj) || mapObj == NULL) return NULL;
    return g_editor;
}

/* Window visibility follows the editor screen pointer. Map and selection
 * pointers can persist in the HUB and produce false positives. Re-derive
 * by comparing the editor session fields in the editor and after HUB exit. */
static int slot_editor_ready(sh_iface *self)
{
    (void)self;
    if (!g_editor || sh_script_dev_locked()) return 0;
    void *screen = NULL;
    if (!sh_read_ptr(g_editor + ED_SCREEN_OFF, &screen)) return 0;
    return screen != NULL ? 1 : 0;
}

/* EntityMode is state 2. The loaded-map guard alone does not prove the
 * editor window is active; visibility uses slot_editor_ready separately. */
static int slot_is_entity_mode(sh_iface *self)
{
    (void)self;
    const uint8_t *ed = editor_session();
    if (!ed) return 0;
    int m = 0;
    if (!sh_read_i32(ed + ED_ENTITY_MODE_OFF, &m)) return 0;
    return m == 2 ? 1 : 0;
}


static void *selection_object(void)
{
    const uint8_t *ed = editor_session();
    if (!ed) return NULL;
    void *sel = NULL;
    if (!sh_read_ptr(ed + ED_SEL_OBJ_OFF, &sel)) return NULL;
    return sel;
}

/* Write the camera origin through its inline vec3. */
static void slot_set_editor_vec3(sh_iface *self, const float *xyz)
{
    (void)self;
    const uint8_t *ed = editor_session();
    if (!ed || !xyz) return;
    float *dst = (float *)((uintptr_t)ed + ED_CAMERA_ORIGIN_OFF);
    __try { dst[0] = xyz[0]; dst[1] = xyz[1]; dst[2] = xyz[2]; }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}

/* Read camera origin; clear output when the read is unavailable. */
static void slot_get_editor_vec3(sh_iface *self, float *out_xyz)
{
    (void)self;
    if (!out_xyz) return;
    out_xyz[0] = out_xyz[1] = out_xyz[2] = 0.0f;
    const uint8_t *ed = editor_session();
    if (!ed) return;
    const float *src = (const float *)(ed + ED_CAMERA_ORIGIN_OFF);
    __try { out_xyz[0] = src[0]; out_xyz[1] = src[1]; out_xyz[2] = src[2]; }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}

/* the entity-ptr array {array, count} off the loaded-map object; 0 on no map / fault. */
static int entity_array(void **out_array, uint32_t *out_count)
{
    const uint8_t *ed = editor_session();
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

/* one entity ptr by id (the 8-byte array slot); NULL if out of range / fault. */
static void *entity_ptr(void *array, uint32_t count, int id)
{
    if (id < 0 || (uint32_t)id >= count) return NULL;
    void *e = NULL;
    if (!sh_read_ptr((const uint8_t *)array + (size_t)id * 8, &e)) return NULL;
    return e;
}

/* Shared interface slots. */

/* Copy at most max selected IDs and return the count written. */
static int slot_get_selection(sh_iface *self, int *out_ids, int max)
{
    (void)self;
    void *sel = selection_object();
    if (!sel || !out_ids || max <= 0) return 0;
    int count = 0;
    if (!sh_read_i32((const uint8_t *)sel + SEL_COUNT_OFF, &count)) return 0;
    if (count <= 0 || count > SEL_MAX_IDS) return 0;
    void *arr = NULL;
    if (!sh_read_ptr((const uint8_t *)sel + SEL_IDS_OFF, &arr) || arr == NULL) return 0;
    int n = count < max ? count : max;
    int written = 0;
    for (int i = 0; i < n; i++) {

        uint32_t id = 0;
        if (!sh_read_u32((const uint8_t *)arr + (size_t)i * 4, &id)) break;
        out_ids[written++] = (int)id;
    }
    return written;
}


/* Detect an active positional manipulation or held gesture. Selection mutation
 * would corrupt Escape restoration; idle and normal EntityMode selection are safe
 * even when a module-less entity (layer == module_count) is selected. */
static int manipulation_in_progress(void)
{
    /* A native editor action owns the selection until its commit phase ends. */
    if (sh_editor_delete_native_pending()) return 2;
    const uint8_t *ed = editor_session();
    if (!ed) return 1;                       /* Unknown editor: refuse mutation. */
    void *mapObj = NULL, *sel = NULL;
    if (!sh_read_ptr(ed + ED_MAP_OBJ_OFF, &mapObj) || !mapObj) return 1;
    if (!sh_read_ptr(ed + ED_SEL_OBJ_OFF, &sel) || !sel) return 1;

    int editor_state = 0;
    if (sh_read_i32(ed + ED_ENTITY_MODE_OFF, &editor_state) && editor_state == 2) {
        int mode_state = 0;
        if (!sh_read_i32(ed + ED_MODE_OBJ_OFF + MODE_SEL_STATE_OFF, &mode_state)) return 1;
        return (mode_state == MODE_STATE_IDLE || mode_state == MODE_STATE_SELECTED) ? 0 : 1;
    }

    int count = 0;
    if (!sh_read_i32((const uint8_t *)sel + SEL_COUNT_OFF, &count)) return 1;
    if (count < 0) return 1;
    if (count == 0) return 0;
    if (count > SEL_MAX_IDS) return 1;

    void *ids = NULL, *layers = NULL;
    if (!sh_read_ptr((const uint8_t *)sel + SEL_IDS_OFF, &ids) || !ids) return 1;
    if (!sh_read_ptr((const uint8_t *)mapObj + MAP_ENT_LAYER_ARR_OFF, &layers) || !layers) return 1;
    int scratch = 0;
    if (!sh_read_i32((const uint8_t *)mapObj + MAP_SCRATCH_LAYER_OFF, &scratch)) return 1;

    for (int i = 0; i < count; i++) {
        uint32_t id = 0;
        if (!sh_read_u32((const uint8_t *)ids + (size_t)i * 4, &id)) return 1;
        int layer = 0;
        if (!sh_read_i32((const uint8_t *)layers + (size_t)id * 4, &layer)) return 1;
        if (layer == scratch) return 1;
    }
    return 0;
}

/* Expose the selection-mutation guard so the UI can explain refusals:
 * 1 for a grab or unreadable state, 2 while a native action finishes. */
static int slot_manipulation_in_progress(sh_iface *self)
{
    (void)self;
    return manipulation_in_progress();
}


/* Consume the published preview, owned. */
static char *slot_get_preview(sh_iface *self)
{
    (void)self;
    return sh_preview_take();
}

/* Stage asynchronous preview work; null/empty cancels and releases pending output. */
static void *slot_preview_event(sh_iface *self)
{
    (void)self;
    return sh_preview_event();
}

static int slot_request_preview(sh_iface *self, const char *name)
{
    (void)self;
    if (!name || !*name) { sh_preview_cancel(); return 1; }
    const char *asset = name;
    int kind = SH_PREVIEW_KIND_AUTO;
    const size_t image_prefix_len = sizeof(SH_PREVIEW_IMAGE_ROUTE_PREFIX) - 1;
    if (strncmp(asset, SH_PREVIEW_IMAGE_ROUTE_PREFIX, image_prefix_len) == 0) {
        asset += image_prefix_len;
        kind = SH_ASSET_IMAGE;
    }
    if (!*asset) { sh_preview_cancel(); return 1; }
    sh_preview_request_kind(asset, kind);
    sh_megapreview_wake();
    return 1;
}


/* The selected asset catalog, whole; invalid kinds return NULL. */
static char *slot_list_assets(sh_iface *self, int kind)
{
    (void)self;
    return sh_imgpreview_list(kind);
}

/* Read the material's atlas rectangle from installed data. */
static int slot_material_rect(sh_iface *self, const char *name, int *out_xywh)
{
    (void)self;
    return sh_megapreview_rect(name, out_xywh);
}

/* Main thread only: audition an indexed sound, or stop on null/empty name. */
static int slot_sound_preview(sh_iface *self, const char *name)
{
    (void)self;
    if (!name || !name[0]) { sh_soundpreview_stop(); return 0; }
    return sh_soundpreview_play(name);
}

/* The reason the latest image preview failed, and the reason the latest audition was refused. */
static char *slot_preview_failure(sh_iface *self)
{
    (void)self;
    return sh_preview_failure();
}

static char *slot_sound_refusal(sh_iface *self)
{
    (void)self;
    return sh_soundpreview_refusal();
}

/* Main thread only: hold audition cvars for the browser session to avoid
 * audio suspend/resume on every preview click. */
static void slot_sound_session(sh_iface *self, int on)
{
    (void)self;
    sh_soundpreview_set_session(on);
}

static void slot_sound_params(sh_iface *self, float volume, float speed)
{
    (void)self;
    sh_soundpreview_set_params(volume, speed);
}

/* The entityDef's own model, from decl/installed data. */
static int prefab_def_model(const char *inherit_name, char *out_model, int out_capacity)
{
    if (out_capacity <= 0) return 0;
    /* Spawners can inherit an editor helper model. Prefer the installed
     * spawnerEntityPair.entityStatic route to display the actual pickup. */
    if (inherit_name && strstr(inherit_name, "spawner") &&
        sh_prefabpreview_resolve_model(inherit_name, out_model, (size_t)out_capacity)) return 1;
    if (sh_typeinfo_inherit_model(inherit_name, out_model, (size_t)out_capacity)) return 1;
    /* Follow the installed spawner-to-pickup model chain if live lookup missed. */
    return sh_prefabpreview_resolve_model(inherit_name, out_model, (size_t)out_capacity);
}

/* The model the editor draws for the palette row that owns the inherit: the row's live renderInfo, else the
 * installed sedef text. Demons and the player start have no renderModelInfo; their rows name an md6. */
static int prefab_editor_model(const char *inherit_name, char *out_model, int out_capacity,
                               float size[3], int *have_size)
{
    char sedef[260], model[512], file_model[512];
    float live_size[3], file_size[3];
    int row, file = 0;
    *have_size = 0;
    if (out_capacity <= 0) return 0;
    row = sh_budget_table_row_model(inherit_name, sedef, sizeof sedef, model, sizeof model, live_size);
    if (!(row & SH_BT_ROW_FOUND)) return 0;
    if (!(row & SH_BT_ROW_MODEL) || !(row & SH_BT_ROW_SIZE))
        file = sh_prefabpreview_editor_model(sedef, file_model, sizeof file_model, file_size);
    if (!(row & SH_BT_ROW_MODEL) && (file & SH_PREFAB_DEFAULT_MODEL))
        memcpy(model, file_model, sizeof model);
    if (row & SH_BT_ROW_SIZE) { memcpy(size, live_size, sizeof live_size); *have_size = 1; }
    else if (file & SH_PREFAB_DEFAULT_SIZE) { memcpy(size, file_size, sizeof file_size); *have_size = 1; }
    if (!(row & SH_BT_ROW_MODEL) && !(file & SH_PREFAB_DEFAULT_MODEL)) return 0;
    if (!sh_prefabpreview_is_mesh_name(model) || strlen(model) >= (size_t)out_capacity) return 0;
    memcpy(out_model, model, strlen(model) + 1);
    return 1;
}

/* Draw what the editor draws: the entityDef's model when it is a mesh the
 * decoder handles, else the palette row's renderInfo model. Returns
 * SH_PREFAB_DEFAULT_MODEL, plus SH_PREFAB_DEFAULT_EDITOR for a row model. */
static int prefab_model_rule(const char *inherit_name, char *out_model, int out_capacity,
                             float size[3], int *have_size)
{
    char editor[512];
    int def = prefab_def_model(inherit_name, out_model, out_capacity);
    *have_size = 0;
    if (def && sh_prefabpreview_is_mesh_name(out_model)) {
        (void)prefab_editor_model(inherit_name, editor, sizeof editor, size, have_size);
        return SH_PREFAB_DEFAULT_MODEL;
    }
    if (prefab_editor_model(inherit_name, editor, sizeof editor, size, have_size) &&
        strlen(editor) < (size_t)out_capacity) {
        memcpy(out_model, editor, strlen(editor) + 1);
        return SH_PREFAB_DEFAULT_MODEL | SH_PREFAB_DEFAULT_EDITOR;
    }
    if (!def && out_capacity > 0) out_model[0] = '\0';
    return def ? SH_PREFAB_DEFAULT_MODEL : 0;
}

/* The decl readers below fill a model name into a field of this size and
 * refuse (no model) a name that does not fit; they never cut one. */
#define IE_MODEL_NAME_CAP 1024


static int slot_request_prefab_mesh(sh_iface *self, unsigned long generation, const char *model_name)
{
    (void)self;
    return sh_prefabpreview_request(generation, model_name);
}

static int slot_get_prefab_mesh(sh_iface *self, void **out)
{
    (void)self;
    return sh_prefabpreview_take(out);
}

/* Settings modal load/apply: built-in per-map toggles (Unlock View Distance, Unlock Map Bounds)
 * plus mod-declared typed map and editor settings. */
static int ie_mods_on_main(void);

typedef struct ie_settings_apply_ctx {
    int has_render;
    int render_on;
    int has_bounds;
    int bounds_on;
    sh_json_object *mod_changes;
    sh_json_object *comment_changes;
    char *error;
} ie_settings_apply_ctx;

static int ie_apply_map_settings_main(void *user)
{
    ie_settings_apply_ctx *ctx = (ie_settings_apply_ctx *)user;
    const uint8_t *ed = editor_session();
    void *map = NULL;
    int ok = 1;
    if (!ed || !sh_read_ptr(ed + ED_MAP_OBJ_OFF, &map) || !map) {
        ctx->error = sh_iface_text("Open a map before applying map settings.");
        return 0;
    }
    if (ctx->has_render) {
        sh_map_render r;
        sh_map_render_from_toggle(ctx->render_on, &r);
        if (sh_map_render_write(map, &r)) {
            sh_map_render_select(&r);
            (void)sh_editor_mark_modified_no_undo();
        } else {
            ok = 0;
            ctx->error = sh_iface_text("Unlock View Distance could not be updated.");
        }
    }
    if (ok && ctx->has_bounds) {
        sh_map_bounds b;
        sh_map_bounds_from_toggle(ctx->bounds_on, &b);
        sh_map_settings_set_bounds(&b);
        sh_map_bounds_select(&b);
        (void)sh_editor_mark_modified("Unlock Map Bounds");
    }
    if (ok && ctx->mod_changes && ctx->mod_changes->count > 0) {
        if (!sh_editor_settings_apply_typed(1, ctx->mod_changes)) {
            ok = 0;
            ctx->error = sh_iface_text("Custom map settings could not be updated.");
        }
    }
    if (ok && ctx->comment_changes && ctx->comment_changes->count > 0) {
        if (sh_map_settings_apply_decl_comments(ctx->comment_changes)) {
            (void)sh_editor_mark_modified_no_undo();
        } else {
            ok = 0;
            ctx->error = sh_iface_text("Declaration comments could not be saved.");
        }
    }
    return ok;
}

static int ie_parse_bool_json(const char *val, int *out)
{
    if (!val || !out) return 0;
    if (!strcmp(val, "true")) { *out = 1; return 1; }
    if (!strcmp(val, "false")) { *out = 0; return 1; }
    return 0;
}

static int slot_settings(sh_iface *self, sh_settings_call *call)
{
    if (!call) return 0;
    call->out = NULL;
    if (call->op == SH_SETTINGS_LOAD) {
        int map_open = (editor_session() != NULL && slot_editor_ready(self)) ? 1 : 0;
        sh_map_settings ms;
        int render_on, bounds_on;
        char *map_mod = NULL, *ed_mod = NULL, *schemas = NULL, *comments = NULL;
        sh_map_settings_current(&ms);
        render_on = sh_map_render_unlocked(&ms.render) ? 1 : 0;
        bounds_on = sh_map_bounds_overrides(&ms.bounds) ? 1 : 0;
        map_mod = sh_editor_settings_snapshot_json(1, NULL);
        ed_mod  = sh_editor_settings_snapshot_json(0, NULL);
        schemas = sh_player_hud_schemas(sh_skin_schemas(sh_sdk_logic_node_all_schemas_json()));
        comments = sh_map_settings_decl_comments_json(NULL);
        call->out = sh_iface_textf(
            "{\"mapOpen\":%s,\"mapRenderUnlocked\":%s,\"mapBoundsUnlocked\":%s,"
            "\"mapSettings\":%s,\"editorSettings\":%s,"
            "\"logicNodeSchemas\":%s,\"declComments\":%s}",
            map_open ? "true" : "false",
            render_on ? "true" : "false",
            bounds_on ? "true" : "false",
            map_mod ? map_mod : "[]",
            ed_mod ? ed_mod : "[]",
            schemas ? schemas : "{}",
            comments ? comments : "{}");
        free(map_mod);
        free(ed_mod);
        free(schemas);
        free(comments);
        return call->out != NULL;
    }
    if (call->op == SH_SETTINGS_APPLY) {
        sh_json_object changes = {0};
        const char *raw = call->changes_json;
        if (!raw || !*raw || !sh_json_parse_object(raw, strlen(raw), 16, &changes)) {
            call->out = sh_iface_text("Invalid settings payload.");
            return 0;
        }
        if (call->map_scope) {
            sh_json_object mod_changes = {0};
            sh_json_object comment_changes = {0};
            ie_settings_apply_ctx ctx;
            size_t i;
            int ok = 0;
            memset(&ctx, 0, sizeof ctx);
            ctx.mod_changes = &mod_changes;
            ctx.comment_changes = &comment_changes;
            for (i = 0; i < changes.count; ++i) {
                const char *k = changes.members[i].key;
                const char *v = changes.members[i].value_json;
                if (!strcmp(k, "__map.render_unlocked")) {
                    if (ie_parse_bool_json(v, &ctx.render_on)) ctx.has_render = 1;
                } else if (!strcmp(k, "__map.bounds_unlocked")) {
                    if (ie_parse_bool_json(v, &ctx.bounds_on)) ctx.has_bounds = 1;
                } else if (!strncmp(k, "__decl_comment:", 15)) {
                    const char *eid_key = k + 15;
                    if (*eid_key) (void)sh_json_object_set(&comment_changes, eid_key, v, 16);
                } else {
                    (void)sh_json_object_set(&mod_changes, k, v, 16);
                }
            }
            if (!ctx.has_render && !ctx.has_bounds && mod_changes.count == 0 && comment_changes.count == 0) {
                ok = 1;
            } else if (ie_mods_on_main() == 1) {
                ok = ie_apply_map_settings_main(&ctx);
            } else if (self && self->vtbl && self->vtbl->run_on_main) {
                int main_res = 0;
                if (self->vtbl->run_on_main(self, ie_apply_map_settings_main, &ctx, 2000, &main_res))
                    ok = main_res != 0;
                else
                    ctx.error = sh_iface_text("Timed out waiting for the editor thread.");
            } else {
                ctx.error = sh_iface_text("Editor thread bridge is unavailable.");
            }
            if (!ok && ctx.error) call->out = ctx.error;
            else sh_iface_text_free(ctx.error);
            sh_json_object_free(&comment_changes);
            sh_json_object_free(&mod_changes);
            sh_json_object_free(&changes);
            return ok;
        } else {
            int ok = sh_editor_settings_apply_typed(0, &changes);
            sh_json_object_free(&changes);
            if (!ok) call->out = sh_iface_text("Editor settings could not be saved.");
            return ok;
        }
    }
    return 0;
}

/* The View menu's navigation entry. The read itself runs on the game's thread
 * a frame later, so this only asks and reports. */
static char *slot_navmesh_view(sh_iface *self, int update)
{
    int state, floors = 0, walls = 0, pending, red = 0, rooms = 0;
    sh_nav_bake_summary sum;
    char note[2 * sizeof sum.first + 8];
    const char *why;
    size_t i, k = 0;
    (void)self;
    if (update) sh_apply_engine_nav_request_update();
    state = sh_apply_engine_nav_view_state();
    sh_nav_bake_volume_counts(&floors, &walls);
    /* Still working while the read is owed or the bake is on the worker. */
    pending = ((state & 2) || sh_nav_bake_preview_pending()) ? 1 : 0;
    sh_nav_bake_conflicts(&red, &rooms);
    sh_nav_bake_summary_get(&sum);
    /* The read's reason when the map was refused, else the first room that kept or lost something; JSON-escaped. */
    why = sum.have_map ? sum.first : sum.read_reason;
    for (i = 0; why[i] && k + 3 < sizeof note; i++) {
        unsigned char ch = (unsigned char)why[i];
        if (ch == '"' || ch == '\\') { note[k++] = '\\'; note[k++] = (char)ch; }
        else if (ch >= 0x20 && ch < 0x7f) note[k++] = (char)ch;
    }
    note[k] = 0;
    return sh_iface_textf("{\"stale\":%d,\"pending\":%d,\"floors\":%d,\"walls\":%d,"
                          "\"red\":%d,\"rooms\":%d,\"refused\":%d,\"total\":%d,\"built\":%d,"
                          "\"partial\":%d,\"left\":%d,\"note\":\"%s\"}",
                          (state & 1) ? 1 : 0, pending, floors, walls, red, rooms,
                          (state & 4) ? 1 : 0, sum.rooms, sum.built, sum.partial,
                          sum.boxes_left_out, note);
}

/* Sparse prefab state omits inherited scale; resolve defaults for preview dimensions. */
static int slot_resolve_prefab_defaults(sh_iface *self, const char *inherit_name, char **out_model,
                                        float *out_scale, int out_scale_count)
{
    char model[IE_MODEL_NAME_CAP];
    float size[3];
    int have_size = 0, rule;
    (void)self;
    if (out_model) *out_model = NULL;
    if (!out_model || !out_scale || out_scale_count < 3) return 0;
    int flags = sh_prefabpreview_resolve_defaults(inherit_name, model, sizeof model, out_scale);
    /* Keep live-model preference while the installed resolver supplies scale. */
    rule = prefab_model_rule(inherit_name, model, (int)sizeof model, size, &have_size);
    flags &= ~(SH_PREFAB_DEFAULT_MODEL | SH_PREFAB_DEFAULT_EDITOR);
    if (rule & SH_PREFAB_DEFAULT_MODEL) {
        if ((*out_model = sh_iface_text(model)) != NULL) flags |= rule;
    }
    if (out_scale_count >= 6 && have_size) {
        memcpy(out_scale + 3, size, sizeof size);
        flags |= SH_PREFAB_DEFAULT_SIZE;
    }
    return flags;
}

static void mode_set_selection_state(int state)
{
    const uint8_t *ed = editor_session();
    if (!ed) return;
    int editor_state = 0;
    if (!sh_read_i32(ed + ED_ENTITY_MODE_OFF, &editor_state)) return;
    if (editor_state != 2) return;

    /* Only transition between idle and selected. Other substates own gesture
 * or screen bookkeeping that a direct state write would bypass. */
    int cur = 0;
    if (!sh_read_i32(ed + ED_MODE_OBJ_OFF + MODE_SEL_STATE_OFF, &cur)) return;
    if (cur != MODE_STATE_IDLE && cur != MODE_STATE_SELECTED) return;
    if (cur == state) return;

    __try {
        *(int *)((uintptr_t)ed + ED_MODE_OBJ_OFF + MODE_SEL_STATE_OFF) = state;
        *(uint8_t *)((uintptr_t)ed + ED_MODE_OBJ_OFF + MODE_DIRTY_OFF) = 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

/* Clear selection and synchronize EntityMode to idle when its state permits. */
static void slot_clear_selection(sh_iface *self)
{
    (void)self;
    /* Selection must remain stable while a positional manipulation snapshot exists. */
    if (manipulation_in_progress()) return;
    void *sel = selection_object();
    if (!sel || !g_clear_sel) return;
    __try { g_clear_sel(sel); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    mode_set_selection_state(MODE_STATE_IDLE);
}

/* Add an ID and synchronize EntityMode so native deselect/Delete/Move see it. */
static void slot_add_to_selection(sh_iface *self, int id)
{
    (void)self;
    if (manipulation_in_progress()) return;
    void *sel = selection_object();
    if (!sel || !g_add_sel) return;
    __try { g_add_sel(sel, id); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    mode_set_selection_state(MODE_STATE_SELECTED);
}

/* Return hovered ID, or -1 when unavailable. */
static int slot_hovered_id(sh_iface *self)
{
    (void)self;
    void *sel = selection_object();
    if (!sel) return -1;
    int hovered = -1;
    if (!sh_read_i32((const uint8_t *)sel + SEL_HOVERED_OFF, &hovered)) return -1;
    return hovered;
}

/* A valid entity has a nonnull decl pointer at +8. */
static int slot_is_valid_id(sh_iface *self, int id)
{
    (void)self;
    void *array = NULL; uint32_t count = 0;
    if (!entity_array(&array, &count)) return 0;
    void *ent = entity_ptr(array, count, id);
    if (!ent) return 0;
    void *vflag = NULL;
    if (!sh_read_ptr((const uint8_t *)ent + ENT_VALID_OFF, &vflag)) return 0;
    return vflag != NULL;
}


static int slot_entity_count(sh_iface *self)
{
    (void)self;
    void *array = NULL; uint32_t count = 0;
    if (!entity_array(&array, &count)) return 0;
    return (int)count;
}

/* Read authoritative instance membership. Index == module count is global;
 * return -1 for that sentinel or an unavailable/out-of-range index. */
static int id_module_index(const uint8_t *lm, uint32_t id)
{
    void *idxArr = NULL; int instIdx = 0, modCnt = 0;
    if (!sh_read_ptr(lm + LM_ENTINST_ARR_OFF, &idxArr) || idxArr == NULL)  return -1;
    if (!sh_read_i32((const uint8_t *)idxArr + (size_t)id * 4, &instIdx))  return -1;
    if (!sh_read_i32(lm + LM_INSTANCES_CNT_OFF, &modCnt) || modCnt <= 0)   return -1;
    return (instIdx >= 0 && instIdx < modCnt) ? instIdx : -1;   /* instIdx == modCnt => global/no-module */
}

/* A guarded copy of an engine C string, owned (process heap); NULL when it is
 * absent or unreadable. */
static char *ie_owned_cstr(const char *p)
{
    size_t n = 0;
    char *out;
    if (!p) return NULL;
    __try { n = strlen(p); } __except (EXCEPTION_EXECUTE_HANDLER) { return NULL; }
    out = (char *)HeapAlloc(GetProcessHeap(), 0, n + 1);
    if (!out) return NULL;
    __try { memcpy(out, p, n); out[n] = '\0'; }
    __except (EXCEPTION_EXECUTE_HANDLER) { HeapFree(GetProcessHeap(), 0, out); return NULL; }
    return out;
}

/* A guarded copy of n engine bytes as owned text; NULL when unreadable. */
static char *ie_owned_bytes(const void *p, size_t n)
{
    char *out;
    if (!p) return NULL;
    out = (char *)HeapAlloc(GetProcessHeap(), 0, n + 1);
    if (!out) return NULL;
    __try { memcpy(out, p, n); out[n] = '\0'; }
    __except (EXCEPTION_EXECUTE_HANDLER) { HeapFree(GetProcessHeap(), 0, out); return NULL; }
    return out;
}

/* The module name of the module holding `id`, owned, with its index; NULL outside every module. */
static char *ie_module_of(int id, int *index)
{
    const uint8_t *ed = editor_session();
    void *lm = NULL, *modTable = NULL;
    int modIdx;
    /* Module table stride 0x98 and name +0x48 (build 13954591). */
    if (!ed || !sh_read_ptr(ed + ED_MAP_OBJ_OFF, &lm) || !lm) return NULL;
    __try { modIdx = id_module_index((const uint8_t *)lm, (uint32_t)id); }
    __except (EXCEPTION_EXECUTE_HANDLER) { modIdx = -1; }
    if (modIdx < 0) return NULL;
    if (!sh_read_ptr((const uint8_t *)lm + LM_MODTABLE_OFF, &modTable) || !modTable) return NULL;
    *index = modIdx;
    return ie_owned_cstr(sh_editor_module_name((const uint8_t *)modTable, modIdx));
}

/* Format module_index_module_name/inherit_id. The table entry contains a
 * module-object pointer whose +0x48 is the name pointer. Without a module,
 * show inherit/class and ID with an explicit no-module marker. Owned text. */
static char *slot_id_to_string(sh_iface *self, int id)
{
    char *cls = NULL, *inh = NULL, *mod = NULL, *out;
    void *array = NULL, *ent = NULL, *defsub = NULL, *p = NULL;
    uint32_t count = 0;
    int modIdx = -1;
    (void)self;
    if (entity_array(&array, &count)) ent = entity_ptr(array, count, id);
    if (ent && sh_read_ptr((const uint8_t *)ent + ENT_DEFSUB_OFF, &defsub) && defsub) {
        if (sh_read_ptr((const uint8_t *)defsub + DEFSUB_CLASS_OFF, &p) && p) cls = ie_owned_cstr((const char *)p);
        if (sh_read_ptr((const uint8_t *)defsub + DEFSUB_INHERIT_OFF, &p) && p) inh = ie_owned_cstr((const char *)p);
    }
    mod = ie_module_of(id, &modIdx);
    if (mod && mod[0])
        out = sh_iface_textf("%d_%s/%s_%d", modIdx, mod, inh && inh[0] ? inh : "NULL", id);
    /* Global or unresolved membership is explicit and is not a usable target reference. */
    else if (inh && inh[0]) out = sh_iface_textf("%s_%d (no module)", inh, id);
    else if (cls && cls[0]) out = sh_iface_textf("%s_%d (no module)", cls, id);
    else                    out = sh_iface_textf("%d (no module)", id);
    sh_iface_text_free(cls);
    sh_iface_text_free(inh);
    sh_iface_text_free(mod);
    return out;
}

/* Target-reference wrapper; callers reject the no-module form. */
char *ie_resolve_id_string(int id)
{
    return slot_id_to_string(NULL, id);
}

static void *defsub_for_id(int id)
{
    void *array = NULL; uint32_t count = 0;
    if (!entity_array(&array, &count)) return NULL;
    void *ent = entity_ptr(array, count, id);
    if (!ent) return NULL;
    void *defsub = NULL;
    if (!sh_read_ptr((const uint8_t *)ent + ENT_DEFSUB_OFF, &defsub) || defsub == NULL) return NULL;
    return defsub;
}

/* Copy-on-write deshare entity `id`'s holder before mutating it or its defsub,
 * so undo snapshots that share the holder are not silently rewritten. */
static void *deshare_entity_for_id(int id)
{
    void *array = NULL; uint32_t count = 0;
    if (!entity_array(&array, &count)) return NULL;
    if (id < 0 || (uint32_t)id >= count) return NULL;
    if (!sh_apply_engine_deshare((void **)array + id)) return NULL;
    return entity_ptr(array, count, id);
}

static void *deshare_defsub_for_id(int id)
{
    void *ent = deshare_entity_for_id(id);
    if (!ent) return NULL;
    void *defsub = NULL;
    if (!sh_read_ptr((const uint8_t *)ent + ENT_DEFSUB_OFF, &defsub) || defsub == NULL) return NULL;
    return defsub;
}

/* Read the pooled classname directly so morphs appear before resolved
 * source blobs refresh. Owned; NULL for an invalid id. */
static char *slot_get_classname(sh_iface *self, int id)
{
    void *defsub = defsub_for_id(id), *p = NULL;
    (void)self;
    if (!defsub) return NULL;
    if (!sh_read_ptr((const uint8_t *)defsub + DEFSUB_CLASS_OFF, &p) || !p) return sh_iface_text("");
    return ie_owned_cstr((const char *)p);
}

/* Read the pooled inherit directly, as the classname is read, so an applied
 * class/inherit pair reads back at once (the source text refreshes later). */
static char *slot_get_inherit(sh_iface *self, int id)
{
    void *defsub = defsub_for_id(id), *p = NULL;
    (void)self;
    if (!defsub) return NULL;
    if (!sh_read_ptr((const uint8_t *)defsub + DEFSUB_INHERIT_OFF, &p) || !p) return sh_iface_text("");
    return ie_owned_cstr((const char *)p);
}

/* Construct title/text idStr objects, show the toast, then destroy both. */
static void slot_toast(sh_iface *self, const char *title, const char *text)
{
    sh_process_heap_scope scope;
    uint8_t tStr[IDSTR_SIZE], xStr[IDSTR_SIZE];
    int built_title = 0, built_text = 0;
    (void)self;
    /* Log before editor guards so unavailable/short-lived toasts remain observable. */
    {
        char *line = sh_textf("TOAST: \"%s\" / \"%s\"", title ? title : "", text ? text : "");
        backend_log(line ? line : "TOAST: (out of memory)");
        free(line);
    }
    if (!g_toast || !g_idstr_ctor || !g_idstr_dtor) return;
    const uint8_t *ed = editor_session();
    if (!ed) return;
    void *screen = NULL;
    if (!sh_read_ptr(ed + ED_SCREEN_OFF, &screen) || screen == NULL) return;
    if (!sh_process_heap_enter(&g_mods_heap, &scope)) {
        backend_log("TOAST: process heap scope unavailable; toast skipped");
        return;
    }

    memset(tStr, 0, sizeof tStr);
    memset(xStr, 0, sizeof xStr);
    __try {
        __try {
            g_idstr_ctor(tStr, title ? title : "");
            built_title = 1;
            g_idstr_ctor(xStr, text  ? text  : "");
            built_text = 1;
            g_toast(screen, tStr, xStr);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            backend_log("TOAST: native toast call faulted");
        }
        /* Destructors release heap storage and preserve inline buffers. */
        if (built_text) {
            __try { g_idstr_dtor(xStr); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
        if (built_title) {
            __try { g_idstr_dtor(tStr); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
    } __finally {
        if (!sh_process_heap_leave(&scope))
            backend_log("TOAST: process heap scope could not be restored");
    }
}


/* The display name, whole, from the idStr's own length and data. Owned; NULL
 * for an invalid id, "" for an entity without one. */
static char *slot_get_displayname(sh_iface *self, int id)
{
    (void)self;
    void *array = NULL; uint32_t count = 0;
    if (!entity_array(&array, &count)) return NULL;
    void *ent = entity_ptr(array, count, id);
    if (!ent) return NULL;
    uint32_t len = 0;
    void *data = NULL;
    if (!sh_read_u32((const uint8_t *)ent + ENT_DISPLAYNAME_LEN_OFF, &len) ||
        !sh_read_ptr((const uint8_t *)ent + ENT_DISPLAYNAME_PTR_OFF, &data) || data == NULL || len > INT_MAX)
        return sh_iface_text("");
    return ie_owned_bytes(data, len);
}

static void ie_read_defsub_inherit(const void *defsub, char *out, size_t cap)
{
    const char *p = NULL;
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!defsub) return;
    __try {
        p = *(const char * const *)((const uint8_t *)defsub + DEFSUB_INHERIT_OFF);
        if (p && p[0]) lstrcpynA(out, p, (int)cap);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = '\0';
    }
}

static void ie_strip_against_inherit_name(const char *inh_name, char *buf, size_t cap)
{
    size_t len;
    size_t plen = 0;
    char *parent, *own;
    if (!inh_name || !inh_name[0] || !buf || !buf[0]) return;
    len = strlen(buf);
    if (cap < len + 1u) cap = len + 1u;
    parent = sh_typeinfo_inherit_text(inh_name, &plen);
    own = (char *)malloc(cap);
    if (parent && own) {
        size_t olen = 0;
        if (plen > 0 &&
            sh_decl_text_own_state((const unsigned char *)buf, len,
                                   (const unsigned char *)parent, plen,
                                   own, cap, &olen))
            memcpy(buf, own, olen + 1u);
    }
    free(parent);
    free(own);
}

/* Reduce the prepared text in buf (which merges the inherit chain in) to the entity's own state by dropping
 * members equal to the inherit's prepared text, so Save to Decl does not freeze inherited values. Any failure keeps buf. */
void sh_iface_declsource_own_state(void *defsub, char *buf, int len)
{
    char inh[256];
    size_t cap;
    if (!defsub || !buf || len <= 0) return;
    ie_read_defsub_inherit(defsub, inh, sizeof inh);
    if (!inh[0]) return;
    cap = (size_t)len + 1u;
    ie_strip_against_inherit_name(inh, buf, cap);
}

/* The entity's full effective decl text (defsub + 0x140). Save paths strip unmodified
 * inherited leaves before writing back to defsub + 0x38. Owned; NULL for an invalid id,
 * "" for an entity without source text. */
static char *slot_get_declsource(sh_iface *self, int id)
{
    (void)self;
    void *defsub = defsub_for_id(id);
    if (!defsub) return NULL;
    int len = 0;
    void *data = NULL;
    if (!sh_read_i32((const uint8_t *)defsub + DEFSUB_SRC_LEN_OFF, &len) ||
        !sh_read_ptr((const uint8_t *)defsub + DEFSUB_SRC_PTR_OFF, &data) || len < 0) return NULL;
    if (!len) return sh_iface_text("");
    return ie_owned_bytes(data, (size_t)len);
}


/* 0 only when `cls` is known not to derive from the class `inh` gives its entities, which the engine's
 * entityDef parse throws on; that class is written to `base`. A pair whose types cannot be read passes. */
int sh_iface_pair_derives(const char *cls, const char *inh, char *base, size_t cap)
{
    const char *y;
    if (base && cap) base[0] = '\0';
    if (!cls || !cls[0] || !inh || !inh[0] || !base || !cap) return 1;
    y = sh_typeinfo_inherit_base(inh, base, cap);
    if (!y || !y[0]) { base[0] = '\0'; return 1; }
    if (y != base) strcpy_s(base, cap, y);
    return !strcmp(cls, base) || sh_typeinfo_class_derives(cls, base) != 0;
}

/* Reject known fatal class/inherit derivation mismatches before engine parsing and tell the player; null/empty
 * arguments keep the live values and a pair whose types cannot be read passes. Callable from any thread. */
int sh_iface_class_inherit_ok(int id, const char *newClass, const char *newInherit)
{
    void *defsub = defsub_for_id(id);
    if (!defsub) return 1;
    /* Read live pooled fields for whichever values the caller did not supply. */
    char clsbuf[256], inhbuf[256]; clsbuf[0] = '\0'; inhbuf[0] = '\0';
    const char *cls = (newClass   && newClass[0])   ? newClass   : NULL;
    const char *inh = (newInherit && newInherit[0]) ? newInherit : NULL;
    if (!cls || !inh) {
        __try {
            if (!cls) { const char *p = *(const char * const *)((const uint8_t *)defsub + DEFSUB_CLASS_OFF);
                        if (p) { lstrcpynA(clsbuf, p, (int)sizeof clsbuf); cls = clsbuf[0] ? clsbuf : NULL; } }
            if (!inh) { const char *p = *(const char * const *)((const uint8_t *)defsub + DEFSUB_INHERIT_OFF);
                        if (p) { lstrcpynA(inhbuf, p, (int)sizeof inhbuf); inh = inhbuf[0] ? inhbuf : NULL; } }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    if (!cls || !inh) return 1;                       /* can't determine the resulting pair -> fail-open */
    if (!sh_modserve_inherit_available(inh, 0)) {
        char msg[400];
        _snprintf_s(msg, sizeof msg, _TRUNCATE,
                    "The mod definition %s is unavailable. Refresh the mod or choose another Inherit.", inh);
        backend_log(msg);
        slot_toast(NULL, "Entity edit", msg);
        return 0;
    }
    char ybuf[256];
    const char *Y = ybuf;
    if (!sh_iface_pair_derives(cls, inh, ybuf, sizeof ybuf)) {     /* Known incompatible pair. */
        char msg[360];
        _snprintf_s(msg, sizeof msg, _TRUNCATE,
            "IFACE: class/inherit change REJECTED -- class '%s' does not derive from inherit '%s's base "
            "type '%s' (the engine's decl reparse would fault); nothing was changed.", cls, inh, Y);
        backend_log(msg);
        _snprintf_s(msg, sizeof msg, _TRUNCATE,
            "Class %s cannot be used with inherit %s (it does not derive from %s); nothing was changed.",
            cls, inh, Y);
        slot_toast(NULL, "Entity edit", msg);
        return 0;
    }
    return 1;
}

/* Assign the full display-name idStr through IdStrAssignCStr; empty names are allowed. */
static void slot_set_displayname(sh_iface *self, int id, const char *cstr)
{
    (void)self;
    if (!g_idstr_opassign) return;
    void *ent = deshare_entity_for_id(id);
    if (!ent) return;
    __try { g_idstr_opassign((uint8_t *)ent + ENT_DISPLAYNAME_FIELD, cstr ? cstr : ""); }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}

/* ---- One Entity State edit (entity_state.h): the engine's side of each step ---------------------------- */

static int es_read_pair(void *ctx, int id, char *cls, char *inh, size_t cap)
{
    void *defsub = defsub_for_id(id);
    int ok = 0;
    (void)ctx;
    cls[0] = inh[0] = '\0';
    if (!defsub) return 0;
    __try {
        const char *c = *(const char * const *)((const uint8_t *)defsub + DEFSUB_CLASS_OFF);
        const char *h = *(const char * const *)((const uint8_t *)defsub + DEFSUB_INHERIT_OFF);
        ok = (!c || strlen(c) < cap) && (!h || strlen(h) < cap);
        if (ok && c) strcpy_s(cls, cap, c);
        if (ok && h) strcpy_s(inh, cap, h);
    } __except (EXCEPTION_EXECUTE_HANDLER) { ok = 0; }
    if (!ok) cls[0] = inh[0] = '\0';
    return ok;
}

static int es_pair_ok(void *ctx, int id, const char *cls, const char *inh)
{
    (void)ctx;
    return sh_iface_class_inherit_ok(id, cls, inh);
}

static int es_write_pair(void *ctx, int id, const char *cls, const char *inh)
{
    void *defsub;
    int result;
    (void)ctx;
    if (!g_idstr_assign || !(defsub = deshare_defsub_for_id(id))) return SH_EDIT_PAIR_REFUSED;
    sh_apply_engine_note_edit();
    result = sh_edit_pair_apply((uint8_t *)defsub + DEFSUB_CLASS_OFF, (uint8_t *)defsub + DEFSUB_INHERIT_OFF,
                                cls, inh, g_idstr_assign);
    if (result == SH_EDIT_PAIR_PARTIAL) {
        backend_log("IFACE: class/inherit update faulted and rollback failed");
        slot_toast(NULL, "Entity edit",
                   "Changing the class and inherit failed partway and could not be undone; check the entity "
                   "before editing it again.");
    }
    return result;
}

/* A Campaign or Multiplayer definition the map names for the first time is registered here, before the
 * rebuild parses the body under it and before anything draws the entity. */
static int es_activate(void *ctx, int id, const char *cls, const char *inh)
{
    (void)ctx;
    (void)sh_modscope_refresh("entity edit");
    if (!inh || _strnicmp(inh, "mods/", 5)) return 1;
    if (!sh_modserve_inherit_available(inh, 1)) {
        char msg[400];
        _snprintf_s(msg, sizeof msg, _TRUNCATE,
                    "The map could not activate %s. Check its mod in the Mods tab.", inh);
        backend_log(msg);
        slot_toast(NULL, "Entity edit", msg);
        return 0;
    }
    return sh_iface_class_inherit_ok(id, cls, inh);
}

static const void *es_row_for(void *ctx, int id, const char *cls, const char *inh)
{
    (void)ctx; (void)id;
    if (!inh || !inh[0]) return NULL;
    sh_modserve_ensure_direct_actor(cls && cls[0] ? cls : NULL, inh);
    return sh_modserve_find_actor_sedef(inh);
}

static void es_no_row(void *ctx, int id, const char *inh)
{
    char msg[400];
    (void)ctx;
    _snprintf_s(msg, sizeof msg, _TRUNCATE,
                "IFACE: inherit change refused for id=%d: no editor row serves '%s' and none could be made.", id, inh);
    backend_log(msg);
    _snprintf_s(msg, sizeof msg, _TRUNCATE,
                "Inherit %s cannot be placed in a map because the editor could not make an entry for it.", inh);
    slot_toast(NULL, "Entity edit", msg);
}

static char *es_current_text(void *ctx, int id)
{
    (void)ctx;
    return slot_get_declsource(NULL, id);
}

/* The entity's own body under new_inh: what it keeps of `text` once the leaves it would inherit anyway are
 * dropped (sh_decl_text_rebase decides what a move away from old_inh keeps). NULL keeps `text` as given. */
static char *es_own_text(void *ctx, int id, const char *text, const char *old_inh, const char *new_inh)
{
    size_t len = strlen(text), cap = len * 2u + 64u, plen = 0, nlen = 0, olen = 0;
    char *prev = NULL, *next = NULL, *own = NULL;
    (void)ctx; (void)id;
    if (!len) return NULL;
    own = (char *)HeapAlloc(GetProcessHeap(), 0, cap);
    if (own) {
        next = sh_typeinfo_inherit_text(new_inh, &nlen);
        prev = sh_typeinfo_inherit_text(old_inh, &plen);
        if (!sh_decl_text_rebase((const unsigned char *)text, len, (const unsigned char *)prev, plen,
                                 (const unsigned char *)next, nlen, own, cap, &olen)) {
            HeapFree(GetProcessHeap(), 0, own);
            own = NULL;
        }
    }
    free(prev);
    free(next);
    return own;
}

static void es_release(void *ctx, char *text)
{
    (void)ctx;
    sh_iface_text_free(text);
}

static int es_rebuild(void *ctx, int id, const char *own)
{
    sh_process_heap_scope scope;
    void *defsub;
    int result = SH_EDIT_PAIR_PARTIAL;
    (void)ctx;
    if (!g_decl_rebuild || !(defsub = deshare_defsub_for_id(id))) return SH_EDIT_PAIR_REFUSED;
    if (!sh_process_heap_enter(&g_mods_heap, &scope)) {
        backend_log("IFACE: could not enter the process heap; entity definition rebuild refused");
        return SH_EDIT_PAIR_REFUSED;
    }
    sh_apply_engine_note_edit();
    __try {
        __try {
            g_decl_rebuild(defsub, own, 1);
            result = SH_EDIT_PAIR_APPLIED;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            backend_log("IFACE: the engine faulted while rebuilding the entity definition");
        }
    } __finally {
        if (!sh_process_heap_leave(&scope)) {
            backend_log("IFACE: process heap scope could not be restored");
            result = SH_EDIT_PAIR_PARTIAL;
        }
    }
    return result;
}

static void es_bind_row(void *ctx, int id, const void *row)
{
    void *ent = deshare_entity_for_id(id);
    (void)ctx;
    if (!ent) return;
    __try { *(const void **)((uint8_t *)ent + ENT_DECL_OFF) = row; }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}

static void es_set_displayname(void *ctx, int id, const char *name)
{
    (void)ctx;
    slot_set_displayname(NULL, id, name);
}

static void es_commit(void *ctx, int id)
{
    (void)ctx;
    (void)sh_editor_commit_entity_edit("Entity edit");
    (void)sh_modscope_refresh("entity edit");
    sh_apply_engine_nav_decl_rewritten(id);
}

static void es_refresh(void *ctx, int id)
{
    (void)ctx;
    sh_apply_engine_refresh_entity(id);
}

static const sh_entity_state_ops g_entity_state_ops = {
    es_read_pair, es_pair_ok, es_write_pair, es_activate, es_row_for, es_no_row, es_current_text,
    es_own_text, es_release, es_rebuild, es_bind_row, es_set_displayname, es_commit, es_refresh
};

int sh_iface_entity_pair_begin(int id, const char *cls, const char *inh, sh_entity_state_tx *tx)
{
    return sh_entity_state_begin(&g_entity_state_ops, NULL, id, cls, inh, tx);
}

int sh_iface_entity_pair_settle(int id, const sh_entity_state_tx *tx)
{
    return sh_entity_state_settle(&g_entity_state_ops, NULL, id, tx);
}

void sh_iface_entity_pair_abort(int id, const sh_entity_state_tx *tx)
{
    sh_entity_state_abort(&g_entity_state_ops, NULL, id, tx);
}

static int slot_apply_entity_state(sh_iface *self, int id, const sh_entity_state_edit *edit)
{
    (void)self;
    if (!edit || !defsub_for_id(id)) return SH_EDIT_PAIR_REFUSED;
    return sh_entity_state_apply(&g_entity_state_ops, NULL, id, edit->classname, edit->inherit,
                                 edit->declsource, edit->displayname);
}

static void slot_set_classname(sh_iface *self, int id, const char *cstr)
{
    sh_entity_state_edit edit = { cstr, NULL, NULL, NULL };
    if (cstr && cstr[0]) (void)slot_apply_entity_state(self, id, &edit);
}

static void slot_set_inherit(sh_iface *self, int id, const char *cstr)
{
    sh_entity_state_edit edit = { NULL, cstr, NULL, NULL };
    if (cstr && cstr[0]) (void)slot_apply_entity_state(self, id, &edit);
}

static void slot_rebuild_declsource(sh_iface *self, int id, const char *cstr)
{
    sh_entity_state_edit edit = { NULL, NULL, cstr, NULL };
    if (cstr) (void)slot_apply_entity_state(self, id, &edit);
}

/* Batch Delete through DOOM's Delete Selection. Main thread only. */
/* The Create grab-frame guard's verdict on the last serialize_selection. */
static int slot_prefab_grab_status(sh_iface *self, sh_prefab_grab_info *out)
{
    sh_prefab_grab_result r;
    int status;
    (void)self;
    status = sh_apply_engine_prefab_grab_status(&r);
    if (out) {
        out->status = status;
        out->native_distance = r.native_distance;
        out->distance = r.distance;
        out->outside = r.outside;
    }
    return status;
}

/* +0x380 ext 35: the Prefabs tab's watch. An object paste and a module
 * placement cannot both be held: the first needs Object mode, the second
 * Blueprint. */
static int slot_prefab_watch(sh_iface *self, sh_prefab_watch *out)
{
    const char *reason = "";
    int held;
    (void)self;
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    held = sh_apply_engine_place_watch(&out->place_seq, &out->place_result, &reason);
    if (reason && reason[0]) out->place_reason = sh_iface_text(reason);
    if (held == 2)
        out->held = SH_PREFAB_HELD_PENDING;
    else if (held)
        out->held = SH_PREFAB_HELD_OBJECTS;
    else if (sh_module_prefab_held())
        out->held = SH_PREFAB_HELD_MODULES;
    out->modules_selected = sh_module_prefab_selected_count();
    return editor_session() != NULL;
}

static int slot_delete_entities(sh_iface *self, const int *ids, int count, sh_delete_result *out)
{
    (void)self;
    return sh_editor_delete_batch(ids, count, (sh_editor_delete_result *)out);
}
SH_STATIC_ASSERT(sizeof(sh_delete_result) == sizeof(sh_editor_delete_result));
SH_STATIC_ASSERT(offsetof(sh_delete_result, rolled_back) == offsetof(sh_editor_delete_result, rolled_back));
SH_STATIC_ASSERT(SH_DELETE_DISPATCHED == SH_EDITOR_DELETE_DISPATCHED &&
                 SH_DELETE_UNAVAILABLE == SH_EDITOR_DELETE_UNAVAILABLE &&
                 SH_DELETE_NOT_MAIN == SH_EDITOR_DELETE_NOT_MAIN &&
                 SH_DELETE_NOT_READY == SH_EDITOR_DELETE_NOT_READY &&
                 SH_DELETE_NOT_ENTITY == SH_EDITOR_DELETE_NOT_ENTITY &&
                 SH_DELETE_BUSY == SH_EDITOR_DELETE_BUSY &&
                 SH_DELETE_INVALID == SH_EDITOR_DELETE_INVALID &&
                 SH_DELETE_RESTRICTED == SH_EDITOR_DELETE_RESTRICTED &&
                 SH_DELETE_PORTAL == SH_EDITOR_DELETE_PORTAL &&
                 SH_DELETE_PROTECTED == SH_EDITOR_DELETE_PROTECTED &&
                 SH_DELETE_REFERENCED == SH_EDITOR_DELETE_REFERENCED &&
                 SH_DELETE_FAULT == SH_EDITOR_DELETE_FAULT &&
                 SH_DELETE_INCOMPLETE == SH_EDITOR_DELETE_INCOMPLETE);
SH_STATIC_ASSERT(SH_DELETE_BUSY_SUBSTATE == SH_EDITOR_DELETE_BUSY_SUBSTATE &&
                 SH_DELETE_BUSY_TRANSITION == SH_EDITOR_DELETE_BUSY_TRANSITION &&
                 SH_DELETE_BUSY_PHASE == SH_EDITOR_DELETE_BUSY_PHASE &&
                 SH_DELETE_BUSY_QUEUED == SH_EDITOR_DELETE_BUSY_QUEUED &&
                 SH_DELETE_BUSY_MANIPULATION == SH_EDITOR_DELETE_BUSY_MANIPULATION);

/* Pack decl names for a short decl type: each name and its NUL, then an empty name. */
static int slot_enum_decls_of_resclass(sh_iface *self, const char *res_class, char **out, int *out_count)
{
    (void)self;
    /* Use the non-logging decl-manager enumerator. GetDeclsOfType belongs to
 * the asset registry and logs errors for these decl-type names. */
    return sh_typeinfo_enum_decls_of_type(res_class, out, out_count);
}

/* Append a name and its NUL to a packed list; 0 when memory runs out. */
static int vcm_pack(sh_ti_pack *p, const char *s)
{
    return sh_ti_pack_put(p, s);
}

/* Sort collected type records and walk superclass names locally. This avoids
 * reflect-based engine calls from the dropdown's UI thread. */
static int ec_rec_cmp(const void *a, const void *b)
{
    return strcmp(((const sh_ti_record *)a)->name, ((const sh_ti_record *)b)->name);
}
static const char *ec_super_of(const sh_ti_record *sorted, int n, const char *name)
{
    sh_ti_record key; key.name = name; key.super = NULL;
    const sh_ti_record *r = (const sh_ti_record *)bsearch(&key, sorted, (size_t)n, sizeof(sh_ti_record), ec_rec_cmp);
    return r ? r->super : NULL;
}
/* Follow at most 128 superclass links, including equality. */
static int ec_derives(const sh_ti_record *sorted, int n, const char *C, const char *Y)
{
    const char *cur = C;
    for (int g = 0; cur && cur[0] && g < 128; g++) {
        if (strcmp(cur, Y) == 0) return 1;
        cur = ec_super_of(sorted, n, cur);
    }
    return 0;
}
/* Static corpus fallback when the live registry cannot be collected. */
static int ec_fallback_valid_classes(const char *inherit, sh_ti_pack *p, int *names)
{
    const char *ey = NULL;
    for (int i = 0; i < SH_VCM_INHERIT_Y_N; i++)
        if (strcmp(SH_VCM_INHERIT_Y[i].inherit, inherit) == 0) { ey = SH_VCM_INHERIT_Y[i].y; break; }
    if (!ey) return 0;
    for (int i = 0; i < SH_VCM_Y_CLASSES_N; i++)
        if (strcmp(SH_VCM_Y_CLASSES[i].y, ey) == 0) {
            const vcm_yc *e = &SH_VCM_Y_CLASSES[i];
            for (int j = 0; j < e->n; j++) { if (!vcm_pack(p, e->classes[j])) break; (*names)++; }
            return 1;
        }
    return 0;
}

/* Enumerate classes derived from the inherit's base using collected live
 * type records; use idEntity when inherit is empty/unresolved. Fall back to
 * the static corpus if collection fails. */
static int slot_enum_valid_classes(sh_iface *self, const char *inherit, char **out, int *out_count)
{
    sh_ti_pack pack = { NULL, 0, 0, 0 };
    (void)self;
    if (out_count) *out_count = 0;
    if (out) *out = NULL;
    if (!out) return 0;

    char ybuf[256];
    const char *Y = NULL;
    if (inherit && inherit[0]) Y = sh_typeinfo_inherit_base(inherit, ybuf, sizeof ybuf);
    if (!Y || !Y[0]) Y = "idEntity";

    sh_ti_record *recs = NULL;
    int k = sh_typeinfo_collect_records(&recs);
    int names = 0;
    if (k > 0) {
        qsort(recs, (size_t)k, sizeof(sh_ti_record), ec_rec_cmp);
        for (int i = 0; i < k; i++) {
            const char *C = recs[i].name;
            if (C && C[0] && ec_derives(recs, k, C, Y)) {
                if (!vcm_pack(&pack, C)) break;
                names++;
            }
        }
    } else if (inherit && inherit[0]) {
        ec_fallback_valid_classes(inherit, &pack, &names);
    }
    free(recs);
    return sh_ti_pack_finish(&pack, names, out, out_count);
}

/* Combine the game's names with the private entityDefs available in the current serving index. */
static int ec_cstr_ptr_cmp(const void *a, const void *b)
{
    const char *sa = *(const char * const *)a, *sb = *(const char * const *)b;
    int ci = _stricmp(sa, sb);
    return ci != 0 ? ci : strcmp(sa, sb);
}
static int slot_enum_inherits(sh_iface *self, char **out, int *out_count)
{
    sh_ti_pack pack = { NULL, 0, 0, 0 };
    const char **all;
    char *catalogs[3];
    size_t total = 0, cap = 0;
    int cnt = 0;
    (void)self;
    if (out_count) *out_count = 0;
    if (out) *out = NULL;
    if (!out) return 0;

    catalogs[0] = sh_typeinfo_loaded_inherits();
    catalogs[1] = sh_imgpreview_list(SH_ASSET_ENTITYDEF);
    catalogs[2] = sh_modserve_mod_inherits();
    for (int j = 0; j < 3; ++j) {
        if (catalogs[j]) ++cap;
        for (char *p = catalogs[j]; p && *p; ++p) if (*p == '\n') ++cap;
    }
    all = cap ? (const char **)malloc(cap * sizeof *all) : NULL;
    for (int j = 0; all && j < 3; ++j) {
        for (char *p = catalogs[j]; p && *p;) {
            char *nl = strchr(p, '\n');
            if (nl) *nl = '\0';
            if (nl && nl > p && nl[-1] == '\r') nl[-1] = '\0';
            if (*p && (j == 2 || _strnicmp(p, "mods/", 5))) all[total++] = p;
            if (!nl) break;
            p = nl + 1;
        }
    }
    if (total > 1) qsort((void *)all, total, sizeof(const char *), ec_cstr_ptr_cmp);
    for (size_t i = 0; i < total; i++) {
        if (i > 0 && _stricmp(all[i], all[i - 1]) == 0) continue;
        if (!vcm_pack(&pack, all[i])) break;
        cnt++;
    }
    free((void *)all);
    free(catalogs[0]);
    sh_iface_text_free(catalogs[1]);
    free(catalogs[2]);
    return sh_ti_pack_finish(&pack, cnt, out, out_count);
}

/* Join the local app-data root, snapmap-plus, prefix, and name, as UTF-8 (the
 * caller opens it with the wide file calls). The caller supplies separators and
 * any .json suffix. This is path formatting only. */
static char *slot_resolve_prefab_path(sh_iface *self, const char *prefix, const char *name)
{
    PWSTR wide = NULL;
    char *base = NULL, *path;
    (void)self;
    wide = sh_profile_dir();
    if (wide)
        base = sh_rawmap_path_utf8(wide);
    if (wide) CoTaskMemFree(wide);
    path = base ? sh_iface_textf("%s/%s%s", base, prefix ? prefix : "", name ? name : "") : NULL;
    free(base);
    return path;
}

/* Cache registry objects, whose lifetimes match the engine process. */
static void *resolve_devlayer_cvar(void)
{
    if (!g_devlayer_cvar) g_devlayer_cvar = sh_engine_cvar_find(g_cvarsys_slot, SH_IDCVAR_NAME_FOR_LOOKUP, DEVL_CVAR_NAME);
    return g_devlayer_cvar;
}

int sh_iface_engine_copy_paste_enabled(void)
{
    static void *copy_paste;
    int enabled = 0;
    if (!copy_paste) copy_paste = sh_engine_cvar_find(g_cvarsys_slot, SH_IDCVAR_NAME_FOR_LOOKUP, "snapEdit_enableCopyPaste");
    return sh_engine_cvar_read_int(copy_paste, &enabled) && enabled != 0;
}

/* Hide a non-base-layer entity only when the cvar is confirmed disabled. */
static int slot_id_dev_layer_hidden(sh_iface *self, int id)
{
    (void)self;
    if (id < 0) return 0;
    void *cv = resolve_devlayer_cvar();
    int enabled = 0;
    if (!cv || !sh_read_i32((const uint8_t *)cv + DEVL_CVAR_VALUE_OFF, &enabled) || enabled != 0) return 0;
    void    *array = NULL;
    uint32_t count = 0;
    if (!entity_array(&array, &count)) return 0;
    void *ent = entity_ptr(array, count, id);
    if (ent == NULL) return 0;
    uint32_t bits = 0;
    if (!sh_read_u32((const uint8_t *)ent + ENT_LAYER_BITS_OFF, &bits)) return 0;
    return (bits & 1u) == 0 ? 1 : 0;   /* No base-layer bit. */
}

/* A wire edit can change labels without changing entity count. The UI uses
 * this generation counter to trigger another entity-list read. */

/* Push to the backend-owned stack shared with console commands. */
static void slot_push_to_stack(sh_iface *self, int index, const int *ids, int count)
{
    (void)self;
    sh_snapstack_push_ids_backend(index, ids, count);
}

/* Clear the backend-owned stack and return its previous size. */
static int slot_clear_stack(sh_iface *self, int index)
{
    (void)self;
    return sh_snapstack_clear_stack_backend(index);
}

/* Installation. */

/* The Mods tab's placed names (modui.c): every valid entity's inherit and the
 * other quoted string values of its decl text, the names the save-time
 * closure reads from the serialized map. Main thread only (inside run_on_main). */
static const uint8_t *g_mods_main_thread_at;

static int ie_mods_on_main(void)
{
    int id = 0;
    if (!g_mods_main_thread_at || !sh_read_i32(g_mods_main_thread_at, &id) || id == 0) return -1;
    return (DWORD)id == GetCurrentThreadId() ? 1 : 0;
}

static const void *ie_mods_placement_revision(unsigned long *revision)
{
    return sh_apply_engine_edit_revision(revision) ? sh_editor_committed_map(editor_session()) : NULL;
}

static void ie_mods_preview(void)
{
    char root[512];
    static char previous[512];
    if (!sh_editor_preview_root(editor_session(), root, sizeof root)) root[0] = 0;
    sh_modscope_vt_preview(root[0] ? root : NULL);
    if (strcmp(previous, root)) {
        strcpy_s(previous, sizeof previous, root);
        const char *name = root;
        if (root[0]) sh_modserve_prepare_mesh(&name, 1);
        else sh_modserve_cancel_mesh();
    }
}

static int ie_mods_placed_names(sh_modscope_name_fn emit, void *context)
{
    return sh_editor_placed_names(editor_session(), emit, context);
}

static int ie_mods_history_names(sh_modscope_name_fn emit, void *context)
{
    return sh_editor_history_names(editor_session(), emit, context);
}

/* The Mods tab's map operations (modui.h). The open edit is editor+0x204c8 (idSnapMapEdit); its saved-map
 * model at +0x7F8 starts with the local id idStr, with the cloud item id at +0x9B0 and tags list at +0x998. */
#define IE_EDIT_LOCAL_ID 0x7F8
#define IE_EDIT_CLOUD_ID 0x9B0
#define ED_ACTIVE_BYTE_OFF   0x09       /* editor_set_active's byte: clear during SnapMap Play */
#define ED_DEACT_REASON_OFF  0x2366c    /* int: why the editor deactivated; 1 shutdown, 3 Play, 4 Settings */
#define IE_LOAD_STATE_RUNNING 3
static const uint8_t *g_mods_load_state_at;
/* idLoadScreen (glb "load_screen"): its thread's running byte at +0x4b2 is set
 * while a map (the hub's shell map included) loads; load_state reads 3 then,
 * as with any map loaded, so it cannot tell a load in progress. */
#define IE_LOAD_SCREEN_RUNNING_OFF 0x4b2
static const uint8_t *g_mods_load_screen_at;

static void *ie_mods_edit(void)
{
    const uint8_t *ed = editor_session();
    void *edit = NULL;
    if (!ed || !sh_read_ptr(ed + ED_MAP_OBJ_OFF, &edit)) return NULL;
    return edit;
}

static int ie_mods_map_json(char **out, size_t *len)
{
    void *edit = ie_mods_edit(), *screen = NULL;
    if (out) *out = NULL;
    if (len) *len = 0;
    /* The map is the editor's while its screen is up; in the hub the pointer can persist. */
    if (!edit || !g_editor || !sh_read_ptr(g_editor + ED_SCREEN_OFF, &screen) || !screen) return 0;
    edit = sh_editor_committed_map(g_editor);
    if (!edit || !sh_rawmap_live_serialize_ready()) return -1;
    return sh_rawmap_serialize_live_copy(edit, out, len) ? 1 : -1;
}

static void ie_mods_idstr(const uint8_t *s, char *out, size_t cap)
{
    int length = 0;
    void *data = NULL;
    out[0] = 0;
    if (!sh_read_i32(s + 8, &length) || !sh_read_ptr(s + 0x10, &data)) return;
    if (length <= 0 || (size_t)length >= cap || !data) return;
    __try { memcpy(out, data, (size_t)length); out[length] = 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { out[0] = 0; }
}

/* The open edit's local saved-map id, for the rawmap branch answer. */
static int ie_mods_edit_id(char *out, size_t cap)
{
    uint8_t *edit = (uint8_t *)ie_mods_edit();
    if (!out || !cap) return 0;
    out[0] = 0;
    if (!edit) return 0;
    ie_mods_idstr(edit + IE_EDIT_LOCAL_ID, out, cap);
    return out[0] != 0;
}

static int ie_mods_map_info(sh_modscope_map_info *out)
{
    uint8_t *edit = (uint8_t *)ie_mods_edit();
    void *screen = NULL;
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    out->tagged = -1;
    if (!edit || !sh_read_ptr(g_editor + ED_SCREEN_OFF, &screen) || !screen) return 0;
    ie_mods_idstr(edit + IE_EDIT_LOCAL_ID, out->local_id, sizeof out->local_id);
    ie_mods_idstr(edit + IE_EDIT_CLOUD_ID, out->cloud_id, sizeof out->cloud_id);
    out->tagged = sh_modpublish_edit_tag(edit, "mods", 0);
    {
        /* modui.h keeps the name in a fixed field; it reads it as "opened from a rawmap" and logs it. */
        char *name = NULL;
        if (sh_rawmap_open_unsaved(&name) && name)
            strncpy_s(out->opened_from, sizeof out->opened_from, name, _TRUNCATE);
        free(name);
    }
    return 1;
}

static int ie_mods_delete(const int *ids, int count)
{
    return sh_editor_delete_batch(ids, count, NULL);
}

/* The idStr assignments that shift the tag list can reallocate an entry. The
 * list lives in the edit, which outlives Play, so they run on the process heap:
 * a console command's current heap is the map heap, which Play releases. */

static int ie_mods_remove_tag(const char *tag)
{
    sh_process_heap_scope scope;
    void *edit = ie_mods_edit();
    int r;
    if (!edit) return -1;
    if (!sh_process_heap_enter(&g_mods_heap, &scope)) return -1;
    r = sh_modpublish_edit_tag(edit, tag, 1);
    if (!sh_process_heap_leave(&scope)) {
        backend_log("MODS: the process-heap scope could not be restored after the tag edit");
        return -1;
    }
    return r;
}

/* The Mods tab's toast and console line. */
static void ie_mods_toast(const char *title, const char *text) { slot_toast(NULL, title, text); }
static void ie_mods_print(const char *line) { if (line) sh_printf("%s\n", line); }

/* Play, or a map between load states: the tab's changes wait. */
/* EditorSaveAndPlay sets the Play reason and copies the map at once; the session clears the active byte some frames
 * later, and the reason is cleared only when the editor activates again. An edit in those frames is not in the map
 * being played, so the request already counts as a Play. A request the session never acts on would leave the reason
 * set with the editor active: it counts for IE_PLAY_ASKED_MS from when it is first seen, no longer. */
#define IE_PLAY_ASKED_MS 5000
static ULONGLONG g_play_asked_at;
static int ie_mods_busy(char *cause, size_t cap)
{
    uint8_t active = 1;
    int reason = 0, state = IE_LOAD_STATE_RUNNING;
    if (g_editor) {
        __try {
            active = g_editor[ED_ACTIVE_BYTE_OFF];
            reason = *(const int *)(g_editor + ED_DEACT_REASON_OFF);
        } __except (EXCEPTION_EXECUTE_HANDLER) { active = 1; reason = 0; }
        if (!active && reason == 3) { strncpy_s(cause, cap, "Play is running; return to the editor first", _TRUNCATE); return 1; }
        if (reason == 3) {
            ULONGLONG now = GetTickCount64();
            if (!g_play_asked_at) g_play_asked_at = now ? now : 1;
            if (now - g_play_asked_at < IE_PLAY_ASKED_MS) {
                strncpy_s(cause, cap, "Play is starting; return to the editor first", _TRUNCATE);
                return 1;
            }
        } else g_play_asked_at = 0;
    }
    if (g_mods_load_state_at && sh_read_i32(g_mods_load_state_at, &state) && state != 0 && state != IE_LOAD_STATE_RUNNING) {
        strncpy_s(cause, cap, "a map is loading; try again when it has loaded", _TRUNCATE);
        return 1;
    }
    if (g_mods_load_screen_at) {
        const uint8_t *thread = NULL;
        uint8_t running = 0;
        __try {
            thread = *(const uint8_t *const *)g_mods_load_screen_at;
            running = thread ? thread[IE_LOAD_SCREEN_RUNNING_OFF] : 0;
        } __except (EXCEPTION_EXECUTE_HANDLER) { running = 0; }
        if (running) {
            strncpy_s(cause, cap, "a map is loading; try again when it has loaded", _TRUNCATE);
            return 1;
        }
    }
    return 0;
}

/* The map scope's exit test (modui.h map_left), asked while the editor screen is down. An exit and the Start
 * menu's Settings screen both read state 8; only the deactivate reason at +0x2366C separates them (4 Settings,
 * 1 shutdown). The loaded-map pointer persists in the hub, so it decides nothing alone. */
#define IE_EDITOR_STATE_EXITING 8
#define IE_DEACT_REASON_SETTINGS 4
static int ie_mods_map_left(void)
{
    void *map = NULL;
    int state = 0;
    if (!g_editor) return -1;
    if (!sh_read_ptr(g_editor + ED_MAP_OBJ_OFF, &map)) return -1;
    if (!map) return 1;
    if (!sh_read_i32(g_editor + ED_ENTITY_MODE_OFF, &state)) return -1;
    if (state == IE_EDITOR_STATE_EXITING) {
        int reason = 0;
        if (!sh_read_i32(g_editor + ED_DEACT_REASON_OFF, &reason)) return -1;
        return reason == IE_DEACT_REASON_SETTINGS ? 0 : 1;
    }
    return state == 0 ? 1 : 0;
}

int sh_iface_engine_install(const sig_result *results, size_t n, const uint8_t *module_base)
{
#ifdef SH_DIAG
    if(sh_module_observe_install(results,n))sh_diag_bind_modules(sh_module_observe_snapshot);
#endif
    if (InterlockedCompareExchange(&g_installed, 1, 0) != 0) return 0;

    if (module_base) {
        glb_status est = GLB_OK;
        /* Decode both globals from code references; misses remain null. */
        g_editor        = (const uint8_t *)glb_resolve(module_base, "editor_singleton", &est);
        g_cvarsys_slot  = (const uint8_t *)glb_resolve(module_base, "cvar_system_slot", NULL);
        if (!g_editor) {
            char el[192];
            _snprintf_s(el, sizeof el, _TRUNCATE,
                "IFACE: the editor singleton did not resolve (status=%d, pinned 0x%x) -- every editor slot "
                "will return its empty answer rather than read a pinned address",
                (int)est, (unsigned)EDITOR_SINGLETON_PINNED_RVA);
            backend_log(el);
        }
    }

    g_add_sel    = (add_to_sel_fn)sig_addr_by_name(results, n, "AddToSelection");
    g_clear_sel  = (clear_sel_fn)sig_addr_by_name(results, n, "ClearSelection");
    g_toast      = (toast_fn)sig_addr_by_name(results, n, "Toast");
    g_idstr_ctor = (idstr_ctor_fn)sig_addr_by_name(results, n, "IdStrCtor");
    g_idstr_dtor = (idstr_dtor_fn)sig_addr_by_name(results, n, "IdStrDtor");
    /* Read shared signature results; callbacks check unresolved dependencies. */
    g_idstr_assign = (idstr_assign_fn)    sig_addr_by_name(results, n, "IdStrAssign");
    g_decl_rebuild = (decl_src_rebuild_fn)sig_addr_by_name(results, n, "DeclSourceRebuild");
    g_get_decls    = (get_decls_fn)       sig_addr_by_name(results, n, "GetDeclsOfType"); /* +0x110 */
    g_idstr_opassign = (idstr_opassign_fn) sig_addr_by_name(results, n, "IdStrAssignCStr");     /* +0x128 */

    /* Bind callbacks even when some engine dependencies are unavailable. */
    sh_iface_engine_slots slots;
    memset(&slots, 0, sizeof slots);
    slots.set_editor_vec3    = slot_set_editor_vec3;
    slots.get_editor_vec3    = slot_get_editor_vec3;
    slots.entity_count       = slot_entity_count;
    slots.id_to_string       = slot_id_to_string;
    slots.is_valid_id        = slot_is_valid_id;
    slots.editor_ready_poll  = slot_editor_ready;
    slots.get_classname_copy = slot_get_classname;
    slots.get_inherit_copy   = slot_get_inherit;
    slots.add_to_selection   = slot_add_to_selection;
    slots.clear_selection    = slot_clear_selection;
    slots.get_selection      = slot_get_selection;
    slots.hovered_id         = slot_hovered_id;
    slots.is_entity_mode     = slot_is_entity_mode;
    slots.toast              = slot_toast;

    slots.get_declsource_copy    = slot_get_declsource;
    slots.rebuild_set_declsource = slot_rebuild_declsource;
    slots.get_displayname        = slot_get_displayname;
    slots.set_classname          = slot_set_classname;
    slots.set_inherit            = slot_set_inherit;
    slots.set_displayname        = slot_set_displayname;
    slots.resolve_prefab_path    = slot_resolve_prefab_path;
    /* Deletion runs DOOM's Delete Selection; product selection writes wait
     * while its commit is pending. */
    sh_editor_delete_install(results, n, module_base, g_editor, manipulation_in_progress);
    slots.delete_entities        = slot_delete_entities;
    slots.prefab_grab_status     = slot_prefab_grab_status;
    slots.module_prefab          = sh_module_prefab_slot;
    slots.budget                 = sh_budget_table_slot;
    slots.prefab_watch           = slot_prefab_watch;
    {
        /* The Mods tab: the store, the serving index and the open map's names. */
        sh_modscope_engine mods;
        memset(&mods, 0, sizeof mods);
        if (module_base) g_mods_main_thread_at = (const uint8_t *)glb_resolve(module_base, "main_thread_id", NULL);
        mods.on_main_thread = g_mods_main_thread_at ? ie_mods_on_main : NULL;
        mods.placed_names   = ie_mods_placed_names;
        mods.preview_tick   = ie_mods_preview;
        mods.history_names  = ie_mods_history_names;
        mods.placement_revision = ie_mods_placement_revision;
        if (module_base) g_mods_load_state_at = (const uint8_t *)glb_resolve(module_base, "load_state", NULL);
        if (module_base) g_mods_load_screen_at = (const uint8_t *)glb_resolve(module_base, "load_screen", NULL);
        mods.map_json        = ie_mods_map_json;
        mods.map_info        = ie_mods_map_info;
        mods.delete_entities = ie_mods_delete;
        if (sh_process_heap_bind(&g_mods_heap, results, n, module_base))
            sh_recovery_set_process_heap(&g_mods_heap); /* unbound: tag edits and toasts refuse */
        mods.remove_tag      = ie_mods_remove_tag;
        mods.busy            = ie_mods_busy;
        mods.toast           = ie_mods_toast;
        mods.print           = ie_mods_print;
        mods.map_left        = ie_mods_map_left;
        sh_modscope_bind(&mods);
        sh_modui_attach();
        /* The rawmap save's "share the .zip" line and toast. */
        sh_rawmap_set_notify(ie_mods_toast, ie_mods_print);
        sh_rawmap_set_edit_id_reader(ie_mods_edit_id);
        /* A refused or limited Grid Room size edit. */
        sh_grid_native_set_toast(ie_mods_toast);
    }
    slots.mods                   = sh_modui_slot;

    slots.enum_decls_of_resclass = slot_enum_decls_of_resclass;
    slots.apply_entity_state     = slot_apply_entity_state;
    slots.enum_valid_classes     = slot_enum_valid_classes;
    slots.enum_inherits          = slot_enum_inherits;
    slots.id_dev_layer_hidden    = slot_id_dev_layer_hidden;

    /* Apply installation runs first; collect its checked callbacks into this binding. */
    sh_apply_engine_get_slots(&slots.serialize_entity, &slots.apply_edit, &slots.read_prefab,
                              &slots.apply_sync);

    sh_apply_engine_get_serialize_selection(&slots.serialize_selection);
    sh_apply_engine_get_run_on_main(&slots.run_on_main);

    slots.push_to_stack            = slot_push_to_stack;
    slots.clear_stack              = slot_clear_stack;
    slots.manipulation_in_progress = slot_manipulation_in_progress;

    slots.get_preview             = slot_get_preview;
    slots.preview_event           = slot_preview_event;
    slots.request_preview         = slot_request_preview;
    slots.list_assets             = slot_list_assets;
    slots.material_rect           = slot_material_rect;
    slots.sound_preview           = slot_sound_preview;
    slots.sound_session           = slot_sound_session;
    slots.features_off            = sh_feature_health_slot;
    slots.preview_failure         = slot_preview_failure;
    slots.sound_refusal           = slot_sound_refusal;
    slots.settings                = slot_settings;
    sh_asset_register_explorer(sh_explorer_scene, sh_explorer_output);
    slots.assets                  = sh_assets_slot;
    slots.sound_params            = slot_sound_params;
    slots.request_prefab_mesh     = slot_request_prefab_mesh;
    slots.get_prefab_mesh         = slot_get_prefab_mesh;
    slots.resolve_prefab_defaults = slot_resolve_prefab_defaults;
    /* the File menu's rawmap load/save file surface. These bodies live in rawmap.c beside the path
     * state they act on and touch no engine memory, so they bind unconditionally. */
    slots.navmesh_view            = slot_navmesh_view;
    sh_rawmap_get_slots(&slots.rawmap_status,
                        &slots.rawmap_configure,
                        &slots.rawmap_load_now);
    sh_iface_bind_engine_slots(&slots);

    char line[200];
    _snprintf_s(line, sizeof line, _TRUNCATE,
        "IFACE: engine slots bound (editor=%p add_sel=%p clear_sel=%p toast=%p idstr=%p/%p)",
        (void *)g_editor, (void *)g_add_sel, (void *)g_clear_sel, (void *)g_toast,
        (void *)g_idstr_ctor, (void *)g_idstr_dtor);
    backend_log(line);
    return 10;
}
