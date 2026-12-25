/* modserve_engine_test.c -- checks modserve_engine.c against a faked engine table (decl registry, DeclFind,
 * generic load, heap stack and resources are plain memory), so resource levels and the kept set need no game. */
#include "../src/backend/modserve.h"

static int fe_marks, fe_named_passes, fe_shared_passes, fe_attrib_passes;
static int fe_watermark_take(const void *head, sh_modserve_watermark *w)
{
    fe_marks++;
    return sh_modserve_watermark_take(head, w);
}
static int fe_holds_raise(const void *head, sh_modserve_holds *out)
{
    fe_named_passes++;
    return sh_modserve_holds_raise(head, out);
}
static int fe_attrib_close(const void *head, int forget, sh_modserve_attrib *out)
{
    fe_attrib_passes++;
    return sh_modserve_attrib_close(head, forget, out);
}
static int fe_maintain_models(const void *head, sh_modserve_held_model_fn fn, void *context,
                              sh_modserve_holds *out, int *named)
{
    int n = sh_modserve_maintain_models(head, fn, context, out, named);
    if (*named) ++fe_shared_passes;
    return n;
}
#define sh_modserve_watermark_take fe_watermark_take
#define sh_modserve_holds_raise fe_holds_raise
#define sh_modserve_maintain_models fe_maintain_models
#define sh_modserve_attrib_close fe_attrib_close
#include "../src/backend/modserve_engine.c"
#undef sh_modserve_watermark_take
#undef sh_modserve_holds_raise
#undef sh_modserve_maintain_models
#undef sh_modserve_attrib_close
#include "mod_test_util.h"

static int g_failed;
#define CHECK(expr) do {                                                        \
    if (!(expr)) {                                                              \
        fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
        g_failed++;                                                             \
    }                                                                           \
} while (0)

/* ------------------------------------------------------------------ log */

static char g_log[65536];
static size_t g_log_len;
void backend_log(const char *message)
{
    size_t n = message ? strlen(message) : 0;
    if (g_log_len + n + 2 < sizeof g_log) {
        memcpy(g_log + g_log_len, message, n);
        g_log_len += n;
        g_log[g_log_len++] = '\n';
        g_log[g_log_len] = 0;
    }
}
static void log_clear(void) { g_log_len = 0; g_log[0] = 0; }
static int log_has(const char *needle) { return strstr(g_log, needle) != NULL; }

/* ------------------------------------------------------------------ link stand-ins */

void sh_script_game_cvar_recover_poll(void) {}
int sh_script_dev_locked(void) { return 0; }
int sh_script_game_requirement_allowed(const char *name, const char *value)
{
    (void)name; (void)value;
    return !sh_script_dev_locked();
}
static int g_smodel_begins, g_smodel_reloads;
void sh_static_model_reload_begin(void) { g_smodel_begins++; }
int sh_static_model_reloaded(const void *backing) { (void)backing; g_smodel_reloads++; return 1; }
void sh_direct_iter_reset(void) {}
void sh_modhud_scene_play_begin(void) {}
void sh_imgpreview_prepare(void) {}
void sh_modscene_place_play_begin(void) {}
int sh_modstock_exists(const char *request) { (void)request; return 0; }
static const char *stock_weapon_text;
static const char stock_weapon_request[] = "generated/decls/weapon/fixture.decl";
static int fe_stock_inspectors_on;
static const char fe_stock_wpn_insp[] =
    "{\n\tedit = {\n"
    "\t\tdescriptionList = {\n\t\t\tnum = 1;\n\t\t\titem[0] = \"#str_pistol_desc\";\n\t\t}\n"
    "\t\tvalidInventoryItems = {\n\t\t\tnum = 1;\n\t\t\titem[0] = \"weapon/player/coop/loadout/pistol_mp_base\";\n\t\t}\n"
    "\t\tdisplayNames = {\n\t\t\tnum = 1;\n\t\t\titem[0] = \"#str_pistol\";\n\t\t}\n"
    "\t}\n}\n";
static const char fe_stock_wpn_spawn[] =
    "{\n\tedit = {\n"
    "\t\tvalidSpawnables = {\n\t\t\tnum = 1;\n"
    "\t\t\titem[0] = {\n\t\t\t\tdisplayName = \"#str_pistol\";\n"
    "\t\t\t\tentityStatic = \"coop/pickup/pistol_mp_base_one_use\";\n"
    "\t\t\t\tentityPinata = \"coop/pickup/pistol_mp_base_drop\";\n\t\t\t}\n"
    "\t\t}\n\t}\n}\n";
static const char fe_stock_univ_ammo[] =
    "{\n\tedit = {\n\t\tammoItems = {\n\t\t\tnum = 1;\n\t\t}\n\t}\n}\n";
static const char *fe_stock_text_for(const char *request)
{
    if (!request) return NULL;
    if (stock_weapon_text && !strcmp(request, stock_weapon_request)) return stock_weapon_text;
    if (fe_stock_inspectors_on && !_stricmp(request, SH_MR_WEAPON_INSPECTOR)) return fe_stock_wpn_insp;
    if (fe_stock_inspectors_on && !_stricmp(request, SH_MR_WEAPON_SPAWNER_INSPECTOR)) return fe_stock_wpn_spawn;
    if (fe_stock_inspectors_on && !_strnicmp(request, "generated/decls/propuniversalammo/", 34)) return fe_stock_univ_ammo;
    return NULL;
}
int sh_modstock_identify(const char *request, char sha[SH_MB_HASH_HEX + 1], unsigned long long *size)
{
    const char *txt = fe_stock_text_for(request);
    if (!txt) return SH_MB_STOCK_ABSENT;
    memset(sha, '1', SH_MB_HASH_HEX);
    sha[SH_MB_HASH_HEX] = 0;
    *size = strlen(txt);
    return SH_MB_STOCK_OK;
}
int sh_modstock_read(const char *request, const char *sha, unsigned char **bytes, size_t *len)
{
    const char *txt = fe_stock_text_for(request);
    if (!txt || !sha) return SH_MB_STOCK_ABSENT;
    *len = strlen(txt);
    *bytes = HeapAlloc(GetProcessHeap(), 0, *len + 1);
    if (!*bytes) return SH_MB_STOCK_UNAVAILABLE;
    memcpy(*bytes, txt, *len + 1);
    return SH_MB_STOCK_OK;
}

static void test_reloaded_weapon_family(void)
{
    uint32_t storage[SH_WF_DECL_FAMILY_OFF / sizeof(uint32_t) + 1] = {0};
    uint32_t *family = &storage[SH_WF_DECL_FAMILY_OFF / sizeof(uint32_t)];
    stock_weapon_text = "{ edit = { } }";
    *family = UINT16_MAX;
    me_weapon_family_after_reload((unsigned char *)storage, stock_weapon_request);
    CHECK(*family == UINT32_MAX);
    stock_weapon_text = "{ edit = { snapWeaponFamily = \"65535\"; } }";
    *family = UINT16_MAX;
    me_weapon_family_after_reload((unsigned char *)storage, stock_weapon_request);
    CHECK(*family == UINT16_MAX);
    stock_weapon_text = NULL;
}
unsigned char *sh_overrides_read_engine_resource(const char *name, size_t *out_len) { (void)name; if (out_len) *out_len = 0; return NULL; }
int sh_observer_prepare(const char *stem) { (void)stem; return 0; }
void sh_observer_finish(void) {}
static const char *fe_pending_default, *fe_pending_enemy_route;
static int fe_repair_pending(const char **request, int (*visit)(void *, const char *), void *context, int *reads)
{
    if (!*request) return 0;
    if (visit(context, *request)) {
        *request = NULL;
        (*reads)++;
    }
    return 1;
}
int sh_overrides_repair_defaults(int (*visit)(void *, const char *), void *context, int *reads)
{
    return fe_repair_pending(&fe_pending_default, visit, context, reads);
}
int sh_overrides_repair_enemy_route(int (*visit)(void *, const char *), void *context, int *reads)
{
    return fe_repair_pending(&fe_pending_enemy_route, visit, context, reads);
}
int sh_overrides_enemy_route_pending(const char *request)
{
    return request && fe_pending_enemy_route && !strcmp(request, fe_pending_enemy_route);
}
void *sh_prepare_detour_sig(const sig_result *sig, void *detour, size_t stolen) { (void)sig; (void)detour; (void)stolen; return NULL; }
void *hook_prepare_rip_cmp32(void *target, void *detour, size_t stolen, size_t offset)
{ (void)target; (void)detour; (void)stolen; (void)offset; return NULL; }
sh_patch_status sh_commit_detour(void *tramp) { (void)tramp; return (sh_patch_status)0; }
int sh_uninstall_detour(void *tramp) { (void)tramp; return 0; }
uintptr_t glb_resolve(const uint8_t *module_base, const char *name, glb_status *out_status)
{ (void)module_base; (void)name; (void)out_status; return 0; }
const char *cmd_argv(idCmdArgs *a, int n) { (void)a; (void)n; return ""; }
static char g_console[16384];
void sh_printf(const char *fmt, ...)
{
    size_t at = strlen(g_console);
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(g_console + at, sizeof g_console - at, _TRUNCATE, fmt, ap);
    va_end(ap);
}
void *sh_resolve_cmdsys(const sig_result *results, size_t n, const uint8_t *module_base)
{ (void)results; (void)n; (void)module_base; return NULL; }
static unsigned char fe_palette[32], fe_palette_rows[2 * PAL_STRIDE];
static unsigned char fe_new_sedef[SEDEF_ENTITYDEF_OFF + sizeof(void *)];
static unsigned char fe_record[0x58 + sizeof(void *)];
static int fe_has_palette, fe_rebuilds, fe_native_palette_callbacks, fe_holding, fe_actor_checks;

