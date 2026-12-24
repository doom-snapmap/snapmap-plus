/* Exercise production queue ownership and dispatch against a controlled engine. */
#define SH_APPLY_ENGINE_TESTING
#define AE_MARSHAL_WAIT_MS 30
#define AE_MARSHAL_GRACE_MS 30
#include <assert.h>
#include "../src/backend/apply_engine.c"
void sh_editor_toast(const char *title, const char *text) { (void)title; (void)text; }

/* The published-map gates poll from the same frame; tested in modpublished_test. */
void sh_modpublished_poll(void) {}
void sh_modpublish_poll(void) {}
/* The Workshop's swap and notices poll from the same frame; tested in modworkshop_test. */
int sh_ws_poll(void) { return 0; }
char *sh_ws_take_notices(void) { return NULL; }
void sh_modpublished_notice(const char *text) { (void)text; }
int sh_modscope_game_busy(void) { return 0; }
void sh_modlobby_poll(void) {}
static int shared_session;
int sh_script_dev_locked(void) { return shared_session; }
void sh_script_game_cvar_recover_poll(void) {}
void sh_rawmap_poll_main(void) {}
void sh_modscope_prefab_finished(void) {}
int sh_modscope_poll_due(void) { return 0; }
int sh_modscope_poll_main(void *context) { (void)context; return 0; }

static int map_context = 41;
int sh_editor_frame_map_context(void) { return map_context; }

static DWORD engine_id;
static HANDLE start_event, entered_event, release_event;
static volatile LONG executions;
static int append_fails, delay_execution;
static HANDLE registration_entered, registration_release;
static int registration_fails;
static int maintenance_allowed, maintenance_step;
static int nav_test_allowed, nav_ready, nav_prepare_calls, nav_rooms, nav_queued;

static void snapshot_dimensions_follow_array_order(void)
{
    static sh_nav_map out;
    ae_nav_visit_ctx visit;
    unsigned char snapshot[0x30] = {0}, entities[2 * AE_SNAPSHOT_ENTITY_SIZE] = {0};
    unsigned char str[IDSTR_SIZE] = {0};
    const char *decls[] = {
        "edit={clipModelInfo={type=\"CLIPMODEL_BOX\";size={x=73;y=157;z=91;}}}",
        "edit={clipModelInfo={type=\"CLIPMODEL_BOX\";size={x=83;y=167;z=101;}}}"
    };
    static const char json[] =
        "{\"instances\":[{\"moduleName\":\"maps/modules/test/room.decl\"}],"
        "\"entities\":["
        "{\"uniqueId\":11,\"entityDef\":{\"inherit\":\"snapmaps/volume/blocking\",\"state\":{\"edit\":{\"flags\":{\"noFlood\":true},\"blockDemons\":true}}}},"
        "{\"uniqueId\":11,\"entityDef\":{\"inherit\":\"snapmaps/volume/blocking\",\"state\":{\"edit\":{\"flags\":{\"noFlood\":true},\"blockDemons\":true}}}}],"
        "\"instanceEntities\":{\"keyValues\":[0,1,1],\"values\":[11]}}";
    int i;
    *(void **)(snapshot + AE_SNAPSHOT_ENTITIES_OFF) = entities;
    *(uint32_t *)(snapshot + AE_SNAPSHOT_COUNT_OFF) = 2;
    *(const char **)(str + IDSTR_DATA_OFF) = json;
    *(uint32_t *)(str + IDSTR_LEN_OFF) = sizeof json - 1;
    for(i=0;i<2;i++) {
        unsigned char *resolved = entities + i * AE_SNAPSHOT_ENTITY_SIZE + AE_DECL_RESOLVED_OFF;
        *(const char **)(resolved + IDSTR_DATA_OFF) = decls[i];
        *(uint32_t *)(resolved + IDSTR_LEN_OFF) = (uint32_t)strlen(decls[i]);
    }
    memset(&visit, 0, sizeof visit); visit.out = &out;
    assert(ae_nav_snapshot_visit(snapshot,str,&visit));
    assert(!out.invalid_geometry && out.ids_unusable && out.region_count == 2);
    assert(out.regions[0].depth == 91 && out.regions[1].depth == 101);
    assert(out.regions[0].c[0][0] == -36.5f && out.regions[1].c[0][0] == -41.5f);
    assert(!memcmp(json,*(const char **)(str+IDSTR_DATA_OFF),sizeof json));
    *(uint32_t *)(snapshot + AE_SNAPSHOT_COUNT_OFF) = 1;
    /* The entity cannot be measured, which refuses the read without calling the
     * geometry itself unusable. */
    assert(ae_nav_snapshot_visit(snapshot,str,&visit) && out.unmeasured);
    assert(visit.box.inherited == 0);
    /* During a conversion there is no later read: the unresolved box takes
     * the 16 x 128 x 64 its entityDef gives it, the resolved one keeps its own. */
    visit.box.converting = 1;
    assert(ae_nav_snapshot_visit(snapshot,str,&visit) && !out.unmeasured);
    assert(out.region_count == 2 && visit.box.inherited == 1);
    assert(out.regions[0].depth == 91 && out.regions[1].depth == 64);
    assert(out.regions[1].c[0][0] == -8.0f);
}
static char callback_log[1024];
void backend_log(const char *text)
{
    if (strstr(text, "main-thread callback")) strncpy_s(callback_log, sizeof callback_log, text, _TRUNCATE);
}
sh_iface *sh_ui_get_iface(void) { return NULL; }

static int execute(int kind, int id, const char *text)
{
    (void)kind; (void)id;
    assert(GetCurrentThreadId() == engine_id);
    assert(strcmp(text, "original") == 0);
    InterlockedIncrement(&executions);
    if (delay_execution) {
        SetEvent(entered_event);
        assert(WaitForSingleObject(release_event, 3000) == WAIT_OBJECT_0);
    }
    return 1;
}

static void append_command(void *sys, const char *text)
{
    (void)sys; (void)text;
    if (append_fails) RaiseException(0xe0000001, 0, 0, NULL);
    if (start_event) {
        /* Start the short timeout only after the worker reaches the state under
         * test. A queued request with no worker is exercised separately. */
        HANDLE progress = delay_execution ? entered_event : g_sync_ev;
        SetEvent(start_event);
        assert(WaitForSingleObject(progress, 3000) == WAIT_OBJECT_0);
    }
}

static DWORD WINAPI drain(LPVOID unused)
{
    (void)unused;
    assert(WaitForSingleObject(start_event, 3000) == WAIT_OBJECT_0);
    ae_clone_bss_apply_cmd();
    return 0;
}

static void register_command(void *sys, const char *name, void *cb, void *arg,
                             const char *help, unsigned flags)
{
    (void)sys; (void)name; (void)cb; (void)arg; (void)help; (void)flags;
    if (registration_fails) RaiseException(0xe0000001, 0, 0, NULL);
    if (registration_entered) {
        SetEvent(registration_entered);
        assert(WaitForSingleObject(registration_release, 3000) == WAIT_OBJECT_0);
    }
}

static DWORD WINAPI register_first(LPVOID unused)
{
    (void)unused;
    return (DWORD)ae_ensure_command();
}

static DWORD WINAPI poll_from_worker(LPVOID unused)
{
    (void)unused;
    assert(GetCurrentThreadId() != engine_id);
    sh_apply_prefab_poll_play();
    return 0;
}

static void test_maintenance_thread(void)
{
    int load_state = LOAD_STATE_RUNNING;
    HANDLE worker;
    assert(!g_doom_base && !g_cmdsys);
    g_load_state_at = (const uint8_t *)&load_state;
    g_main_thread_at = NULL;
    sh_apply_prefab_poll_play();
    g_main_thread_at = (const uint8_t *)(uintptr_t)1;
    sh_apply_prefab_poll_play();
    g_main_thread_at = (const uint8_t *)&engine_id;
    engine_id = 0;
    sh_apply_prefab_poll_play();
    engine_id = GetCurrentThreadId() + 1;
    sh_apply_prefab_poll_play();
    assert(maintenance_step == 0);

    engine_id = GetCurrentThreadId();
    worker = CreateThread(NULL, 0, poll_from_worker, NULL, 0, NULL);
    assert(worker && WaitForSingleObject(worker, 3000) == WAIT_OBJECT_0);
    CloseHandle(worker);
    assert(maintenance_step == 0);

    /* On the engine thread the poll runs only the navigation refresh. Null host/command pointers prevent native
     * writes. */
    maintenance_allowed = 1;
    for (int i = 0; i < 2; i++) {
        maintenance_step = 0;
        sh_apply_prefab_poll_play();
        assert(maintenance_step == 0);
        assert(!g_nav_refresh_queued && !g_nav_refresh_registered);
        assert(g_last_load_state == -1);
    }
    maintenance_allowed = 0;
    g_load_state_at = NULL;
}

