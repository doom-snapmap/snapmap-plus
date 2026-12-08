/* Exercise production queue ownership and dispatch against a controlled engine. */
#define SH_APPLY_ENGINE_TESTING
#define AE_MARSHAL_WAIT_MS 30
#define AE_MARSHAL_GRACE_MS 30
#include <assert.h>
#include "../src/backend/apply_engine.c"

/* The published-map gates poll from the same frame; tested in modpublished_test. */
void sh_modpublished_poll(void) {}
void sh_modpublish_poll(void) {}
/* The Workshop's swap and notices poll from the same frame; tested in modworkshop_test. */
int sh_ws_poll(void) { return 0; }
char *sh_ws_take_notices(void) { return NULL; }
void sh_modpublished_notice(const char *text) { (void)text; }
int sh_modscope_game_busy(void) { return 0; }
void sh_modlobby_poll(void) {}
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
void backend_log(const char *text) { (void)text; }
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

int main(void)
{
    snapshot_dimensions_follow_array_order();
    test_network_static_edit();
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