int sh_timeline_actor_filter_ready(void) { fe_actor_checks++; return fe_has_palette; }
int sh_timeline_tile_rebuild_busy(void) { return fe_holding; }
int sh_timeline_tile_rebuild_palette(int *before, int *after)
{
    if (!fe_has_palette) return 0;
    if (fe_native_palette_callbacks) sh_modserve_palette_before_build(NULL);
    *before = *(int *)(fe_palette + PAL_COUNT_OFF);
    *(void **)(fe_palette_rows + PAL_STRIDE) = fe_new_sedef;
    *(void **)(fe_palette_rows + PAL_STRIDE + 0x150) = fe_record;
    *after = *(int *)(fe_palette + PAL_COUNT_OFF) = 2;
    fe_rebuilds++;
    if (fe_native_palette_callbacks) sh_modserve_palette_after_build(fe_palette);
    return SH_TL_REBUILD_OK;
}
void *sh_timeline_tile_palette(void) { return fe_has_palette ? fe_palette : NULL; }
int sh_timeline_tile_sync_palette(int *before, int *after) { return sh_timeline_tile_rebuild_palette(before, after); }
int sh_timeline_tile_extend_rows(sh_tl_rows *rows, void *palette, void *const *decls, int count, sh_tl_admit_fn check)
{ (void)rows; (void)palette; (void)decls; (void)count; (void)check; return 0; }
/* The fake palette has no native constructor or owned slots. Exercise
 * the rebuild fallback here. timeline_tile_test covers the incremental path. */
sh_tl_rows *sh_tl_rows_capture(void *palette, sh_tl_parent_fn parent)
{ (void)palette; (void)parent; return NULL; }
void sh_tl_rows_free(sh_tl_rows *rows) { (void)rows; }
int sh_tl_rows_mark(sh_tl_rows *rows, void *palette, const void *decl, int editor)
{ (void)rows; (void)palette; (void)decl; (void)editor; return -1; }
int sh_tl_rows_mark_model(sh_tl_rows *rows, void *palette, const void *model, const char *name, const char *request)
{ (void)rows; (void)palette; (void)model; (void)name; (void)request; return -1; }
int sh_timeline_tile_refresh_rows(sh_tl_rows *rows, sh_tl_admit_fn check)
{ (void)rows; (void)check; return -1; }
void sh_timeline_tile_sorts(int *sorts, int *unscoped, int *guarded) { (void)sorts; (void)unscoped; (void)guarded; }
const char *sh_apply_engine_block_heap_name(const void *p) { (void)p; return ""; }
static sh_run_on_main_fn fe_dispatch;
void sh_apply_engine_get_run_on_main(sh_run_on_main_fn *run_on_main) { if (run_on_main) *run_on_main = fe_dispatch; }
void sh_modvt_before_pass(const char *phase) { (void)phase; }
void sh_modvt_served(const char *request) { (void)request; }
static unsigned vt_sync_requests;
void sh_modvt_request_sync(void) { vt_sync_requests++; }
void sh_modvt_print_status(void) {}
void sh_modsound_before_pass(const char *phase) { (void)phase; }
static unsigned audio_scope_checks;
int sh_modsound_apply_rows(void) { audio_scope_checks++; return 0; }
void sh_modsound_print_status(void) {}
int sh_modsound_stock_before_map(const char *const *hashes, int n) { (void)hashes; (void)n; return 0; }
static int string_requests, string_drains;
void sh_strids_request_refresh(void) { ++string_requests; }
int sh_strids_scope_check(void) { return 0; }
int sh_strids_refresh_pending(void) { ++string_drains; return 0; }
void sh_strids_set_process_heap(const struct sh_process_heap_api *api) { (void)api; }
void sh_strids_set_language_reader(char *(*read_language)(void)) { (void)read_language; }
int sh_editor_delete_native_pending(void) { return 0; }
int sh_modtypeinfo_install(const struct sig_result *results, size_t count, const uint8_t *module_base)
{ (void)results; (void)count; (void)module_base; return 0; }
void sh_modtypeinfo_after_palette(void *palette) { (void)palette; }
static int g_typeinfo_dropped;
void sh_modtypeinfo_decl_changed(const char *type, const char *name) { (void)type; (void)name; g_typeinfo_dropped++; }
int sh_companions_ensure(const char *phase) { (void)phase; return 0; }
void sh_companions_refresh(void) {}
void sh_script_hooks_gate(int gate) { (void)gate; }
int sh_script_hooks_open(void) { return 0; }
void sh_clip_events_play_begin(void) {}
void sh_clip_events_map_end(void) {}
void sh_attach_tags_play_begin(void) {}
void sh_attach_tags_map_end(void) {}
void sh_sync_clock_play_begin(void) {}
void sh_sync_clock_map_end(void) {}
void sh_phase_sync_play_begin(void) {}
void sh_phase_sync_map_end(void) {}
void sh_pose_driver_play_begin(void) {}
void sh_pose_driver_map_end(void) {}
void sh_ai_gore_play_begin(void) {}
void sh_ai_gore_map_end(void) {}

/* ------------------------------------------------------------------ the faked engine */

/* An idResource: name at +0x08, owning list at +0x10, lifetime at +0x28,
 * state at +0x2c. */
typedef struct fe_res {
    unsigned char pad0[8];
    const char *name;
    void *list;
    unsigned char pad1[0x10];
    unsigned lifetime;
    unsigned char state;
    unsigned char pad2[3];
    struct fe_res *child;         /* the test's: what this resource's load loads */
    int loads;                    /* the test's: generic loads run */
    unsigned char pad3[0x1c8];
} fe_res;

struct fe_list {
    void *unused;
    const char *type, *cls;
    struct fe_list *next;
    fe_res **entries;
    int count;
};

#define FE_MAX 16
static fe_res g_res[FE_MAX];
static fe_res *fe_entries[FE_MAX];
static int g_nres;
static const char *fe_demand_name;
static unsigned char g_manager[64];        /* one manager answers every type */
static void *g_vtable[16];
static void *g_registry_obj[1];
static unsigned char g_anchor_bytes[0x40];
static uint32_t g_main_id;
static sh_render_sync_fn fe_render_table[17];
static sh_render_system fe_renderer = { fe_render_table };
static sh_render_system *fe_render_slot = &fe_renderer;
static int fe_render_joins;

static void fe_render_sync(sh_render_system *self, unsigned char a, unsigned char b, unsigned char c)
{
    CHECK(self == &fe_renderer && !a && !b && !c);
    fe_render_joins++;
}
static unsigned char g_memlocal[0x100];    /* idMemLocal: heap ids at +0x44, depth at +0xc4 */

static void *fe_type(void *registry, const char *type) { (void)registry; (void)type; return g_manager; }
static void *fe_source(void *manager, const char *name) { (void)name; return manager; }
static unsigned char fe_register(void *registry, const void *path, void *x) { (void)registry; (void)path; (void)x; return 1; }

static fe_res *fe_find(const char *name)
{
    int i;
    for (i = 0; i < g_nres; ++i) if (!strcmp(g_res[i].name, name)) return &g_res[i];
    return NULL;
}

static fe_res *fe_add(const char *name, unsigned lifetime, unsigned char state)
{
    fe_res *r = &g_res[g_nres++];
    memset(r, 0, sizeof *r);
    r->name = name;
    r->list = g_manager;
    r->lifetime = lifetime;
    r->state = state;
    fe_entries[g_nres - 1] = r;
    *(fe_res ***)(g_manager + ME_LIST_ENTRIES) = fe_entries;
    *(int *)(g_manager + ME_LIST_COUNT) = g_nres;
    return r;
}

static void *fe_pure_decl(void *manager, const char *name)
{
    return manager == g_manager ? fe_find(name) : NULL;
}

static void *fe_decl(void *manager, const char *name, unsigned char create)
{
    fe_res *r = fe_find(name);
    (void)manager;
    if (!r && fe_demand_name && !strcmp(name, fe_demand_name)) {
        r = fe_add(name, 1, 2);
        g_generic_load(r);
    }
    if (!r && create) r = fe_add(name, 1, 2);
    return r;
}

/* The heap stack, as idMemLocal keeps it. */
static void *fe_heap_get(void) { return g_memlocal; }
static void fe_heap_push(void *self, int id)
{
    int depth = *(int *)((unsigned char *)self + 0xc4);
    *(int *)((unsigned char *)self + 0x44 + depth * 4) = id;
    *(int *)((unsigned char *)self + 0xc4) = depth + 1;
}
static void fe_heap_pop(void *self) { (*(int *)((unsigned char *)self + 0xc4))--; }