static void nav_append(void *sys, const char *text)
{ (void)sys; assert(!strcmp(text,"sh_nav_refresh_internal\n")); nav_queued++; }
static void nav_register(void *sys, const char *name, void *cb, void *arg,
                         const char *help, unsigned flags)
{ (void)sys; (void)cb; (void)arg; (void)help; (void)flags; assert(!strcmp(name,"sh_nav_refresh_internal")); }

static void test_start_menu_update_lifecycle(void)
{
    unsigned char *editor = calloc(1, ED_ENTITY_MODE_OFF + 16), map[0x400] = {0};
    int load_state = LOAD_STATE_RUNNING;
    const uint8_t *previous = g_editor;
    assert(editor);
    nav_test_allowed = 1;
    g_editor = editor; g_load_state_at = (const uint8_t *)&load_state;
    *(void **)(editor + ED_MAP_OBJ_OFF) = map;
    *(int *)(editor + ED_ENTITY_MODE_OFF) = 11;
    *(int *)(editor + ED_MODE_STATE_OFF) = 7; /* stale drag state must not block Start */
    g_nav_map_obj = map; g_nav_have_hash = 1;
    g_cmdsys = editor; g_buffer_cmd = nav_append; g_add_command = nav_register;
    sh_apply_engine_nav_request_update();
    ae_nav_refresh_poll();
    assert(nav_queued == 1 && !nav_prepare_calls && (sh_apply_engine_nav_view_state() & 2));
    /* The command has read the snapshot while the worker is still running. */
    g_nav_update_requested = 0; g_nav_update_status = SH_NAV_UPDATE_BUILDING;
    ae_nav_refresh_poll();
    assert(nav_prepare_calls == 1 && sh_apply_engine_nav_update_status() == SH_NAV_UPDATE_BUILDING);
    nav_ready = 1; ae_nav_refresh_poll();
    assert(nav_prepare_calls == 2 && sh_apply_engine_nav_update_status() == SH_NAV_UPDATE_READY);
    assert(!(sh_apply_engine_nav_view_state() & 2));
    /* A room that keeps its shipped navigation is a finished update that
     * names it, not a failed one. */
    g_nav_update_status = SH_NAV_UPDATE_BUILDING; nav_rooms = 1;
    ae_nav_refresh_poll();
    assert(sh_apply_engine_nav_update_status() == SH_NAV_UPDATE_READY);
    assert(!(sh_apply_engine_nav_view_state() & 4));
    /* A map the read refused is the failure. */
    g_nav_update_status = SH_NAV_UPDATE_BUILDING; nav_ready = -1;
    ae_nav_refresh_poll();
    assert(sh_apply_engine_nav_update_status() == SH_NAV_UPDATE_FAILED);
    assert(sh_apply_engine_nav_view_state() & 4);
    nav_ready = 1;
    g_nav_update_status = SH_NAV_UPDATE_BUILDING;
    *(void **)(editor + ED_MAP_OBJ_OFF) = NULL; ae_nav_refresh_poll();
    assert(sh_apply_engine_nav_update_status() == SH_NAV_UPDATE_FAILED);
    free(editor); g_editor = previous; g_load_state_at = NULL;
    g_cmdsys = NULL; g_buffer_cmd = NULL; g_add_command = NULL;
    g_nav_map_obj = NULL; g_nav_have_hash = 0; g_nav_stale = 0;
    g_nav_refresh_queued = 0; g_nav_refresh_registered = 0; g_nav_update_status = 0;
    nav_test_allowed = 0;
}

/* isNetworkStatic: an entity edit mirrors the property into the counted byte
 * (holder +0x320) and refuses to turn Static off over the editor limits. The
 * engine calls are fakes; the text round trip is a pointer hand-off. */
static int ns_allowed, ns_budget_calls, ns_tight, ns_budget_writes;
static uint8_t *ns_holder;
static const char *ns_lexed;
static char ns_committed[512];
static void *ns_reflect_vtbl[0x20];
static void *ns_declmgr = ns_reflect_vtbl;

static void *ns_reflect(void *self) { (void)self; return ns_reflect_vtbl; }
static void ns_def_ctor(void *self) { (void)self; }
static void ns_def_dtor(void *self) { (void)self; }
static void ns_node_ctor(void *self, int kind) { (void)self; (void)kind; }
static void ns_node_dtor(void *self) { (void)self; }
static void ns_lex_ctor(void *self) { (void)self; }
static void *ns_idstr_ctor(void *self, const char *text)
{
    *(const char **)((uint8_t *)self + IDSTR_DATA_OFF) = text;
    *(int *)((uint8_t *)self + IDSTR_LEN_OFF) = (int)strlen(text);
    return self;
}
static void ns_idstr_dtor(void *self) { (void)self; }
static void ns_idstr_assign(void *dst, const char *text) { (void)dst; (void)text; assert(0); }
static char ns_lexer(void *lexer, void *src, void *node, int one)
{
    (void)lexer; (void)node; (void)one;
    ns_lexed = *(const char **)((uint8_t *)src + IDSTR_DATA_OFF);
    return 1;
}
static char ns_deser(void *reflect, const char *type, void *dst, void *node, void *arg5, void *unused)
{
    (void)reflect; (void)node; (void)arg5; (void)unused;
    assert(!strcmp(type, "idSnapEntity"));
    *(const char **)((uint8_t *)dst + TDEF_SOURCE_OFF) = ns_lexed;
    *(const char **)((uint8_t *)dst + TDEF_CLASS_OFF) = "";
    *(const char **)((uint8_t *)dst + TDEF_INHERIT_OFF) = "";
    return 1;
}
static void ns_rebuild(void *defsub, const char *src, int rebuild)
{
    (void)defsub; (void)rebuild;
    strcpy_s(ns_committed, sizeof ns_committed, src);
}
static void ns_clone(void *base, void *tmp, int one)
{ (void)tmp; (void)one; assert((uint8_t *)base == ns_holder + ENT_VALID_OFF); }
static char ns_ser(void *reflect, const char *type, void *src, void *tree, void *arg5, void *unused)
{ (void)reflect; (void)type; (void)src; (void)tree; (void)arg5; (void)unused; return 1; }
static void ns_render(void *tree, void *out)
{ (void)tree; ns_idstr_ctor(out, ns_committed); }
/* Network usage 30 against a limit of 31: the entity's 1 reaches it. */
static void ns_budget(void *editor)
{
    uint8_t *ed = (uint8_t *)editor;
    ns_budget_calls++;
    if (!ns_budget_writes) return;              /* snapEdit_skipLimits: nothing written */
    ed[ED_LIMITS_REACHED_OFF] = (uint8_t)(ns_tight && ns_holder[ENT_NET_STATIC_OFF] == 0);
}