/* The load body (the trampoline): the engine's loader, which loads what the
 * resource uses through the detoured entry, as ResourceMaterialize does. */
static void fe_load_body(void *res)
{
    fe_res *r = (fe_res *)res;
    r->loads++;
    r->state = 0;
    if (r->child) g_generic_load(r->child);
}

/* The detoured entry: every load goes through the nesting hook. */
static void fe_load_entry(void *res) { me_load_hook(res); }

static void fe_reset(void)
{
    int32_t disp;
    memset(g_res, 0, sizeof g_res);
    memset(g_manager, 0, sizeof g_manager);
    fe_demand_name = NULL;
    g_nres = 0;
    memset(g_memlocal, 0, sizeof g_memlocal);
    sh_modserve_attrib_reset();
    (void)sh_modserve_left_to_map(NULL, 0);
    g_vtable[7] = (void *)fe_register;
    g_vtable[11] = (void *)fe_type;
    g_registry_obj[0] = g_vtable;
    /* DeclRegistryAnchor: MOV RCX,[rip+disp] at +0x10 naming the registry pointer. */
    memset(g_anchor_bytes, 0, sizeof g_anchor_bytes);
    memcpy(g_anchor_bytes + 0x10, "\x48\x8b\x0d", 3);
    {
        static void *registry_slot;
        registry_slot = g_registry_obj;
        disp = (int32_t)((intptr_t)&registry_slot - (intptr_t)(g_anchor_bytes + 0x17));
    }
    memcpy(g_anchor_bytes + 0x13, &disp, 4);
    g_anchor = g_anchor_bytes;
    g_register = (register_fn)fe_register;
    g_type = (type_fn)fe_type;
    g_decl = (find_decl_fn)fe_decl;
    g_pure_decl = fe_pure_decl;
    g_generic_load = (generic_load_fn)fe_load_entry;
    g_load_orig = (generic_load_fn)fe_load_body;
    /* Most fixtures drive registration directly, after serving starts. */
    g_resource_tracking = sh_modserve_tracking_needed(1, 0, 0);
    g_main_id = GetCurrentThreadId();
    g_main_thread_at = (const uint8_t *)&g_main_id;
    fe_render_table[16] = fe_render_sync;
    g_render_system = &fe_render_slot;
    fe_render_joins = 0;
    g_heap.get = fe_heap_get;
    g_heap.push = fe_heap_push;
    g_heap.pop = fe_heap_pop;
    g_last_error = NULL;
    g_bound = 1;
    InterlockedExchange(&g_editor_pass_done, 0);
    InterlockedExchange(&g_palette_wanted, 0);
    log_clear();
}

/* ------------------------------------------------------------------ the keepability rule */

static void test_resource_tracking_startup(void)
{
    fe_reset();
    g_resource_tracking = 0;
    me_enable_resource_tracking();
    CHECK(!me_tracks_content() && !me_tracks_loads());
    fe_res *stock = fe_add("stock/plain", 1, 2);
    me_load_hook(stock);
    CHECK(stock->loads == 1 && stock->lifetime == 1 && !sh_modserve_kept_has(stock));
    g_editor_pass_done = 1;
    me_enable_resource_tracking();
    CHECK(me_tracks_loads() && !me_tracks_content());
    g_editor_pass_done = 0;
    me_enable_resource_tracking();
    CHECK(me_tracks_loads() && !me_tracks_content());
}

/* A map pass's step (persist 0) returns to the engine's level and joins no kept set, nor does what its load
 * loads; a kept step's decl and its load's children are kept. */
static void test_op_load_levels(void)
{
    fe_res *def, *model, *row, *rowmodel;
    unsigned state, lifetime;
    sh_modserve_attrib a;
    fe_reset();
    def = fe_add("mods/abcdefgh/imp_blue", 1, 2);
    model = fe_add("md6/mods/abcdefgh/imp_blue.md6", 1, 2);
    def->child = model;
    fe_heap_push(g_memlocal, 0);
    CHECK(op_load(NULL, "entityDef", def->name, 0, &state, &lifetime) == 1);
    CHECK(def->loads == 1 && model->loads == 1);
    CHECK(def->lifetime == 1 && lifetime == 1 && model->lifetime == 1);
    CHECK(!sh_modserve_kept_has(def) && !sh_modserve_kept_has(model));
    /* The next close (the Play entry's) raises nothing of it. */
    CHECK(sh_modserve_attrib_close(NULL, 0, &a) == 0 || a.raised == 0);
    CHECK(def->lifetime == 1 && model->lifetime == 1);

    row = fe_add("mods/abcdefgh/imp_blue_row", 1, 2);
    rowmodel = fe_add("md6/mods/abcdefgh/imp_blue_row.md6", 1, 2);
    row->child = rowmodel;
    CHECK(op_load(NULL, "entityDef", row->name, 1, &state, &lifetime) == 1);
    CHECK(row->lifetime == 4 && lifetime == 4 && sh_modserve_kept_has(row));
    CHECK(rowmodel->lifetime == 4 && sh_modserve_kept_has(rowmodel));
    fe_heap_pop(g_memlocal);
}

static void fe_note_heap(fe_res *resource, int heap)
{
    int kept;
    int depth = sh_modserve_attrib_enter(resource, heap, &kept);
    sh_modserve_attrib_leave(depth);
}

static void test_editor_closure_load(void)
{
    struct fe_list md6 = { NULL, "md6Def", "idDeclMD6" };
    unsigned state, lifetime;
    fe_reset();
    fe_res *row = fe_add("row", 1, 2);
    fe_res *dependency = fe_add("dependency", 1, 2);
    fe_res *ready = fe_add("ready", 1, 0);
    fe_res *parent = fe_add("parent", 1, 0);
    fe_res *child = fe_add("child", 1, 2);
    child->list = parent->list = &md6;
    *(fe_res **)((unsigned char *)child + 0x98) = parent;
    fe_note_heap(row, 2);
    fe_note_heap(dependency, 2);
    fe_note_heap(ready, 2);
    fe_note_heap(parent, 2);

    fe_heap_push(g_memlocal, 0);
    CHECK(op_load(NULL, "snapEditorEntityDef", row->name, 1, &state, &lifetime) == 0);
    CHECK(row->loads == 0 && row->lifetime == 1);
    CHECK(op_load(NULL, "material", dependency->name, 2, &state, &lifetime) == 1);
    CHECK(dependency->loads == 1 && state == 0 && lifetime == 4 && dependency->lifetime == 4);
    CHECK(op_load(NULL, "entityDef", ready->name, 2, &state, &lifetime) == 1);
    CHECK(ready->loads == 0 && state == 0 && lifetime == 1 && !sh_modserve_kept_has(ready));
    /* The MD6 load succeeded. The map-loaded parent prevents a session hold, and both remain at 1. */
    CHECK(op_load(NULL, "md6Def", child->name, 2, &state, &lifetime) == 1);
    CHECK(child->loads == 1 && state == 0 && lifetime == 1 && child->lifetime == 1 && parent->lifetime == 1);
    fe_heap_pop(g_memlocal);
}

static void test_keep_parsed_targets(void)
{
    struct fe_list md6 = { NULL, "md6Def", "idDeclMD6" };
    struct fe_list entity = { NULL, "entityDef", "idDeclEntityDef" };
    fe_reset();
    fe_res *child = fe_add("child", 1, 0);
    fe_res *parent = fe_add("parent", 1, 0);
    fe_res *model = fe_add("model", 1, 0);
    child->list = parent->list = &md6;
    *(fe_res **)((unsigned char *)child + 0x98) = parent;
    *(fe_res **)((unsigned char *)parent + 0x60) = model;
    fe_note_heap(model, 2);
    CHECK(!sh_modserve_keepable(child) && !sh_modserve_keep(child));
    CHECK(child->lifetime == 1 && parent->lifetime == 1 && model->lifetime == 1);
    fe_note_heap(model, 0);
    fe_note_heap(parent, 2);
    CHECK(!sh_modserve_keepable(child) && !sh_modserve_keep(child) && child->lifetime == 1);
    fe_note_heap(parent, 0);
    CHECK(sh_modserve_keepable(child) && child->lifetime == 1 && parent->lifetime == 1 && model->lifetime == 1);
    CHECK(sh_modserve_keep(child) && child->lifetime == 4 && parent->lifetime == 4 && model->lifetime == 4);

    fe_res *derived = fe_add("derived", 1, 0);
    fe_res *base = fe_add("base", 2, 0);
    derived->list = base->list = &entity;
    *(fe_res **)((unsigned char *)derived + 0x160) = base;
    CHECK(!sh_modserve_keepable(derived) && !sh_modserve_keep(derived) && derived->lifetime == 1);
    ((unsigned char *)derived)[0x128] = 1;
    CHECK(sh_modserve_keepable(derived));  /* Expanded text needs no parent object. */
    ((unsigned char *)derived)[0x128] = 0;
    base->lifetime = 1;
    *(fe_res **)((unsigned char *)base + 0x160) = derived;
    CHECK(!sh_modserve_keepable(derived) && !sh_modserve_keep(derived));
    CHECK(derived->lifetime == 1 && base->lifetime == 1);
    *(fe_res **)((unsigned char *)base + 0x160) = NULL;
    CHECK(sh_modserve_keepable(derived) && sh_modserve_keep(derived));
    CHECK(derived->lifetime == 4 && base->lifetime == 4);
}

/* An editor row's animWeb parsed by the in-editor reload after a Play exit
 * (a map heap selected) stays at level 1 when the keeper reaches it, with one
 * line; one parsed in process heap 0 is kept. */
static void test_keep_ref_map_heap(void)
{
    fe_res *web, *mat;
    me_keep k;
    int depth, kept;
    fe_reset();
    web = fe_add("mods/abcdefgh/x_editor", 1, 0);
    mat = fe_add("mods/abcdefgh/x_material", 1, 0);
    depth = sh_modserve_attrib_enter(web, 3, &kept);   /* its load ran in a map heap */
    sh_modserve_attrib_leave(depth);
    depth = sh_modserve_attrib_enter(mat, 0, &kept);   /* this one in process heap 0 */
    sh_modserve_attrib_leave(depth);
    memset(&k, 0, sizeof k);
    me_keep_ref(&k, "animWeb", web->name, "row_x");
    CHECK(web->lifetime == 1 && !sh_modserve_kept_has(web) && k.left == 1 && k.kept == 0);
    CHECK(log_has("animWeb 'mods/abcdefgh/x_editor' left at level 1") && log_has("map's heap"));
    me_keep_ref(&k, "material", mat->name, "row_x");
    CHECK(mat->lifetime == 4 && sh_modserve_kept_has(mat) && k.kept == 1);
    /* Loaded again in process heap 0, it is kept at the next keep. */
    depth = sh_modserve_attrib_enter(web, 0, &kept);
    sh_modserve_attrib_leave(depth);
    me_keep_ref(&k, "animWeb", web->name, "row_x");
    CHECK(web->lifetime == 4 && k.kept == 2);
}

/* A held render model loaded in process heap 0 is kept through the rule. */
static void test_held_model_kept(void)
{
    fe_res *m, *second;
    void *head = NULL;
    me_held_load r;
    me_closure outer;
    fe_reset();
    g_res_head = &head;
    fe_marks = 0;
    m = fe_add("models/mods/abcdefgh/rock.lwo", 1, 4);
    second = fe_add("models/mods/abcdefgh/second.lwo", 1, 4);
    memset(&r, 0, sizeof r);
    fe_heap_push(g_memlocal, 0);
    CHECK(me_held_one(&r, "missing", NULL) == 1 && r.skipped == 1 && !fe_marks);
    CHECK(fe_render_joins == 0);
    CHECK(me_held_one(&r, m->name, m) == 1);
    CHECK(m->loads == 1 && m->lifetime == 4 && sh_modserve_kept_has(m) && r.reloaded == 1 && !r.failed);
    CHECK(me_held_one(&r, second->name, second) == 1 && second->loads == 1 && second->lifetime == 4);
    CHECK(fe_render_joins == 1);
    CHECK(fe_marks == 1 && r.keeper.counted && g_mark_depth == 1);
    me_close_watermark(&r.keeper, "test", "held models");
    memset(&r, 0, sizeof r);
    me_closure_begin(&outer);
    CHECK(me_held_one(&r, m->name, m) == 1 && !r.keeper.counted && g_mark_depth == 1 && fe_marks == 2);
    me_close_watermark(&outer, "test", "enclosing pass");
    fe_heap_pop(g_memlocal);
    CHECK(g_mark_depth == 0);
    g_res_head = NULL;
}

static void test_refresh_module(void)
{
    static unsigned char editor[ED_DEACT_REASON_OFF + 8];
    unsigned char *saved = g_editor;
    void *head = NULL;
    fe_reset();
    g_editor = editor;
    g_res_head = &head;
    fe_res *decl = fe_add("maps/modules/mods/abcdefgh/test.decl", 4, 0);
    fe_res *world = fe_add("maps/modules/mods/abcdefgh/test/_combo/world.bcm", 1, 0);
    fe_res *stock = fe_add("maps/modules/stock/_combo/world.bcm", 4, 0);
    CHECK(!sh_modserve_refresh_module(decl->name, decl, world, NULL));
    CHECK(!sh_modserve_refresh_module(decl->name, decl, stock, NULL));
    world->lifetime = 4;
    *(int *)(editor + ED_DEACT_REASON_OFF) = 3;
    CHECK(!sh_modserve_refresh_module(decl->name, decl, world, NULL));
    CHECK(!decl->loads && !fe_render_joins);
    editor[ED_ACTIVE_OFF] = 1;
    CHECK(sh_modserve_refresh_module(decl->name, decl, world, world));
    CHECK(decl->loads == 1 && world->loads == 1 && !stock->loads);
    CHECK(fe_render_joins == 1 && !g_mark_depth && !*(int *)(g_memlocal + 0xc4));
    g_editor = saved;
    g_res_head = NULL;
}

static void test_placement_lifetimes(void)
{
    char root[MAX_PATH], mod[MAX_PATH], *why = NULL;
    sh_mb_bundle bundle;
    const char *hash;
    fe_res *row, *entity, *anchor;
    fe_res *row_entries[1], *other_entries[4];
    struct fe_list entities = { NULL, "entityDef", "idDeclEntityDef", NULL, other_entries, 2 };
    struct fe_list rows = { NULL, "snapEditorEntityDef", "idDeclSnapEditorEntityDef", &entities, row_entries, 1 };
    struct fe_list *head = &rows;
    fe_reset();
    CHECK(mt_temp_dir("keepers", root, sizeof root));
    snprintf(mod, sizeof mod, "%s\\pack", root);
    mt_write(mod, "mod.json", "{\"name\":\"Test\",\"snapmap-plus\":{\"format\":2,\"salt\":\"abcdefgh\"}}");
    mt_write(mod, "entities\\placed.decl", "{ edit = { } }");
    mt_write(mod, "decls\\snapeditorentitydef\\placed.decl", "{ edit = { entityDef = \"entities/placed\"; } }");
    CHECK(sh_mb_build(mod, NULL, NULL, &bundle));
    CHECK(sh_mb_write(&bundle, mod, &why));
    CHECK(sh_modserve_index_build(root) == 1);
    hash = bundle.hash;
    sh_modserve_scope_enable(1);
    sh_modserve_scope_set(&hash, 1, 1);
    g_res_head = &head;
    row_entries[0] = row = fe_add("mods/abcdefgh/placed", 1, 0);
    other_entries[0] = entity = fe_add("mods/abcdefgh/placed", 1, 0);
    other_entries[1] = anchor = fe_add("anchor", 4, 0);

    fe_marks = fe_named_passes = fe_shared_passes = fe_attrib_passes = 0;
    me_keep_resources("test", 0);
    CHECK(fe_marks == 0 && fe_shared_passes == 1 && fe_named_passes == 0 && fe_attrib_passes == 1);
    CHECK(row->lifetime == 1 && entity->lifetime == 1);

    /* An attributed child becomes a new root for a named dependency. */
    sh_modserve_kept_add(anchor);
    CHECK(sh_modserve_attrib_note(anchor, row) == 1);
    fe_named_passes = fe_shared_passes = fe_attrib_passes = 0;
    me_keep_resources("test", 0);
    CHECK(fe_marks == 0 && fe_shared_passes == 1 && fe_named_passes == 1 && fe_attrib_passes == 2);
    CHECK(row->lifetime == 4 && entity->lifetime == 4);

    other_entries[2] = fe_add("map_parent", 1, 0);
    other_entries[3] = fe_add("map_child", 1, 0);
    entities.count = 4;
    CHECK(!sh_modserve_attrib_note(other_entries[2], other_entries[3]));
    me_keep_resources("play", 1);
    sh_modserve_kept_add(other_entries[2]);
    me_keep_resources("after purge", 0);
    CHECK(other_entries[3]->lifetime == 1);
    g_res_head = NULL;
    sh_modserve_scope_set(NULL, 0, 0);
    sh_modserve_scope_enable(0);
    sh_mb_free(&bundle);
    free(why);
    mt_remove_tree(root);
}

/* Every re-parse of a decl drops its default type-info tree, whichever path
 * asks for it (a refresh, a map that serves its own copy of the salt, the
 * early shadows), so the tree follows the bytes the open map serves. */
static void test_reparse_drops_type_info(void)
{
    fe_res *def;
    me_reparse r;
    fe_reset();
    def = fe_add("mods/abcdefgh/imp_blue", 1, 0);
    memset(&r, 0, sizeof r);
    g_typeinfo_dropped = 0;
    fe_heap_push(g_memlocal, 0);
    g_render_system = NULL;
    CHECK(me_reparse_one(&r, "entityDef", def->name, "generated/decls/entitydef/mods/abcdefgh/imp_blue.decl",
                         "abcdefgh") == 0);
    CHECK(!g_typeinfo_dropped && !def->loads && !fe_render_joins);
    memset(&r, 0, sizeof r);
    g_render_system = &fe_render_slot;
    CHECK(me_reparse_one(&r, "entityDef", def->name, "generated/decls/entitydef/mods/abcdefgh/imp_blue.decl",
                         "abcdefgh") == 1);
    fe_heap_pop(g_memlocal);
    CHECK(r.reparsed == 1 && def->loads == 1 && g_typeinfo_dropped == 1);
    CHECK(fe_render_joins == 1);
}