static void test_network_static_edit(void)
{
    static const char off_json[] = "{\"entityDef\":{\"state\":{\"edit\":{\"isNetworkStatic\":false}}}}";
    static const char on_json[]  = "{\"entityDef\":{\"state\":{\"edit\":{\"isNetworkStatic\": true}}}}";
    static const char none_json[] = "{\"entityDef\":{\"state\":{\"edit\":{\"displayName\":\"box\"}}}}";
    uint8_t *editor = calloc(1, ED_LIMITS_REACHED_OFF + 16);
    uint8_t map[0x700] = {0}, sedef[0x400] = {0}, defsub[0x100] = {0};
    void *array[2] = {0};
    const uint8_t *previous = g_editor;
    assert(editor);

    /* The text scan. */
    assert(ae_text_network_static(off_json) == 0);
    assert(ae_text_network_static(on_json) == 1);
    assert(ae_text_network_static(none_json) == -1);
    assert(ae_text_network_static("edit = { isNetworkStatic = 1; }") == 1);
    assert(ae_text_network_static("edit = { isNetworkStatic = false; }") == 0);
    assert(ae_text_network_static("{\"isNetworkStatic\":\"true\"}") == -1);
    assert(ae_text_network_static("{\"isNetworkStaticX\":true}") == -1);
    assert(ae_text_network_static("{\"notisNetworkStatic\":true}") == -1);
    assert(ae_text_network_static("{\"isNetworkStatic\":true,\"a\":{\"isNetworkStatic\":false}}") == -1);
    assert(ae_text_network_static("{\"isNetworkStatic\":true,\"a\":{\"isNetworkStatic\":true}}") == 1);
    assert(ae_text_network_static("{\"isNetworkStatic\":truest}") == -1);
    assert(ae_text_network_static(NULL) == -1);

    /* A synthetic entity: holder refcount 1, entry +0 the sedef, holder +0x158 the defsub. */
    ns_holder = calloc(1, 0x6f8);
    assert(ns_holder);
    *(int *)ns_holder = 1;
    *(void **)(ns_holder + ENT_VALID_OFF + ENTRY_SEDEF_OFF) = sedef;
    *(void **)(ns_holder + ENT_DEFSUB_OFF) = defsub;
    *(int *)(sedef + SEDEF_NET_STATIC_PATH_NUM) = 1;
    array[1] = ns_holder;
    *(void **)(map + ARR_ENT_ARRAY_OFF) = array;
    *(uint32_t *)(map + ARR_ENT_COUNT_OFF) = 2;
    *(void **)(editor + ED_MAP_OBJ_OFF) = map;
    g_editor = editor;
    ns_reflect_vtbl[VSLOT_REFLECT_ACCESSOR / sizeof(void *)] = (void *)ns_reflect;
    ns_declmgr = ns_reflect_vtbl;
    ns_allowed = 1;
    g_def_ctor = ns_def_ctor; g_def_dtor = ns_def_dtor;
    g_node_ctor = ns_node_ctor; g_node_dtor = ns_node_dtor; g_lex_ctor = ns_lex_ctor;
    g_idstr_ctor = ns_idstr_ctor; g_idstr_dtor = ns_idstr_dtor; g_idstr_assign = ns_idstr_assign;
    g_lexer = ns_lexer; g_deser = ns_deser; g_decl_rebuild = ns_rebuild;
    g_entity_clone = ns_clone; g_ser = ns_ser; g_render = ns_render;
    g_budget_update = ns_budget; ns_budget_writes = 1;
    assert(ae_entity_static_supported(ns_holder));

    /* false clears the byte; the guard recomputes once and allows it. */
    ns_holder[ENT_NET_STATIC_OFF] = 1;
    strcpy_s(ns_committed, sizeof ns_committed, "previous");
    assert(ae_apply_one(1, off_json) == 1);
    assert(ns_holder[ENT_NET_STATIC_OFF] == 0 && ns_budget_calls == 1);
    assert(!strcmp(ns_committed, off_json));
    /* true sets it without a recompute; it only lowers usage. */
    assert(ae_apply_one(1, on_json) == 1);
    assert(ns_holder[ENT_NET_STATIC_OFF] == 1 && ns_budget_calls == 1);
    /* Text without the property leaves the byte alone either way. */
    assert(ae_apply_one(1, none_json) == 1 && ns_holder[ENT_NET_STATIC_OFF] == 1);
    ns_holder[ENT_NET_STATIC_OFF] = 0;
    assert(ae_apply_one(1, none_json) == 1 && ns_holder[ENT_NET_STATIC_OFF] == 0);
    /* Already off: no transition, no recompute, even at the limit. */
    ns_tight = 1;
    assert(ae_apply_one(1, off_json) == 1 && ns_holder[ENT_NET_STATIC_OFF] == 0 && ns_budget_calls == 1);

    /* Over the limit: the byte and the text go back and the apply reports 0. */
    ns_holder[ENT_NET_STATIC_OFF] = 1;
    strcpy_s(ns_committed, sizeof ns_committed, "{\"entityDef\":{\"state\":{\"edit\":{}}}}");
    assert(ae_apply_one(1, off_json) == 0);
    assert(ns_holder[ENT_NET_STATIC_OFF] == 1);
    assert(!strcmp(ns_committed, "{\"entityDef\":{\"state\":{\"edit\":{}}}}"));
    assert(ns_budget_calls == 3 && editor[ED_LIMITS_REACHED_OFF] == 0);

    /* snapEdit_skipLimits: the recompute writes nothing, a stale reached byte
     * is cleared, and the edit applies as the engine's gates would allow. */
    ns_budget_writes = 0;
    editor[ED_LIMITS_REACHED_OFF] = 1;
    assert(ae_apply_one(1, off_json) == 1 && ns_holder[ENT_NET_STATIC_OFF] == 0);
    assert(editor[ED_LIMITS_REACHED_OFF] == 0);
    ns_budget_writes = 1;

    /* Without the budget function the edit applies unguarded. */
    g_budget_update = NULL;
    ns_holder[ENT_NET_STATIC_OFF] = 1;
    assert(ae_apply_one(1, off_json) == 1 && ns_holder[ENT_NET_STATIC_OFF] == 0);
    g_budget_update = ns_budget;

    /* A sedef with an empty networkStaticPath: the engine never reads the
     * property, so neither does the apply. */
    *(int *)(sedef + SEDEF_NET_STATIC_PATH_NUM) = 0;
    assert(!ae_entity_static_supported(ns_holder));
    ns_holder[ENT_NET_STATIC_OFF] = 0;
    assert(ae_apply_one(1, on_json) == 1 && ns_holder[ENT_NET_STATIC_OFF] == 0);

    /* The byte helper alone. */
    *(int *)(sedef + SEDEF_NET_STATIC_PATH_NUM) = 1;
    ns_tight = 0;
    ns_holder[ENT_NET_STATIC_OFF] = 1;
    assert(ae_static_after_commit(ns_holder, editor, -1, 1, 1) == AE_STATIC_UNCHANGED);
    assert(ae_static_after_commit(ns_holder, editor, 1, 1, 1) == AE_STATIC_UNCHANGED);
    assert(ae_static_after_commit(ns_holder, editor, 0, 1, 1) == AE_STATIC_WRITTEN && ns_holder[ENT_NET_STATIC_OFF] == 0);
    ns_tight = 1;
    ns_holder[ENT_NET_STATIC_OFF] = 1;
    assert(ae_static_after_commit(ns_holder, editor, 0, 1, 1) == AE_STATIC_REFUSED && ns_holder[ENT_NET_STATIC_OFF] == 1);
    assert(ae_static_after_commit(ns_holder, editor, 0, 1, 0) == AE_STATIC_WRITTEN && ns_holder[ENT_NET_STATIC_OFF] == 0);

    g_def_ctor = NULL; g_def_dtor = NULL; g_node_ctor = NULL; g_node_dtor = NULL; g_lex_ctor = NULL;
    g_idstr_ctor = NULL; g_idstr_dtor = NULL; g_idstr_assign = NULL;
    g_lexer = NULL; g_deser = NULL; g_decl_rebuild = NULL;
    g_entity_clone = NULL; g_ser = NULL; g_render = NULL; g_budget_update = NULL;
    ns_allowed = 0; ns_tight = 0;
    g_editor = previous;
    free(ns_holder); ns_holder = NULL;
    free(editor);
}

/* GridEntityBounds detour against a controlled entity: which records keep the engine's box. */
typedef struct eb_model { unsigned char head[AE_MODEL_BOUNDS_OFF]; float bounds[6]; } eb_model;
static struct { const char *name; eb_model model; } eb_models[8];
static int eb_model_count, eb_assigns;
static float eb_native_box[6];

static void *eb_find(void *mgr, const char *name, int flags)
{
    int i;
    (void)mgr; (void)flags;
    for (i = 0; i < eb_model_count; i++) if (!_stricmp(name, eb_models[i].name)) return &eb_models[i].model;
    return NULL;
}

static void eb_add_model(const char *name, float x0, float y0, float z0, float x1, float y1, float z1)
{
    const float b[6] = { x0, y0, z0, x1, y1, z1 };
    eb_models[eb_model_count].name = name;
    memcpy(eb_models[eb_model_count].model.bounds, b, sizeof b);
    eb_model_count++;
}

static void eb_native(void *se, void *tree)
{
    (void)tree;
    memcpy((uint8_t *)se + BODY_BOUNDS_OFF, eb_native_box, sizeof eb_native_box);
}

static void eb_assign(void *idstr, const char *text)
{
    /* se+0x1a0 is the idStr; its length and data sit at +8 and +0x10 (se+0x1a8, se+0x1b0). */
    *(int *)((uint8_t *)idstr + (AE_SE_MODEL_LEN_OFF - AE_SE_MODEL_OFF)) = (int)strlen(text);
    *(const char **)((uint8_t *)idstr + (AE_SE_MODEL_PTR_OFF - AE_SE_MODEL_OFF)) = text;
    eb_assigns++;
}

typedef struct eb_case {
    float row_size[3];          /* renderInfo.size */
    int   row_model;            /* the row names a renderModelName */
    float model_scale[3], world_offset[3];
    float clip_size[3];
    int   collision;
    float scale[3];
    const char *own, *resolved; /* declaration text: the entity's own, and the resolved one */
    const char *drawn;          /* the model the engine chose to draw */
    float native_box[6];
} eb_case;

/* Runs the detour on the case; `box` receives se+0x2c4 and `drawn` the model left in se+0x1b0. */
static void eb_run(const eb_case *c, float box[6], const char **drawn)
{
    static unsigned char se[0x440], sedef[0x400], defsub[0x200];
    static int marker;
    memset(se, 0, sizeof se); memset(sedef, 0, sizeof sedef); memset(defsub, 0, sizeof defsub);
    *(void **)se = sedef;
    *(void **)(se + ENT_CLONE_DEFSUB_OFF) = defsub;
    *(const char **)(se + AE_SE_MODEL_PTR_OFF) = c->drawn;
    *(int *)(se + AE_SE_MODEL_LEN_OFF) = c->drawn ? (int)strlen(c->drawn) : 0;
    memcpy(se + AE_SE_SCALE_OFF, c->scale, sizeof c->scale);
    memcpy(se + AE_SE_CLIP_SIZE_OFF, c->clip_size, sizeof c->clip_size);
    if (c->collision) *(void **)(se + AE_SE_COLLISION_OFF) = &marker;
    memcpy(sedef + AE_SEDEF_ROW_SIZE_OFF, c->row_size, sizeof c->row_size);
    memcpy(sedef + AE_SEDEF_MODEL_SCALE_OFF, c->model_scale, sizeof c->model_scale);
    memcpy(sedef + AE_SEDEF_WORLD_OFF_OFF, c->world_offset, sizeof c->world_offset);
    *(int *)(sedef + AE_SEDEF_ROW_MODEL_LEN_OFF) = c->row_model ? 1 : 0;
    *(const char **)(defsub + AE_DEFSUB_OWN_PTR_OFF) = c->own;
    *(int *)(defsub + AE_DEFSUB_OWN_LEN_OFF) = (int)strlen(c->own);
    *(const char **)(defsub + AE_DEFSUB_TEXT_PTR_OFF) = c->resolved;
    *(int *)(defsub + AE_DEFSUB_TEXT_LEN_OFF) = (int)strlen(c->resolved);
    memcpy(eb_native_box, c->native_box, sizeof eb_native_box);
    ae_entity_bounds_detour(se, NULL);
    memcpy(box, se + BODY_BOUNDS_OFF, 6 * sizeof(float));
    *drawn = *(const char **)(se + AE_SE_MODEL_PTR_OFF);
}

static int eb_box_is(const float *b, float x0, float y0, float z0, float x1, float y1, float z1)
{
    const float w[6] = { x0, y0, z0, x1, y1, z1 };
    int i;
    for (i = 0; i < 6; i++) if (fabsf(b[i] - w[i]) > 0.01f) return 0;
    return 1;
}

static void test_entity_bounds_detour(void)
{
    static void *vtable[3] = { NULL, NULL, (void *)eb_find };
    static void *manager_object, *manager;
    static const char DOOR[] = "zion/objects/props_set/doors/snapdoors/vertical.md6";
    static const char HOTSPOT[] = "industrial/metal_panels_darkgrey.hotspot";
    static const char BOX[] = "models/mapobjects/snapmaps/box_trigger.lwo";
    static const char BARREL[] = "models/snapmaps/props/new/barrel01.lwo";
    static const char CRATE[] = "models/mods/crate.lwo", CARD[] = "models/sky/card.lwo";
    static const char DEMON[] = "md6/mods/demon.md6", FRAME[] = "models/snapmaps/door_frames/frame_01.lwo";
    float box[6];
    const char *drawn;

    manager_object = vtable;
    manager = &manager_object;
    g_render_model_mgr_slot = (void * const *)&manager;
    g_entity_bounds_tramp = eb_native;
    g_idstr_cstr_assign = eb_assign;
    eb_model_count = 0;
    eb_add_model(DOOR, -8, -64, 0, 8, 64, 128);
    eb_add_model(HOTSPOT, -0.5f, -0.5f, -0.5f, 0.5f, 0.5f, 0.5f);
    eb_add_model(BOX, -0.5f, -0.5f, 0, 0.5f, 0.5f, 1);
    eb_add_model(BARREL, -22, -22, 0, 22, 22, 54);
    eb_add_model(CRATE, -40, -30, 0, 40, 30, 20);
    eb_add_model(CARD, 30000, -8000, 2000, 30000, 8000, 9000);
    eb_add_model(DEMON, -30, -30, 0, 30, 30, 90);
    eb_add_model(FRAME, -16, -96, 0, 16, 96, 160);

    {   /* A Door Node: the row's hexagon box at z 96, never the door model on the floor under it. */
        eb_case c = { {32, 48, 48}, 0, {1, 1, 1}, {0, 0, 0}, {0, 0, 0}, 0, {1, 1, 1},
            "{ }", "{ edit = { renderModelInfo = { model = \"zion/objects/props_set/doors/snapdoors/vertical.md6\"; } } }",
            DOOR, {-16, -24, 96, 16, 24, 144} };
        eb_assigns = 0;
        eb_run(&c, box, &drawn);
        assert(eb_box_is(box, -16, -24, 96, 16, 24, 144) && drawn == DOOR && eb_assigns == 0);
    }
    {   /* A logic node: the row's box and the row's own gizmo. */
        eb_case c = { {6, 24, 24}, 1, {1, 1, 1}, {0, 0, 0}, {0, 0, 0}, 0, {1, 1, 1},
            "{ }", "{ edit = { } }", "models/snapmaps/logic/snapedit_logic_circle.lwo", {-3, -12, 0, 3, 12, 24} };
        eb_run(&c, box, &drawn);
        assert(eb_box_is(box, -3, -12, 0, 3, 12, 24));
    }
    {   /* A stock blocking volume. */
        eb_case c = { {0, 0, 0}, 0, {1, 1, 1}, {0, 0, 0}, {16, 128, 64}, 0, {16, 128, 64},
            "{ }", "{ edit = { renderModelInfo = { model = \"models/mapobjects/snapmaps/box_trigger.lwo\"; } } }",
            BOX, {-8, -64, 0, 8, 64, 64} };
        eb_run(&c, box, &drawn);
        assert(eb_box_is(box, -8, -64, 0, 8, 64, 64));
    }
    {   /* The volume with the hotspot model the stock inspector writes: drawn, and still its clip box. */
        static const char own[] = "{ edit = { renderModelInfo = { model = \"industrial/metal_panels_darkgrey.hotspot\"; "
                                  "scale = { x = 112; y = 112; z = 512; } } clipModelInfo = { size = { x = 112; y = 112; z = 512; } } } }";
        eb_case c = { {0, 0, 0}, 0, {1, 1, 1}, {0, 0, 0}, {112, 112, 512}, 0, {112, 112, 512},
            own, own, BOX, {-56, -56, 0, 56, 56, 512} };
        eb_assigns = 0;
        eb_run(&c, box, &drawn);
        assert(eb_box_is(box, -56, -56, 0, 56, 56, 512));
        assert(eb_assigns == 1 && !strcmp(drawn, HOTSPOT));
    }
    {   /* The volume with a custom .lwo. */
        static const char own[] = "{ edit = { renderModelInfo = { model = \"models/mods/crate.lwo\"; } } }";
        eb_case c = { {0, 0, 0}, 0, {1, 1, 1}, {0, 0, 0}, {64, 256, 128}, 0, {64, 256, 128},
            own, own, BOX, {-32, -128, 0, 32, 128, 128} };
        eb_run(&c, box, &drawn);
        assert(eb_box_is(box, -32, -128, 0, 32, 128, 128) && !strcmp(drawn, CRATE));
    }
    {   /* A model placed from Assets on the barrel carrier: the mesh, scaled as drawn. */
        static const char own[] = "{ edit = { renderModelInfo = { model = \"models/mods/crate.lwo\"; } } }";
        eb_case c = { {44.5426f, 44.5426f, 54.0973f}, 0, {1, 1, 1}, {0, 0, 0}, {0, 0, 0}, 1, {2, 2, 2},
            own, own, BARREL, {-22.27f, -22.27f, 0, 22.27f, 22.27f, 54.1f} };
        eb_run(&c, box, &drawn);
        assert(eb_box_is(box, -80, -60, 0, 80, 60, 40) && !strcmp(drawn, CRATE));
    }
    {   /* A sky card on the carrier: the box is on the card, far from the origin, one unit thick. */
        static const char own[] = "{ edit = { renderModelInfo = { model = \"models/sky/card.lwo\"; } } }";
        eb_case c = { {44.5426f, 44.5426f, 54.0973f}, 0, {1, 1, 1}, {0, 0, 0}, {0, 0, 0}, 0, {1, 1, 1},
            own, own, BARREL, {-22.27f, -22.27f, 0, 22.27f, 22.27f, 54.1f} };
        eb_run(&c, box, &drawn);
        assert(eb_box_is(box, 29999.5f, -8000, 2000, 30000.5f, 8000, 9000));
    }
    {   /* An actor placed directly: no authored box, so the model its row draws, at the row's scale. */
        eb_case c = { {0, 0, 0}, 1, {2, 2, 2}, {0, 0, 4}, {0, 0, 0}, 0, {1, 1, 1},
            "{ }", "{ edit = { renderModelInfo = { model = \"md6/mods/hidden.md6\"; } } }",
            DEMON, {-16, -16, 0, 16, 16, 16} };
        eb_assigns = 0;
        eb_run(&c, box, &drawn);
        assert(eb_box_is(box, -60, -60, 4, 60, 60, 184) && drawn == DEMON && eb_assigns == 0);
    }
    {   /* A prop placed directly through a row that names no model: the declaration's. */
        eb_case c = { {0, 0, 0}, 0, {1, 1, 1}, {0, 0, 0}, {0, 0, 0}, 0, {1, 1, 1},
            "{ }", "{ edit = { renderModelInfo = { model = \"models/mods/crate.lwo\"; } } }",
            CRATE, {-16, -16, 0, 16, 16, 16} };
        eb_run(&c, box, &drawn);
        assert(eb_box_is(box, -40, -30, 0, 40, 30, 20));
    }
    {   /* The same prop with an authored clip box keeps it. */
        eb_case c = { {0, 0, 0}, 0, {1, 1, 1}, {0, 0, 0}, {8, 8, 8}, 0, {1, 1, 1},
            "{ }", "{ edit = { renderModelInfo = { model = \"models/mods/crate.lwo\"; } } }",
            CRATE, {-4, -4, 0, 4, 4, 8} };
        eb_run(&c, box, &drawn);
        assert(eb_box_is(box, -4, -4, 0, 4, 4, 8));
    }
    {   /* A door cap: the box of the collision model the row loaded. */
        eb_case c = { {0, 0, 0}, 0, {1, 1, 1}, {0, 0, 0}, {0, 0, 0}, 1, {1, 1, 1},
            "{ }", "{ edit = { renderModelInfo = { model = \"models/snapmaps/door_frames/frame_01.lwo\"; } } }",
            FRAME, {-20, -100, 0, 20, 100, 170} };
        eb_run(&c, box, &drawn);
        assert(eb_box_is(box, -20, -100, 0, 20, 100, 170));
    }
    {   /* A model the engine does not hold, an _empty model and no model leave the engine's box. */
        eb_case c = { {44, 44, 54}, 0, {1, 1, 1}, {0, 0, 0}, {0, 0, 0}, 0, {1, 1, 1},
            "{ edit = { renderModelInfo = { model = \"models/mods/missing.lwo\"; } } }",
            "{ edit = { renderModelInfo = { model = \"models/mods/missing.lwo\"; } } }",
            BARREL, {-22, -22, 0, 22, 22, 54} };
        eb_run(&c, box, &drawn);
        assert(eb_box_is(box, -22, -22, 0, 22, 22, 54));
        c.own = c.resolved = "{ edit = { renderModelInfo = { model = \"_empty\"; } } }";
        eb_assigns = 0;
        eb_run(&c, box, &drawn);
        assert(eb_box_is(box, -22, -22, 0, 22, 22, 54) && eb_assigns == 0);
        memset(c.row_size, 0, sizeof c.row_size);
        c.own = "{ }"; c.resolved = "{ edit = { particleSystem = \"smoke\"; } }"; c.drawn = "smoke.prt";
        memcpy(c.native_box, (const float[6]){ -16, -16, 0, 16, 16, 16 }, sizeof c.native_box);
        eb_run(&c, box, &drawn);
        assert(eb_box_is(box, -16, -16, 0, 16, 16, 16));
    }
    g_render_model_mgr_slot = NULL; g_entity_bounds_tramp = NULL; g_idstr_cstr_assign = NULL;
}