static void test_loaded_skeleton_generation(void)
{
    const char *path = "generated/skeleton/md6/mods/abcdefgh/test.bmd6skl";
    const char *other = "0000000000000000111111111111111122222222222222223333333333333333";
    char root[MAX_PATH], mod[MAX_PATH], *why = NULL;
    sh_mb_bundle bundle;
    sh_modserve_refresh refresh;
    sh_modledger_ident served;
    fe_res *rig;
    const char *hash;
    void *head = g_manager;
    fe_reset();
    g_res_head = &head;
    *(const char **)(g_manager + ME_LIST_TYPE) = "skeleton";
    *(const char **)(g_manager + ME_LIST_CLASS) = "idMD6Skel";
    CHECK(mt_temp_dir("rigrefresh", root, sizeof root));
    snprintf(mod, sizeof mod, "%s\\pack", root);
    mt_write(mod, "mod.json", "{\"name\":\"Test\",\"snapmap-plus\":{\"format\":2,\"salt\":\"abcdefgh\"}}");
    mt_write(mod, "meshes\\test.bmd6skl", "test rig");
    CHECK(sh_mb_build(mod, NULL, NULL, &bundle));
    CHECK(sh_mb_write(&bundle, mod, &why));
    CHECK(sh_modserve_index_build(root) == 1);
    hash = bundle.hash;
    sh_modserve_scope_enable(1);
    sh_modserve_scope_set(&hash, 1, 1);
    CHECK(me_now_ident(path, &served));
    rig = fe_add("md6/mods/abcdefgh/test.md6skl", 1, 0);
    CHECK(sh_modledger_record("GENERATED\\skeleton\\md6\\mods\\abcdefgh\\test.bmd6skl", &served));
    CHECK(!me_rig_conflict(&hash, 1, 0));
    sh_mb_free(&bundle);
    mt_write(mod, "entities\\unrelated.decl", "{ edit = {} }");
    CHECK(sh_mb_build(mod, NULL, NULL, &bundle) && sh_mb_write(&bundle, mod, &why));
    CHECK(sh_modserve_index_build(root) == 1);
    sh_modserve_scope_set(&hash, 1, 1);
    CHECK(!me_rig_conflict(&hash, 1, 0));
    sh_mb_free(&bundle);
    mt_write(mod, "meshes\\test.bmd6skl", "new rig");
    CHECK(sh_mb_build(mod, NULL, NULL, &bundle) && sh_mb_write(&bundle, mod, &why));
    CHECK(sh_modserve_index_build(root) == 1);
    sh_modserve_scope_set(&hash, 1, 1);
    CHECK(me_rig_conflict(&hash, 1, 0) && me_rig_conflict(NULL, 0, 1));
    CHECK(!me_rig_conflict(&other, 1, 0));
    CHECK(sh_modserve_refresh_owed());
    CHECK(sh_modserve_refresh_after_rescan(&refresh) == 2 && refresh.needs_restart == 1);
    CHECK(!strcmp(refresh.note, SH_MODSERVE_RIG_RESTART));
    CHECK(sh_modserve_refresh_deferred(&refresh) == 2 && refresh.needs_restart == 1);
    CHECK(sh_modserve_scope_apply("map load") == SH_MODSERVE_RESTART_REQUIRED);
    CHECK(modserve_activate_bundles(&hash, 1) == SH_MODSERVE_RESTART_REQUIRED);
    CHECK(modserve_activate_bundles(NULL, 0) == 0);
    CHECK(!rig->loads);
    rig->state = 2;
    CHECK(!me_rig_conflict(&hash, 1, 0) && !me_rig_conflict(NULL, 0, 1));
    /* Once the live conflict clears, a listing retry does not replay the
     * old skeleton change. File history alone never demands a restart. */
    sh_modserve_diff history;
    sh_modserve_last_diff(&history);
    CHECK(history.changed && !history.changed_restart);
    InterlockedExchange(&g_palette_revision, sh_modserve_row_revision());
    InterlockedExchange(&g_palette_reparse_dirty, 0);
    InterlockedExchange(&g_refresh_listing, 1);
    int checks = fe_actor_checks;
    CHECK(sh_modserve_refresh_owed() && sh_modserve_refresh_deferred(&refresh) == 0);
    CHECK(!refresh.needs_restart && !refresh.needs_map_reload && !g_refresh_listing && fe_actor_checks == checks);
    sh_modserve_last_diff(&history);
    CHECK(history.changed && !history.changed_restart);
    sh_modledger_reset();
    g_res_head = NULL;
    sh_modserve_scope_set(NULL, 0, 0);
    sh_modserve_scope_enable(0);
    sh_mb_free(&bundle);
    free(why);
    mt_remove_tree(mod);
    CHECK(sh_modserve_index_build(root) == 0);
    mt_remove_tree(root);
}

static void test_refresh_looks_up_only_held_decls(void)
{
    const char *request = "generated/decls/entitydef/props/test.decl";
    for (int native = 0; native < 2; ++native) {
        me_refresh c = {0};
        sh_modserve_refresh_item change = {"entityDef", "props/test", request, "pack", SH_MODSERVE_RF_DECL, 0, 1, 1};
        fe_reset();
        if (!native) g_pure_decl = NULL;
        fe_demand_name = change.name;
        fe_heap_push(g_memlocal, 0);
        CHECK(me_reparse_one(&c.decls, change.type, change.name, request, "pack") == 0);
        CHECK(me_refresh_visit(&c, &change) == 1 && c.not_held == 1 && g_nres == 0);
        fe_res *obj = g_decl(g_manager, change.name, 0);
        CHECK(obj && g_nres == 1 && obj->loads == 1);
        obj->state = 2;
        CHECK(me_reparse_one(&c.decls, change.type, change.name, request, "pack") == 0);
        CHECK(c.decls.pending == 1 && obj->loads == 1 && obj->state == 2);
        obj->state = 0;
        CHECK(me_refresh_visit(&c, &change) == 1 && obj->loads == 2);
        change.gone = 1;
        CHECK(me_refresh_visit(&c, &change) == 1 && obj->loads == 3 && obj->lifetime == 1);
        fe_heap_pop(g_memlocal);
    }
}

static void test_palette_repairs_early_default_without_mods(void)
{
    fe_res *unknown;
    fe_reset();
    CHECK(!sh_modserve_active());
    unknown = fe_add("unknown/unknown", 4, 0);
    fe_pending_default = "generated/decls/snapeditorentitydef/unknown/unknown.decl";
    sh_modserve_palette_before_build(NULL);
    CHECK(unknown->loads == 1 && unknown->lifetime == 4 && !fe_pending_default);
    sh_modserve_palette_before_build(NULL);
    CHECK(unknown->loads == 1);
    {
        fe_res *graph = fe_add("states/behaviors", 4, 0);
        fe_pending_enemy_route = "generated/decls/aifsmmanager/states/behaviors.decl";
        me_reparse_early("play", 0);
        CHECK(graph->loads == 1 && graph->lifetime == 4 && !fe_pending_enemy_route);
        me_reparse_early("play", 0);
        CHECK(graph->loads == 1);
        graph = fe_add("states/alertcycle", 4, 0);
        fe_pending_enemy_route = "generated/decls/aifsmmanager/states/alertcycle.decl";
        me_reparse_early("play", 0);
        CHECK(graph->loads == 1 && graph->lifetime == 4 && !fe_pending_enemy_route);
    }
}

/* A refresh item of type "model" (a .bmodel) is a static model; a walk holding one begins a static-model reload
 * pass, and one without does not. */
static void test_static_model_kind(void)
{
    me_raw r;
    me_raw_name n[2];
    memset(&r, 0, sizeof r);
    memset(n, 0, sizeof n);
    CHECK(me_raw_kind("model") == ME_RAW_SMODEL && me_raw_kind("baseModel") == ME_RAW_MODEL &&
          me_raw_kind("image") == ME_RAW_IMAGE && me_raw_kind("anim") == ME_RAW_ANIM);
    r.names = n;
    r.cap = 2;
    (void)me_raw_collect(&r, "baseModel", "md6/x.md6mesh", "generated/basemodel/x.bmd6model", "b");
    g_smodel_begins = 0;
    me_raw_smodel_begin(&r);
    CHECK(g_smodel_begins == 0);
    (void)me_raw_collect(&r, "model", "cooked/model/models/x.bmodel", "cooked/model/models/x.bmodel", "b");
    me_raw_smodel_begin(&r);
    CHECK(g_smodel_begins == 1 && r.names[1].kind == ME_RAW_SMODEL);
}