/* The grab frame: an entity whose box is a model's is held level with its origin; every other entity keeps
 * the helper's frame. */
static float gf_native[12];
/* The object pick's detour: which entities are tested by the handle box for one pick, and that every model
 * box is back afterwards. The stand-in pick records the box each entity held while it ran. */
#define OP_ENTS 6
static unsigned char op_ent[OP_ENTS][ENT_VALID_OFF + 0x440], op_row[2][0x400];
static float op_seen[OP_ENTS][6];
static int op_calls;

static void *op_native(void *map, void *out, void *world, const float *start, const float *end,
                       float *point, float *normal)
{
    int i;
    (void)map; (void)world; (void)start; (void)end; (void)point; (void)normal;
    for (i = 0; i < OP_ENTS; i++) memcpy(op_seen[i], op_ent[i] + ENT_VALID_OFF + BODY_BOUNDS_OFF, sizeof op_seen[i]);
    op_calls++;
    return out;
}

/* Entity `i` on palette row `row`. `model_box`: its own declaration names a model, so its box is that model's;
 * otherwise it is a volume with a clip size, whose box is the engine's. */
static void op_place(int i, int row, float x, float y, float z, const float box[6], int model_box)
{
    static unsigned char defsub[OP_ENTS][0x200];
    static const char own[] = "{ edit = { renderModelInfo = { model = \"models/sky/dome.lwo\"; } } }";
    static const char plain[] = "{ }";
    const float identity[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 }, clip[3] = { 4000, 4000, 2000 };
    unsigned char *se = op_ent[i] + ENT_VALID_OFF;
    const float origin[3] = { x, y, z };
    const char *text = model_box ? own : plain;
    memset(op_ent[i], 0, sizeof op_ent[i]);
    memset(defsub[i], 0, sizeof defsub[i]);
    *(void **)se = op_row[row];
    *(void **)(se + ENT_CLONE_DEFSUB_OFF) = defsub[i];
    *(const char **)(defsub[i] + AE_DEFSUB_OWN_PTR_OFF) = text;
    *(int *)(defsub[i] + AE_DEFSUB_OWN_LEN_OFF) = (int)strlen(text);
    *(const char **)(defsub[i] + AE_DEFSUB_TEXT_PTR_OFF) = text;
    *(int *)(defsub[i] + AE_DEFSUB_TEXT_LEN_OFF) = (int)strlen(text);
    if (!model_box) memcpy(se + AE_SE_CLIP_SIZE_OFF, clip, sizeof clip);
    memcpy(se + BODY_ORIGIN_OFF, origin, sizeof origin);
    memcpy(se + BODY_AXIS_OFF, identity, sizeof identity);
    memcpy(se + BODY_BOUNDS_OFF, box, 6 * sizeof(float));
}

static void test_object_pick_handles(void)
{
    static unsigned char map[0x800], modules[2 * MODULE_RECORD_SIZE];
    static uint8_t *ents[OP_ENTS];
    static void *loaded = &loaded, *decl = &loaded;
    /* Lists: module 0 holds entities 0..3, module 1 (not placed) holds 4, the unowned list holds 5. */
    static const int ids[OP_ENTS] = { 0, 1, 2, 3, 4, 5 }, starts[4] = { 0, 4, 5, 6 };
    const float dome[6] = { -23542, -23542, -23542, 23542, 23542, 23542 };
    const float card[6] = { -13282, 6000, -10903, 13682, 6001, 10743 };
    const float prop[6] = { -18, -18, 0, 18, 18, 52 }, volume[6] = { -2000, -2000, 0, 2000, 2000, 2000 };
    const float handle[6] = { -16, -16, 0, 16, 16, 16 };
    /* Module 0 sits at (6400, 8320, 0) turned to orientation 3; the view is 300 units from its origin. */
    const float mod_origin[3] = { 6400, 8320, 0 }, start[3] = { 6400, 8020, 60 }, end[3] = { 6400, 9044, 60 };
    const float decal_size[3] = { 64, 64, 8 };
    int out[2] = { -1, -1 }, i;
    float point[3], normal[3];

    memset(map, 0, sizeof map); memset(modules, 0, sizeof modules); memset(op_row, 0, sizeof op_row);
    op_row[1][DECL_CENTRED_BOX_OFF] = DECL_CENTRED_BOX_BIT;
    for (i = 0; i < 2; i++) {
        unsigned char *m = modules + i * MODULE_RECORD_SIZE;
        *(void **)(m + MODULE_DECL_OFF) = &decl;
        memcpy(m + MODULE_ORIGIN_OFF, mod_origin, sizeof mod_origin);
        *(int *)(m + MODULE_ORIENT_OFF) = 3;
        m[MODULE_PLACED_OFF] = i == 0;
    }
    for (i = 0; i < OP_ENTS; i++) ents[i] = op_ent[i];
    *(uint8_t ***)(map + ARR_ENT_ARRAY_OFF) = ents;
    *(unsigned *)(map + ARR_ENT_COUNT_OFF) = OP_ENTS;
    *(const int **)(map + MAP_LIST_IDS_OFF) = ids;
    *(const int **)(map + MAP_LIST_STARTS_OFF) = starts;
    *(int *)(map + MAP_LIST_COUNT_OFF) = 4;
    *(unsigned char **)(map + MAP_MODULES_OFF) = modules;
    *(int *)(map + MAP_MODULE_COUNT_OFF) = 2;

    op_place(0, 0, 0, 0, 0, dome, 1);        /* a sky dome at the module's origin: its box holds the view */
    op_place(1, 0, 100, 0, 0, card, 1);      /* a sky card whose mesh is 6000 units off */
    op_place(2, 0, 200, 100, 0, prop, 1);    /* a custom prop beside the view */
    op_place(3, 0, 0, 0, 0, volume, 0);      /* a volume the view stands in: the engine's box, never touched */
    op_place(4, 0, 0, 0, 0, dome, 1);        /* a dome in a module that is not placed: the pick skips its list */
    op_place(5, 0, 6400, 8300, 0, dome, 1);  /* a dome no module owns: tested in the world's frame */
    g_object_pick_tramp = op_native;

    assert(ae_object_pick_detour(map, out, NULL, start, end, point, normal) == out && op_calls == 1);
    assert(memcmp(op_seen[0], handle, sizeof handle) == 0);
    assert(memcmp(op_seen[1], handle, sizeof handle) == 0);
    assert(memcmp(op_seen[2], prop, sizeof prop) == 0);
    assert(memcmp(op_seen[3], volume, sizeof volume) == 0);
    assert(memcmp(op_seen[4], dome, sizeof dome) == 0);
    assert(memcmp(op_seen[5], handle, sizeof handle) == 0);
    /* Every model box is back once the pick has run. */
    assert(memcmp(op_ent[0] + ENT_VALID_OFF + BODY_BOUNDS_OFF, dome, sizeof dome) == 0);
    assert(memcmp(op_ent[1] + ENT_VALID_OFF + BODY_BOUNDS_OFF, card, sizeof card) == 0);
    assert(memcmp(op_ent[5] + ENT_VALID_OFF + BODY_BOUNDS_OFF, dome, sizeof dome) == 0);

    /* From beyond the reach of an entity's origin the handle is no use and nothing is written. */
    {
        const float far_start[3] = { 6400, 3000, 60 }, far_end[3] = { 6400, 4024, 60 };
        assert(ae_object_pick_detour(map, out, NULL, far_start, far_end, point, normal) == out);
        assert(memcmp(op_seen[0], dome, sizeof dome) == 0 && memcmp(op_seen[5], dome, sizeof dome) == 0);
    }
    /* The verdict follows the entity: the same block made a volume is the engine's box again. */
    op_place(0, 0, 0, 0, 0, dome, 0);
    assert(ae_object_pick_detour(map, out, NULL, start, end, point, normal) == out);
    assert(memcmp(op_seen[0], dome, sizeof dome) == 0);
    /* A decal row is picked by its centred box, not this one: left alone. */
    op_place(0, 1, 0, 0, 0, dome, 1);
    memcpy(op_ent[0] + ENT_VALID_OFF + BODY_SIZE_X_OFF, decal_size, 2 * sizeof(float));
    assert(ae_object_pick_detour(map, out, NULL, start, end, point, normal) == out);
    assert(memcmp(op_seen[0], dome, sizeof dome) == 0);
    /* A map whose lists cannot be read leaves the pick the engine's alone. */
    *(const int **)(map + MAP_LIST_STARTS_OFF) = NULL;
    assert(ae_object_pick_detour(map, out, NULL, start, end, point, normal) == out);
    assert(memcmp(op_seen[1], card, sizeof card) == 0 && memcmp(op_seen[5], dome, sizeof dome) == 0);
    g_object_pick_tramp = NULL;
}

static float gf_native_distance;

static void gf_native_frame(void *editor, void *body, float *frame, float *distance)
{
    (void)editor; (void)body;
    memcpy(frame, gf_native, sizeof gf_native);
    *distance = gf_native_distance;
}