static void test_raw_refresh_waits_for_renderer(void)
{
    sh_modserve_refresh_item change = { 0 };
    me_refresh c = { 0 };
    fe_res *model;
    fe_reset();
    model = fe_add("md6/x.md6mesh", 1, 4);
    change.kind = SH_MODSERVE_RF_MODEL;
    change.gates_live = 1;
    c.stage = 1;
    (void)me_raw_collect(&c.raw, "baseModel", model->name, "generated/basemodel/x.bmd6model", "b");
    g_render_system = NULL;
    me_raw_one(&c.raw, "idMD6Model", model, model->name);
    CHECK(model->state == 4 && !model->loads && !fe_render_joins);
    CHECK(!me_refresh_visit(&c, &change));
    free(c.raw.names);

    memset(&c, 0, sizeof c);
    c.stage = 1;
    (void)me_raw_collect(&c.raw, "baseModel", model->name, "generated/basemodel/x.bmd6model", "b");
    g_render_system = &fe_render_slot;
    fe_heap_push(g_memlocal, 0);
    me_raw_one(&c.raw, "idMD6Model", model, model->name);
    fe_heap_pop(g_memlocal);
    CHECK(model->loads == 1 && c.raw.models == 1 && fe_render_joins == 1);
    CHECK(me_refresh_visit(&c, &change));
    free(c.raw.names);
}

/* The list of models, images and anims a pass reloads has no fixed cap. */
static void test_raw_names_grow(void)
{
    me_raw r;
    int i;
    memset(&r, 0, sizeof r);
    for (i = 0; i < 5000; i++) (void)me_raw_collect(&r, "image", "x", "generated/image/x.bimage", "b");
    CHECK(r.n == 5000 && r.cap >= 5000 && r.dropped == 0 && r.names && r.names[4999].kind == ME_RAW_IMAGE);
    free(r.names);
}

static void test_prefab_adds_a_row_to_the_open_palette(void)
{
    char root[MAX_PATH], mod[MAX_PATH], *why = NULL;
    sh_mb_bundle bundle;
    const char *hash;
    fe_reset();
    CHECK(mt_temp_dir("prefabrow", root, sizeof root));
    g_source = fe_source;
    snprintf(mod, sizeof mod, "%s\\pack", root);
    mt_write(mod, "mod.json", "{\"name\":\"Test\",\"snapmap-plus\":{\"format\":2,\"salt\":\"abcdefgh\"}}");
    mt_write(mod, "entities\\placed.decl", "{ edit = { } }");
    mt_write(mod, "decls\\snapeditorentitydef\\placed.decl", "{ edit = { entityDef = \"entities/placed\"; } }");
    CHECK(sh_mb_build(mod, NULL, NULL, &bundle));
    CHECK(bundle.file_count == 2);
    CHECK(sh_mb_write(&bundle, mod, &why));
    CHECK(sh_modserve_index_build(root) == 1);
    sh_modserve_scope_enable(1);
    hash = bundle.hash;
    sh_modserve_scope_set(&hash, 1, 1);
    *(void **)(fe_palette + PAL_ENTRIES_OFF) = fe_palette_rows;
    *(int *)(fe_palette + PAL_COUNT_OFF) = 1;
    *(const char **)(fe_new_sedef + SEDEF_NAME_OFF) = "mods/abcdefgh/placed";
    fe_has_palette = 1;
    CHECK(!pal_has(NULL, "mods/abcdefgh/placed"));
    CHECK(sh_modserve_scope_activate("prefab") >= 0);
    CHECK(fe_rebuilds == 1 && pal_has(NULL, "mods/abcdefgh/placed"));
    CHECK(sh_modserve_scope_activate("prefab") >= 0 && fe_rebuilds == 1);
    sh_modserve_scope_set(NULL, 0, 1);
    *(int *)(fe_palette + PAL_COUNT_OFF) = 1;
    const char *inherit = "mods/abcdefgh/placedEntity", *missing = NULL;
    *(const char **)(fe_record + 0x58) = inherit;
    CHECK(sh_modserve_prefab_rows(&inherit, 1, &missing) && !missing && fe_rebuilds == 2);
    CHECK(sh_modserve_prefab_rows(&inherit, 1, &missing) && fe_rebuilds == 2);
    inherit = "mods/abcdefgh/absent";
    CHECK(!sh_modserve_prefab_rows(&inherit, 1, &missing) && missing == inherit);

    CHECK(!strstr(g_log, "FAULTED") && !strstr(g_log, "NOT READY"));
    fe_has_palette = 0;
    sh_modserve_scope_set(NULL, 0, 0);
    sh_modserve_scope_enable(0);
    sh_mb_free(&bundle);
    free(why);
    mt_remove_tree(root);
}

/* A listed build no activation was attempted for is owed one, whichever path listed it: a save lists what the
 * map places and only applies it, and the Play entry's own reading of the map then finds the listing unchanged.
 * The Play entry registers the build's decls all the same, before the level loads its entities, and does it once. */
static int fe_play_source_calls;
static int fe_play_source(int when) { if (when == SH_MODSERVE_AT_PLAY) fe_play_source_calls++; return 0; }

static void test_play_entry_activates_an_unactivated_listing(void)
{
    char root[MAX_PATH], mod[MAX_PATH], *why = NULL;
    sh_mb_bundle bundle;
    const char *hash;
    fe_reset();
    CHECK(mt_temp_dir("playowed", root, sizeof root));
    g_source = fe_source;
    snprintf(mod, sizeof mod, "%s\\pack", root);
    mt_write(mod, "mod.json", "{\"name\":\"Test\",\"snapmap-plus\":{\"format\":2,\"salt\":\"abcdefgh\"}}");
    mt_write(mod, "entities\\placed.decl", "{ edit = { } }");
    CHECK(sh_mb_build(mod, NULL, NULL, &bundle));
    CHECK(sh_mb_write(&bundle, mod, &why));
    CHECK(sh_modserve_index_build(root) == 1);
    sh_modserve_scope_enable(1);
    sh_modserve_set_scope_source(fe_play_source);
    hash = bundle.hash;

    /* Nothing listed: nothing owed. */
    sh_modserve_scope_set(NULL, 0, 1);
    CHECK(sh_modserve_scope_activation_owed() == 0);

    /* A save lists the build and applies: its decls are not registered, and that is owed. */
    CHECK(sh_modserve_scope_set(&hash, 1, 1) > 0);
    (void)sh_modserve_scope_apply("save");
    CHECK(sh_modserve_scope_activation_owed() == 1);
    CHECK(!log_has("activated 1 bundles"));

    /* Place in map lists what the paste names before staging it (ae_prepare_paste_content): the listing is the
     * save's already, so its own setting changes nothing, and the build is registered before the cursor-held
     * preview parses. */
    log_clear();
    CHECK(sh_modserve_scope_set(&hash, 1, 1) == 0 && sh_modserve_scope_activation_owed() == 1);
    CHECK(sh_modserve_scope_activate("place in map") >= 0 && log_has("place in map: activated 1 bundles"));
    CHECK(sh_modserve_scope_activation_owed() == 0);

    /* A map load without rows forgets what was activated; a save lists the build again. */
    me_activated_set(NULL, 0);
    CHECK(sh_modserve_scope_activation_owed() == 1);

    /* The Play entry reads the map (the listing does not change) and activates. */
    log_clear();
    fe_play_source_calls = 0;
    sh_modserve_play_begin();
    CHECK(fe_play_source_calls == 1 && log_has("play: activated 1 bundles"));
    CHECK(sh_modserve_scope_activation_owed() == 0);

    /* Once: the next Play entry of the same listing registers nothing again. */
    log_clear();
    sh_modserve_play_begin();
    CHECK(fe_play_source_calls == 2 && !log_has("activated"));

    /* The game's own order: EditorSaveAndPlay has set the deactivate reason and the session has cleared the
     * active byte before the map is converted, so the editor reads as playing when the Play entry runs. The
     * entry activates all the same; nothing else does until the editor is back. */
    {
        static unsigned char editor[ED_DEACT_REASON_OFF + 8];
        const unsigned char *was = g_editor;
        memset(editor, 0, sizeof editor);
        *(int *)(editor + ED_DEACT_REASON_OFF) = 3;
        g_editor = editor;
        CHECK(me_in_play() == 1);
        me_activated_set(NULL, 0);
        log_clear();
        CHECK(sh_modserve_scope_activation_owed() == 0);
        CHECK(sh_modserve_scope_activate("entity edit") >= 0 && !log_has("activated"));
        sh_modserve_play_begin();
        CHECK(fe_play_source_calls == 3 && log_has("play: activated 1 bundles"));
        CHECK(sh_modserve_scope_activation_owed() == 0);
        editor[ED_ACTIVE_OFF] = 1;
        *(int *)(editor + ED_DEACT_REASON_OFF) = 0;
        CHECK(me_in_play() == 0 && sh_modserve_scope_activation_owed() == 0);
        g_editor = was;
    }

    /* Outside an open map no activation can run, so none is owed. */
    sh_modserve_scope_set(NULL, 0, 1);
    sh_modserve_scope_set(&hash, 1, 0);
    CHECK(sh_modserve_scope_activation_owed() == 0);

    CHECK(!strstr(g_log, "FAULTED") && !strstr(g_log, "NOT READY"));
    sh_modserve_set_scope_source(NULL);
    sh_modserve_scope_set(NULL, 0, 0);
    sh_modserve_scope_enable(0);
    sh_mb_free(&bundle);
    free(why);
    mt_remove_tree(root);
}