static void test_grab_model_box_frame(void)
{
    static unsigned char editor[0x200], se[0x440], sedef[0x400], defsub[0x200];
    static const char own[] = "{ edit = { renderModelInfo = { model = \"models/sky/card.lwo\"; } } }";
    static const char plain[] = "{ }";
    const float identity[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
    /* Looking along +x from 300 units west and 500 south of the origin. */
    const float origin[3] = { 0, 0, 0 }, view[3] = { -300, -500, 5400 }, angles[3] = { 0, 0, 0 };
    const float card[6] = { 29999.5f, -8000, 2000, 30000.5f, 8000, 9000 };
    const float barrel[3] = { 44.5426f, 44.5426f, 54.0973f }, clip[3] = { 4000, 4000, 4000 };
    float frame[12], distance;
    int i;

    g_grab_frame_tramp = gf_native_frame;
    g_grab_armed_thread = 0;
    /* The helper's answer for the card: the middle of the view line's chord through it. */
    for (i = 0; i < 12; i++) gf_native[i] = 0.0f;
    gf_native[0] = 30000.0f; gf_native[1] = -500.0f; gf_native[2] = 5400.0f;
    gf_native_distance = 30300.0f;

    *(void **)se = sedef;
    *(void **)(se + ENT_CLONE_DEFSUB_OFF) = defsub;
    memcpy(se + BODY_ORIGIN_OFF, origin, sizeof origin);
    memcpy(se + BODY_AXIS_OFF, identity, sizeof identity);
    memcpy(se + BODY_BOUNDS_OFF, card, sizeof card);
    memcpy(editor + ED_VIEW_ORIGIN_OFF, view, sizeof view);
    memcpy(editor + ED_VIEW_ANGLES_OFF, angles, sizeof angles);
    memcpy(sedef + AE_SEDEF_ROW_SIZE_OFF, barrel, sizeof barrel);
    *(const char **)(defsub + AE_DEFSUB_OWN_PTR_OFF) = own;
    *(int *)(defsub + AE_DEFSUB_OWN_LEN_OFF) = (int)(sizeof own - 1);
    *(const char **)(defsub + AE_DEFSUB_TEXT_PTR_OFF) = own;
    *(int *)(defsub + AE_DEFSUB_TEXT_LEN_OFF) = (int)(sizeof own - 1);

    /* A sky card on the carrier: held where the view line passes its origin, 300 units out, not on the card
     * 30000 units away. */
    ae_grab_frame_detour(editor, se, frame, &distance);
    assert(fabsf(frame[0]) < 0.01f && fabsf(frame[1] + 500.0f) < 0.01f && fabsf(frame[2] - 5400.0f) < 0.01f);
    assert(!memcmp(frame + 3, identity, sizeof identity));
    assert(fabsf(distance - 300.0f) < 0.01f);

    /* Looking the other way, the origin is behind: the engine's origin frame, the origin raised to the middle
     * of the box's z range at its straight distance. */
    {
        const float west[3] = { 0, 180, 0 };
        memcpy(editor + ED_VIEW_ANGLES_OFF, west, sizeof west);
        ae_grab_frame_detour(editor, se, frame, &distance);
        assert(fabsf(frame[0]) < 0.01f && fabsf(frame[1]) < 0.01f && fabsf(frame[2] - 5500.0f) < 0.01f);
        assert(fabsf(distance - sqrtf(300.0f * 300.0f + 500.0f * 500.0f + 100.0f * 100.0f)) < 0.01f);
        memcpy(editor + ED_VIEW_ANGLES_OFF, angles, sizeof angles);
    }
    /* A blocking volume is the engine's own box and keeps the engine's frame, model or not. */
    {
        const float zero[3] = { 0, 0, 0 }, volume[6] = { -2000, -2000, 0, 2000, 2000, 4000 };
        memcpy(sedef + AE_SEDEF_ROW_SIZE_OFF, zero, sizeof zero);
        memcpy(se + AE_SE_CLIP_SIZE_OFF, clip, sizeof clip);
        memcpy(se + BODY_BOUNDS_OFF, volume, sizeof volume);
        ae_grab_frame_detour(editor, se, frame, &distance);
        assert(!memcmp(frame, gf_native, sizeof gf_native) && distance == gf_native_distance);
        memset(se + AE_SE_CLIP_SIZE_OFF, 0, sizeof clip);
    }
    /* A stock prop with no model of its own keeps it too. */
    {
        memcpy(sedef + AE_SEDEF_ROW_SIZE_OFF, barrel, sizeof barrel);
        *(const char **)(defsub + AE_DEFSUB_OWN_PTR_OFF) = plain;
        *(int *)(defsub + AE_DEFSUB_OWN_LEN_OFF) = (int)(sizeof plain - 1);
        *(const char **)(defsub + AE_DEFSUB_TEXT_PTR_OFF) = plain;
        *(int *)(defsub + AE_DEFSUB_TEXT_LEN_OFF) = (int)(sizeof plain - 1);
        ae_grab_frame_detour(editor, se, frame, &distance);
        assert(!memcmp(frame, gf_native, sizeof gf_native) && distance == gf_native_distance);
    }
    g_grab_frame_tramp = NULL;
}

static struct {
    unsigned char reserved[0x44];
    int ids[32], depth;
} editor_allocator;

static void *test_editor_allocator(void) { return &editor_allocator; }
static void test_editor_push(void *self, int heap)
{
    assert(self == &editor_allocator);
    editor_allocator.ids[editor_allocator.depth++] = heap;
}
static void test_editor_pop(void *self)
{
    assert(self == &editor_allocator);
    --editor_allocator.depth;
}

static int test_materialize(void *context)
{
    int *heap = context;
    *heap = editor_allocator.ids[editor_allocator.depth - 1];
    return 1;
}

static int test_faulting_callback(void *context)
{
    (void)context;
    RaiseException(0xe0000042u, 0, 0, NULL);
    return 1;
}

static void test_editor_decl_heap(void)
{
    int allocation = -1;
    g_editor_heap.get = test_editor_allocator;
    g_editor_heap.push = test_editor_push;
    g_editor_heap.pop = test_editor_pop;
    editor_allocator.depth = 1;
    editor_allocator.ids[0] = 2;
    assert(ae_main_call_invoke(test_materialize, &allocation) == 1 && allocation == 0);
    assert(editor_allocator.depth == 1 && editor_allocator.ids[0] == 2);
    assert(!ae_main_call_invoke(test_faulting_callback, NULL));
    assert(editor_allocator.depth == 1 && editor_allocator.ids[0] == 2);
    assert(strstr(callback_log, "status=0xe0000042") && strstr(callback_log, ".dll+0x") &&
           strstr(callback_log, "callback=apply_dispatch_test.exe+0x"));
    assert(ae_main_call_invoke(test_materialize, &allocation) == 1);
    editor_allocator.depth = 32;
    allocation = -1;
    assert(!ae_main_call_invoke(test_materialize, &allocation) && allocation == -1);
    editor_allocator.depth = 1;
}

int main(void)
{
    test_editor_decl_heap();
    snapshot_dimensions_follow_array_order();
    test_network_static_edit();
    test_entity_bounds_detour();
    test_grab_model_box_frame();
    test_object_pick_handles();
    unsigned char editor[0x20500] = {0};
    sh_apply_item item = {0, 1, "original"};
    g_editor = editor;
    *(void **)(editor + ED_MAP_OBJ_OFF) = editor;
    test_maintenance_thread();
    test_start_menu_update_lifecycle();
    g_main_thread_at = (const uint8_t *)&engine_id;
    g_apply_test_executor = execute;
    engine_id = 0;
    assert(slot_apply_sync(NULL, &item, 1, "test") == 0);
    engine_id = GetCurrentThreadId() + 1;
    assert(slot_apply_sync(NULL, &item, 1, "test") == 0 && executions == 0);
    engine_id = GetCurrentThreadId();
    assert(slot_apply_sync(NULL, &item, 1, "test") == 1 && executions == 1);

    InitializeCriticalSection(&g_pending_lock); g_pending_lock_init = 1;
    g_sync_ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    g_cmdsys = editor; g_buffer_cmd = append_command; g_add_command = register_command;
    registration_fails = 1;
    assert(slot_schedule_apply(NULL, &item, 1, "test") == 0 && !g_pending_items);
    assert(g_cmd_registered == 0);
    registration_fails = 0;
    registration_entered = CreateEventA(NULL, TRUE, FALSE, NULL);
    registration_release = CreateEventA(NULL, TRUE, FALSE, NULL);
    {
        HANDLE worker = CreateThread(NULL, 0, register_first, NULL, 0, NULL);
        DWORD registered = 0;
        assert(worker && WaitForSingleObject(registration_entered, 3000) == WAIT_OBJECT_0);
        assert(slot_schedule_apply(NULL, &item, 1, "test") == 0 && !g_pending_items);
        engine_id = GetCurrentThreadId() + 1;
        assert(slot_apply_sync(NULL, &item, 1, "test") == 0 && g_sync_req.state == AE_SYNC_EMPTY);
        engine_id = GetCurrentThreadId();
        SetEvent(registration_release);
        assert(WaitForSingleObject(worker, 3000) == WAIT_OBJECT_0);
        assert(GetExitCodeThread(worker, &registered) && registered == 1);
        CloseHandle(worker);
    }
    CloseHandle(registration_entered); CloseHandle(registration_release);
    registration_entered = registration_release = NULL;
    {
        char text[] = "original";
        item.text = text;
        assert(slot_schedule_apply(NULL, &item, 1, "test") == 1);
        text[0] = 'X';
        assert(slot_schedule_apply(NULL, &item, 1, "test") == 0);
        ae_clone_bss_apply_cmd();
        assert(executions == 2 && !g_pending_items);
        item.text = "original";
    }
    assert(slot_schedule_apply(NULL, &item, 1, "test") == 1);
    shared_session = 1;
    ae_clone_bss_apply_cmd();
    assert(executions == 2 && !g_pending_items);
    assert(!ae_editor_session());
    assert(!slot_apply_sync(NULL, &item, 1, "test"));
    assert(!slot_schedule_apply(NULL, &item, 1, "test"));
    shared_session = 0;
    append_fails = 1;
    assert(slot_schedule_apply(NULL, &item, 1, "test") == 0 && !g_pending_items);
    append_fails = 0;
    {
        /* Text of any length is copied whole into the batch: no size of its own. */
        size_t big = (size_t)8 * 1024 * 1024;
        char *large = (char *)malloc(big + 1);
        sh_apply_item batch[2] = {item, item};
        memset(large, 'x', big); large[big] = 0;
        batch[1].text = large;
        assert(slot_schedule_apply(NULL, batch, 2, "test") == 1 && g_pending_items && g_pending_count == 2 &&
               strlen(g_pending_items[1].text) == big);
        free(large);
        for (int i = 0; i < g_pending_count; i++) free(g_pending_items[i].text);
        free(g_pending_items);
        g_pending_items = NULL;
        g_pending_count = 0;
        assert(executions == 2);
    }
    engine_id = GetCurrentThreadId() + 1;
    assert(slot_apply_sync(NULL, &item, 1, "test") == 0);
    assert(g_sync_req.state == AE_SYNC_EMPTY && executions == 2);
    for (int delayed = 0; delayed < 2; delayed++) {
        HANDLE worker;
        delay_execution = delayed;
        start_event = CreateEventA(NULL, FALSE, FALSE, NULL);
        entered_event = CreateEventA(NULL, TRUE, FALSE, NULL);
        release_event = CreateEventA(NULL, TRUE, FALSE, NULL);
        worker = CreateThread(NULL, 0, drain, NULL, CREATE_SUSPENDED, &engine_id);
        assert(worker); ResumeThread(worker);
        int result = slot_apply_sync(NULL, &item, 1, "test");
        assert(result == (delayed ? SH_APPLY_IN_PROGRESS : 1));
        if (delayed) {
            assert(WaitForSingleObject(entered_event, 0) == WAIT_OBJECT_0);
            assert(slot_apply_sync(NULL, &item, 1, "test") == 0);
            SetEvent(release_event);
        }
        assert(WaitForSingleObject(worker, 3000) == WAIT_OBJECT_0);
        assert(g_sync_req.state == AE_SYNC_EMPTY);
        CloseHandle(worker); CloseHandle(start_event); CloseHandle(entered_event); CloseHandle(release_event);
        start_event = NULL;
    }
    assert(executions == 4);
    {
        sh_apply_item place = {SH_APPLY_PLACE_IN_MAP, map_context, "original"};
        engine_id = GetCurrentThreadId();
        delay_execution = 0;
        assert(slot_schedule_apply(NULL, &place, 1, "load-prefab") == 1);
        map_context++;
        ae_clone_bss_apply_cmd();
        assert(executions == 4 && g_place_decided == SH_PREFAB_PLACE_MAP_CHANGED && !strcmp(g_place_reason, SH_PREFAB_MAP_CHANGED));
        place.id = map_context;
        assert(slot_schedule_apply(NULL, &place, 1, "load-prefab") == 1);
        ae_clone_bss_apply_cmd();
        assert(executions == 5);
        /* Asset preparation must never paste into a different map. */
        place.kind = SH_APPLY_PREPARED_ASSET;
        assert(slot_schedule_apply(NULL, &place, 1, "new-entity") == 1);
        map_context++;
        ae_clone_bss_apply_cmd();
        assert(executions == 5 && g_place_decided == SH_PREFAB_PLACE_MAP_CHANGED);
        place.id = map_context;
        assert(slot_schedule_apply(NULL, &place, 1, "new-entity") == 1);
        ae_clone_bss_apply_cmd();
        assert(executions == 6);
    }
    /* renderModelInfo field extraction for live model/customMaterial refresh and bounds. */
    {
        char val[256];
        const char *d1 =
            "edit = {\n"
            "  // renderModelInfo = { model = \"ignored_comment.lwo\"; }\n"
            "  renderModelInfo = {\n"
            "    /* model = \"ignored_block.lwo\"; */\n"
            "    renderParms = {\n"
            "      num = 1;\n"
            "      item[0] = { model = \"nested.lwo\"; customMaterial = \"nested_mat\"; }\n"
            "    }\n"
            "    model = \"maps/modules/palettes/mega_blessed/classic/classic_90.bmodel\";\n"
            "    customMaterial = \"textures/common/virtualmapping_cube\";\n"
            "  }\n"
            "}\n";
        assert(ae_text_extract_rm_field(d1, (int)strlen(d1), "model", val, sizeof val) == 1);
        assert(strcmp(val, "maps/modules/palettes/mega_blessed/classic/classic_90.bmodel") == 0);
        assert(ae_text_extract_rm_field(d1, (int)strlen(d1), "customMaterial", val, sizeof val) == 1);
        assert(strcmp(val, "textures/common/virtualmapping_cube") == 0);
        assert(ae_text_extract_rm_field(d1, (int)strlen(d1), "missingField", val, sizeof val) == 0);
        assert(val[0] == '\0');
        {
            const char *d2 = "edit { renderModelInfo { customMaterial = \"textures/uac/panel_01\"; } }";
            assert(ae_text_extract_rm_field(d2, (int)strlen(d2), "model", val, sizeof val) == 0);
            assert(ae_text_extract_rm_field(d2, (int)strlen(d2), "customMaterial", val, sizeof val) == 1);
            assert(strcmp(val, "textures/uac/panel_01") == 0);
        }
    }
    CloseHandle(g_sync_ev); DeleteCriticalSection(&g_pending_lock);
    puts("apply_dispatch_test OK");
    return 0;
}

/* Dependencies outside the dispatch boundary must never run in this test. */
uintptr_t sig_addr_by_name(const sig_result *r, size_t n, const char *name) { (void)r; (void)n; (void)name; assert(0); return 0; }
void *sh_typeinfo_get_declmgr(void) { assert(ns_allowed); return &ns_declmgr; }
int sh_iface_entity_pair_begin(int id, const char *c, const char *h, sh_entity_state_tx *tx)
{ (void)id; (void)c; (void)h; (void)tx; assert(0); return 0; }
int sh_iface_entity_pair_settle(int id, const sh_entity_state_tx *tx) { (void)id; (void)tx; assert(0); return 0; }
void sh_iface_entity_pair_abort(int id, const sh_entity_state_tx *tx) { (void)id; (void)tx; assert(0); }
char *ie_resolve_id_string(int id) { (void)id; assert(0); return NULL; }
uintptr_t glb_resolve(const uint8_t *base, const char *name, glb_status *status) { (void)base; (void)name; (void)status; assert(0); return 0; }
int sh_host_is_supported_build(void) { assert(0); return 0; }
uint32_t sh_host_rva(uint32_t vk, uint32_t gl) { (void)vk; (void)gl; return 0; }
unsigned char *sh_overrides_read_engine_resource(const char *name, size_t *len) { (void)name; (void)len; assert(0); return NULL; }
void *sh_prepare_detour_sig(const sig_result *r, void *detour, size_t stolen)
{ (void)r; (void)detour; (void)stolen; assert(0); return NULL; }
sh_patch_status sh_commit_detour(void *tramp) { (void)tramp; assert(0); return B2_PATCH_OK; }
int sh_uninstall_detour(void *tramp) { (void)tramp; assert(0); return 0; }
int sh_config_get_bool(const char *key, int *value, unsigned *flags)
{ (void)flags; assert(nav_test_allowed && !strcmp(key,"navmesh.enabled")); *value=1; return 1; }
int sh_rawmap_snapshot(void *serializer, void *map, void *out) { (void)serializer; (void)map; (void)out; assert(0); return 0; }
int sh_rawmap_snapshot_inspect(void *serializer, void *map, void *out, sh_rawmap_snapshot_visit visit, void *ctx)
{ (void)serializer; (void)map; (void)out; (void)visit; (void)ctx; assert(0); return 0; }
void sh_nav_bake_refresh_live(void) { assert(0); }
void sh_nav_bake_refresh_live_partial(void) { assert(0); }
int sh_nav_bake_prepare(sh_nav_bake_reader reader)
{ (void)reader; assert(nav_test_allowed); nav_prepare_calls++; return nav_ready; }
void sh_nav_bake_conflicts(int *marked, int *rooms)
{ assert(nav_test_allowed); *marked=0; *rooms=nav_rooms; }
void sh_nav_bake_summary_get(sh_nav_bake_summary *s)
{
    assert(nav_test_allowed); memset(s, 0, sizeof *s);
    s->have_map = 1; s->rooms = 2; s->refused = nav_rooms; s->built = 2 - nav_rooms;
}
unsigned long sh_nav_bake_geometry_revision(void) { return 0; }
int sh_nav_bake_preview_pending(void) { assert(0); return 0; }
unsigned long long sh_nav_bake_overlay_signature(void) { return 0; }
void sh_nav_bake_overlay_clear(void) { }
int sh_grid_native_refresh_placement(void) { return 0; }
int sh_nav_preview_published(void *world) { (void)world; assert(0); return 0; }
int sh_nav_bake_refresh_volumes(int *volumes) { (void)volumes; assert(0); return 0; }
int sh_nav_bake_volume_flagged(int uid) { (void)uid; assert(0); return 0; }
int sh_nav_bake_volume_uids(int *out, int cap) { (void)out; (void)cap; return 0; }
int sh_nav_bake_knows_volume(int uid) { (void)uid; return 0; }
int sh_nav_bake_instance_count(void) { return 0; }
int sh_nav_bake_has_map(void) { return 1; }
void sh_nav_bake_volume_counts(int *floors, int *walls)
{ if (floors) *floors = 0; if (walls) *walls = 0; }
const char *sh_nav_bake_volumes_reason(void) { return ""; }
int sh_nav_bake_preview(sh_nav_bake_reader reader, sh_nav_preview_line line, sh_nav_preview_colour_fn colour, void *ctx) { (void)reader; (void)line; (void)colour; (void)ctx; assert(0); return 0; }
int sh_nav_preview_install(const sig_result *r, size_t n) { (void)r; (void)n; assert(0); return 0; }
void sh_nav_preview_begin(void *world) { (void)world; assert(0); }
void sh_nav_preview_add_line(const float start[3], const float end[3], void *unused) { (void)start; (void)end; (void)unused; assert(0); }
void sh_nav_preview_publish(void) { assert(0); }
void sh_nav_preview_clear(void) { assert(nav_test_allowed); }
void sh_nav_preview_colour(float r, float g, float b) { (void)r; (void)g; (void)b; assert(0); }

int sh_iface_engine_copy_paste_enabled(void) { assert(0); return 0; }