static HANDLE fe_posted;
static sh_main_call_fn fe_posted_call;
static int fe_post_main(struct sh_iface *self, sh_main_call_fn fn, void *ctx, int timeout, int *result)
{
    (void)self; (void)ctx; (void)timeout;
    fe_posted_call = fn;
    *result = 1;
    SetEvent(fe_posted);
    return 1;
}

static int fe_mb_identify(void *ctx, const char *source, char sha[SH_MB_HASH_HEX + 1], unsigned long long *size)
{
    (void)ctx;
    return sh_modstock_identify(source, sha, size);
}
static int fe_mb_read(void *ctx, const char *source, const char *sha, unsigned char **bytes, size_t *len)
{
    (void)ctx;
    return sh_modstock_read(source, sha, bytes, len);
}

static int fe_gun_registered;
static int fe_inspector_saw_unregistered_gun;
static void fe_track_str_ctor(void *s, const char *text) { *(const char **)s = text; }
static void fe_track_str_dtor(void *s) { *(const char **)s = NULL; }
static void *fe_track_source(void *manager, const char *name)
{
    if (name && !strcmp(name, "mods/wawtest0/weapon/player/gun"))
        return fe_gun_registered ? manager : NULL;
    return manager;
}
static unsigned char fe_track_register(void *registry, const void *path, void *x)
{
    const char *s = path ? *(const char *const *)path : NULL;
    (void)registry; (void)x;
    if (s && strstr(s, "weapon/mods/wawtest0/weapon/player/gun.decl"))
        fe_gun_registered = 1;
    return 1;
}
static void fe_track_load_body(void *res)
{
    fe_res *r = (fe_res *)res;
    if (r && r->name && !strcmp(r->name, "weapon_inspector") && !fe_gun_registered)
        fe_inspector_saw_unregistered_gun = 1;
    fe_load_body(res);
}

static void test_cold_boot_defers_weapon_inspector_until_editor_rows(void)
{
    char root[MAX_PATH], mod[MAX_PATH], *why = NULL;
    sh_mb_bundle bundle;
    sh_mb_stock_ops stock_ops = {0};
    fe_res *insp;
    fe_reset();
    fe_stock_inspectors_on = 1;
    stock_ops.identify = fe_mb_identify;
    stock_ops.read = fe_mb_read;
    sh_mb_set_stock_ops(&stock_ops);
    sh_modserve_scope_enable(1);
    (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR);
    fe_gun_registered = 0;
    fe_inspector_saw_unregistered_gun = 0;
    g_source = fe_track_source;
    g_ctor = fe_track_str_ctor;
    g_dtor = fe_track_str_dtor;
    g_register = (register_fn)fe_track_register;
    g_vtable[7] = (void *)fe_track_register;
    g_load_orig = (generic_load_fn)fe_track_load_body;
    insp = fe_add("weapon_inspector", 4, 0);
    CHECK(mt_temp_dir("coldbootwep", root, sizeof root));
    CHECK(sh_modserve_index_build(root) == 0);

    /* Simulate cold-store boot finishing before any editor entry or map load:
     * weapon_inspector.decl must NOT re-parse while mods/wawtest0/weapon/player/gun is unregistered. */
    snprintf(mod, sizeof mod, "%s\\wawpack", root);
    mt_write(mod, "mod.json", "{\"name\":\"WaW\",\"snapmap-plus\":{\"format\":2,\"salt\":\"wawtest0\"}}");
    mt_write(mod, "decls\\weapon\\weapon\\player\\gun.decl", "{ edit = { } }");
    mt_write(mod, "decls\\propitem\\weapon\\coop\\gun.decl",
             "{ edit = { inventoryDecl = \"decls/weapon/weapon/player/gun\"; } }");
    mt_write(mod, "entities\\coop\\pickup\\gun_one_use.decl",
             "{ edit = { useableComponentDecl = \"decls/propitem/weapon/coop/gun\"; } }");
    mt_write(mod, "entities\\snapmaps\\pickups\\weapons\\gun.decl",
             "{ class = \"idSnapMapGameEntity_Spawner\"; edit = { spawnerEntityPair = { entityStatic = \"entities/coop/pickup/gun_one_use\"; entityPinata = \"entities/coop/pickup/gun_one_use\"; } useableComponentDecl = \"decls/propitem/weapon/coop/gun\"; } }");
    mt_write(mod, "decls\\snapeditorentitydef\\weapons\\gun.decl",
             "{ edit = { entityDef = \"entities/snapmaps/pickups/weapons/gun\"; } }");
    CHECK(sh_mb_build(mod, NULL, NULL, &bundle) && sh_mb_write(&bundle, mod, &why));

    fe_posted_call = NULL;
    fe_posted = CreateEventW(NULL, FALSE, FALSE, NULL);
    fe_dispatch = fe_post_main;
    CHECK(sh_modserve_boot_finished(1) == 1);
    CHECK(fe_posted_call == NULL && insp->loads == 0 && !fe_gun_registered);
    CHECK(me_refresh_main(NULL) == 1 && insp->loads == 0 && !fe_gun_registered);

    /* First editor entry: registers gun.decl BEFORE weapon_inspector re-parses. */
    fe_heap_push(g_memlocal, 0);
    sh_modserve_palette_before_build(NULL);
    fe_heap_pop(g_memlocal);
    CHECK(fe_gun_registered == 1);
    CHECK(insp->loads == 1);
    CHECK(fe_inspector_saw_unregistered_gun == 0);

    /* The listing is already current when Play runs. The editor-only
     * inspector still has to return to the game's bytes before spawning. */
    sh_modserve_scope_set(NULL, 0, 1);
    (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY);
    sh_modserve_diff diff;
    sh_modserve_last_diff(&diff);
    CHECK(diff.pending > 0);
    log_clear();
    sh_modserve_play_begin();
    sh_modserve_last_diff(&diff);
    CHECK(!diff.pending && !log_has("activated") && insp->loads == 2);
    sh_modserve_scope_set(NULL, 0, 0);
    sh_mb_set_stock_ops(NULL);
    sh_modserve_scope_enable(0);
    fe_stock_inspectors_on = 0;
    g_ctor = NULL;
    g_dtor = NULL;

    fe_dispatch = NULL;
    CloseHandle(fe_posted);
    sh_mb_free(&bundle);
    free(why);
    mt_remove_tree(root);
}

static void test_boot_refreshes_an_existing_palette(void)
{
    char root[MAX_PATH], mod[MAX_PATH], *why = NULL;
    sh_mb_bundle bundle;
    int previous = fe_rebuilds;
    fe_reset();
    CHECK(mt_temp_dir("bootpalette", root, sizeof root));
    CHECK(sh_modserve_index_build(root) == 0);
    fe_has_palette = fe_native_palette_callbacks = 1;
    *(void **)(fe_palette + PAL_ENTRIES_OFF) = fe_palette_rows;
    *(int *)(fe_palette + PAL_COUNT_OFF) = 1;
    *(const char **)(fe_new_sedef + SEDEF_NAME_OFF) = "mods/abcdefgh/placed";
    g_source = fe_source;
    /* The background publication finishes during an older native palette build. */
    sh_modserve_palette_before_build(NULL);
    snprintf(mod, sizeof mod, "%s\\pack", root);
    mt_write(mod, "mod.json", "{\"name\":\"Test\",\"snapmap-plus\":{\"format\":2,\"salt\":\"abcdefgh\"}}");
    mt_write(mod, "entities\\placed.decl", "{ edit = { } }");
    mt_write(mod, "decls\\snapeditorentitydef\\placed.decl", "{ edit = { entityDef = \"entities/placed\"; } }");
    CHECK(sh_mb_build(mod, NULL, NULL, &bundle) && sh_mb_write(&bundle, mod, &why));
    CHECK(sh_modserve_index_build(root) == 1);
    sh_modserve_palette_after_build(fe_palette);
    CHECK(me_palette_pending() && !pal_has(NULL, "mods/abcdefgh/placed"));
    CHECK(sh_modserve_refresh_owed());
    fe_posted = CreateEventW(NULL, FALSE, FALSE, NULL);
    fe_dispatch = fe_post_main;
    CHECK(sh_modserve_boot_finished(0) == 0);
    CHECK(WaitForSingleObject(fe_posted, 3000) == WAIT_OBJECT_0 && fe_posted_call);
    CHECK(fe_rebuilds == previous);
    fe_holding = 1;
    if (fe_posted_call) CHECK(fe_posted_call(NULL) == 0 && fe_rebuilds == previous);
    fe_holding = 0;
    if (fe_posted_call) CHECK(fe_posted_call(NULL) == 1);
    CHECK(fe_rebuilds == previous + 1 && pal_has(NULL, "mods/abcdefgh/placed") && !me_palette_pending());
    /* An unchanged publication and the next editor entry require no second rebuild. */
    CHECK(sh_modserve_index_build(root) == 1 && !me_palette_pending());
    CHECK(me_refresh_main(NULL) == 1 && fe_rebuilds == previous + 1);
    fe_dispatch = NULL;
    CloseHandle(fe_posted);
    fe_has_palette = fe_native_palette_callbacks = 0;
    sh_mb_free(&bundle);
    free(why);
    mt_remove_tree(root);
}

static void test_reparse_of_palette_referenced_entitydef_rebuilds_palette(void)
{
    char root[MAX_PATH], mod[MAX_PATH], *why = NULL;
    sh_mb_bundle b1, b2;
    sh_modserve_refresh r;
    fe_res *ent;
    int previous;
    unsigned char *bytes = NULL;
    size_t len = 0;
    fe_reset();
    CHECK(mt_temp_dir("palentdef", root, sizeof root));
    g_source = fe_source;
    g_render_system = &fe_render_slot;
    snprintf(mod, sizeof mod, "%s\\pack", root);
    mt_write(mod, "mod.json", "{\"name\":\"Test\",\"snapmap-plus\":{\"format\":2,\"salt\":\"abcdefgh\"}}");
    mt_write(mod, "entities\\placed.decl", "{ edit = { hideRenderModel = true; } }");
    mt_write(mod, "decls\\snapeditorentitydef\\placed.decl", "{ edit = { entityDef = \"entities/placed\"; } }");
    CHECK(sh_mb_build(mod, NULL, NULL, &b1) && sh_mb_write(&b1, mod, &why));
    CHECK(sh_modserve_index_build(root) == 1);

    ent = fe_add("mods/abcdefgh/placed", 4, 0);
    CHECK(sh_modserve_open("generated/decls/entitydef/mods/abcdefgh/placed.decl", &bytes, &len) == 1);
    if (bytes) HeapFree(GetProcessHeap(), 0, bytes);

    fe_has_palette = 1;
    fe_native_palette_callbacks = 0;
    *(void **)(fe_palette + PAL_ENTRIES_OFF) = fe_palette_rows;
    *(int *)(fe_palette + PAL_COUNT_OFF) = 2;
    *(void **)(fe_palette_rows + PAL_STRIDE) = fe_new_sedef;
    *(const char **)(fe_new_sedef + SEDEF_NAME_OFF) = "mods/abcdefgh/placed";
    *(void **)(fe_new_sedef + SEDEF_ENTITYDEF_OFF) = ent;
    /* Append only when every intervening change is accounted for. */
    sh_modserve_diff rows = { .added_rows = 20 };
    InterlockedExchange(&g_palette_revision, sh_modserve_row_revision() - 2);
    CHECK(!me_can_extend(&rows));
    InterlockedExchange(&g_palette_revision, sh_modserve_row_revision() - 1);
    CHECK(me_can_extend(&rows));
    rows.changed_rows = 1;
    CHECK(!me_can_extend(&rows));
    rows.changed_rows = 0;
    rows.gone_rows = 1;
    CHECK(!me_can_extend(&rows));
    InterlockedExchange(&g_palette_revision, sh_modserve_row_revision());
    InterlockedExchange(&g_palette_wanted, 0);
    InterlockedExchange(&g_palette_reparse_dirty, 0);
    InterlockedExchange(&g_editor_pass_done, 1);

    /* Change ONLY entities\placed.decl (the snapEditorEntityDef row itself is untouched, so d.changed_rows == 0). */
    mt_write(mod, "entities\\placed.decl", "{ edit = { hideRenderModel = false; } }");
    free(why);
    why = NULL;
    CHECK(sh_mb_build(mod, NULL, NULL, &b2) && sh_mb_write(&b2, mod, &why));
    CHECK(sh_modserve_index_rescan() == 1);

    previous = fe_rebuilds;
    memset(&r, 0, sizeof r);
    CHECK(sh_modserve_refresh_owed());
    g_resource_tracking = 0;
    CHECK(sh_modserve_refresh_after_rescan(&r) == 1);
    CHECK(me_tracks_content() && me_tracks_loads());
    CHECK(ent->loads == 1 && r.reparsed == 1 && r.palette == 1 && fe_rebuilds == previous + 1);
    CHECK(!me_palette_pending());
    /* A previous diff is retained on a no-op, but all live marks are settled. */
    CHECK(!sh_modserve_refresh_owed());
    /* A rebuild mark alone must drain, without probing direct actors again
     * for the already-applied entityDef edit above. */
    int checks = fe_actor_checks;
    InterlockedExchange(&g_palette_wanted, 1);
    CHECK(sh_modserve_refresh_owed() && sh_modserve_refresh_deferred(&r) == 1);
    CHECK(r.palette == 1 && fe_rebuilds == previous + 2 && fe_actor_checks == checks && ent->loads == 1);
    InterlockedExchange(&g_palette_wanted, 0);
    InterlockedExchange(&g_refresh_listing, 1);
    CHECK(sh_modserve_refresh_owed());
    InterlockedExchange(&g_refresh_listing, 0);

    *(void **)(fe_new_sedef + SEDEF_ENTITYDEF_OFF) = NULL;
    fe_has_palette = 0;
    sh_mb_free(&b1);
    sh_mb_free(&b2);
    free(why);
    mt_remove_tree(root);
}

static DWORD WINAPI check_foreign_model_scope(LPVOID unused)
{
    (void)unused;
    return (DWORD)me_model_permits("demo.md6", g_model_check_returns[0]);
}

static void test_model_scope(void)
{
    DWORD result = 1;
    g_model_check_returns[0] = (void *)1;
    g_model_check_returns[1] = (void *)2;
    t_model_name = "demo.md6";
    t_model_check = 0;
    HANDLE worker = CreateThread(NULL, 0, check_foreign_model_scope, NULL, 0, NULL);
    CHECK(worker != NULL);
    if (worker) {
        CHECK(WaitForSingleObject(worker, 5000) == WAIT_OBJECT_0);
        CHECK(GetExitCodeThread(worker, &result) && result == 0);
        CloseHandle(worker);
    }
    CHECK(!me_model_permits("demo.md6.child", (void *)1));
    CHECK(!me_model_permits("demo.md6", (void *)2));
    CHECK(me_model_permits("demo.md6", (void *)1));
    CHECK(!me_model_permits("demo.md6", (void *)1));
    CHECK(me_model_permits("demo.md6", (void *)2));
    CHECK(!me_model_permits("demo.md6", (void *)1));
}

int main(void)
{
    fe_reset();
    string_requests = string_drains = 0;
    const char *decl = "generated/decls/entitydef/mods/test/actor.decl";
    g_main_id = 0;
    me_boot_serve(decl, NULL, NULL, NULL, 0, 0, 0);
    g_main_id = GetCurrentThreadId();
    me_boot_serve("generated/images/foo", NULL, NULL, NULL, 0, 0, 0);
    CHECK(!string_requests && !string_drains);
    me_boot_serve(decl, NULL, NULL, NULL, 0, 0, 0);
    me_boot_serve(decl, NULL, NULL, NULL, 0, 0, 0);
    CHECK(string_requests == 1 && string_drains == 2);
    test_reloaded_weapon_family();
    test_model_scope();
    fe_reset();
    vt_sync_requests = 0;
    (void)sh_modserve_scope_apply("map exit");
    CHECK(audio_scope_checks == 1 && vt_sync_requests == 1);
    CHECK(modserve_activate_bundles(NULL, 0) == 0 && vt_sync_requests == 2);
    /* Static model matching in me_held_find_request (#107 #6). */
    {
        me_held items[1];
        me_held_set hs;
        memset(items, 0, sizeof items);
        items[0].type = "model";
        items[0].cls = "idStaticModel";
        items[0].name = "art/props/box.lwo";
        items[0].obj = (void *)0x1234;
        hs.v = items; hs.n = 1; hs.cap = 1; hs.lists = 1; hs.ok = 1;
        CHECK(me_held_find_request(&hs, "model", "generated/model/art/props/box.bmodel",
                                   "generated/model/art/props/box.bmodel") == &items[0]);
    }
    test_raw_names_grow();
    test_raw_refresh_waits_for_renderer();
    test_resource_tracking_startup();
    test_op_load_levels();
    test_editor_closure_load();
    test_keep_parsed_targets();
    test_reparse_drops_type_info();
    test_refresh_looks_up_only_held_decls();
    test_loaded_skeleton_generation();
    test_palette_repairs_early_default_without_mods();
    test_keep_ref_map_heap();
    test_held_model_kept();
    test_refresh_module();
    test_placement_lifetimes();
    test_static_model_kind();
    test_prefab_adds_a_row_to_the_open_palette();
    test_play_entry_activates_an_unactivated_listing();
    test_cold_boot_defers_weapon_inspector_until_editor_rows();
    test_boot_refreshes_an_existing_palette();
    test_reparse_of_palette_referenced_entitydef_rebuilds_palette();
    if (g_failed) {
        fprintf(stderr, "modserve_engine_test: %d check(s) failed\n--- log ---\n%s", g_failed, g_log);
        return 1;
    }
    printf("modserve_engine_test: all checks passed\n");
    return 0;
}
