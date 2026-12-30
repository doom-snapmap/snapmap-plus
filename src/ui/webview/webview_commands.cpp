/* Table-driven command router for page -> host WebView2 messages, grouped by domain. */
#include "webview_state.h"

#include <cmath>
#include <cstdio>
#include <unordered_map>
#include <utility>

#include "mods_message.h"

typedef void (*UiCmdHandler)(const std::wstring &json);

struct CmdRoute {
    const wchar_t *cmd;
    UiCmdHandler   handler;
};

/* ---- Domain 1: Entities, inspector, selection, stack, camera and sync -------------------------- */

static void cmd_perf_list(const std::wstring &json)
{
    int seq = 0, entities = 0, matched = 0, mounted = 0;
    double render_ms = 0.0, handler_ms = 0.0;
    if (sh_webview_json::get_int(json, L"seq", &seq) &&
        sh_webview_json::get_int(json, L"entities", &entities) &&
        sh_webview_json::get_int(json, L"matched", &matched) &&
        sh_webview_json::get_int(json, L"mounted", &mounted) &&
        sh_webview_json::get_double(json, L"renderMs", &render_ms) &&
        sh_webview_json::get_double(json, L"handlerMs", &handler_ms) &&
        seq >= 0 && entities >= 0 &&
        matched >= 0 && matched <= entities && mounted >= 0 && mounted <= matched &&
        std::isfinite(render_ms) && std::isfinite(handler_ms) &&
        render_ms >= 0.0 && render_ms <= 600000.0 &&
        handler_ms >= 0.0 && handler_ms <= 600000.0) {
        ui_logp("perf ui-list: seq=%d entities=%d matched=%d mounted=%d render_ms=%.3f handler_ms=%.3f",
                seq, entities, matched, mounted, render_ms, handler_ms);
    }
}

static void cmd_select(const std::wstring &json)
{
    int eid = -1;
    if (sh_webview_json::get_int(json, L"eid", &eid)) {
        g_displayed_eid = eid;
        ui_send_state(eid, false);
    }
}

static void cmd_peek_entity(const std::wstring &json)
{
    int eid = -1;
    if (sh_webview_json::get_int(json, L"eid", &eid) && eid >= 0) {
        ui_send_entity_peek(eid);
    }
}

static void cmd_check_map_entities(const std::wstring &)
{
    ui_send_map_decl_snapshot();
}

static void cmd_set_sync(const std::wstring &json)
{
    int on = 0;
    sh_webview_json::get_int(json, L"on", &on);
    g_sync_on = (on != 0);
    g_last_sel_sig = 0;
}

static void cmd_save(const std::wstring &json)
{
    UiPendingCommand cmd;
    cmd.kind = UiCmdKind::SaveEntity;
    sh_webview_json::get_int(json, L"eid", &cmd.eid);
    std::wstring decl, cls, inh, dnm;
    sh_webview_json::get_string(json, L"decl", decl);
    sh_webview_json::get_string(json, L"classname", cls);
    sh_webview_json::get_string(json, L"inherit", inh);
    sh_webview_json::get_string(json, L"displayname", dnm);
    cmd.decl = sh_webview_json::to_utf8(decl);
    cmd.classname = sh_webview_json::to_utf8(cls);
    cmd.inherit = sh_webview_json::to_utf8(inh);
    cmd.displayname = sh_webview_json::to_utf8(dnm);
    g_cmd_queue.push(std::move(cmd));
}

static void cmd_delete(const std::wstring &json)
{
    UiPendingCommand cmd;
    cmd.kind = UiCmdKind::DeleteEntities;
    sh_webview_json::get_int_array(json, L"eids", cmd.eids);
    if (!cmd.eids.empty()) g_cmd_queue.push(std::move(cmd));
}

static void cmd_select_in_editor(const std::wstring &json)
{
    UiPendingCommand cmd;
    cmd.kind = UiCmdKind::SelectInEditor;
    sh_webview_json::get_int_array(json, L"eids", cmd.eids);
    g_cmd_queue.push(std::move(cmd));
}

static void cmd_deselect(const std::wstring &)
{
    UiPendingCommand cmd;
    cmd.kind = UiCmdKind::Deselect;
    g_cmd_queue.push(std::move(cmd));
}

static void cmd_set_display_names(const std::wstring &json)
{
    std::vector<int> eids;
    std::vector<std::wstring> names;
    sh_webview_json::get_int_array(json, L"eids", eids);
    sh_webview_json::get_string_array(json, L"names", names);
    UiPendingCommand cmd;
    cmd.kind = UiCmdKind::SetDisplayNames;
    for (size_t i = 0; i < eids.size() && i < names.size(); i++) {
        cmd.eids.push_back(eids[i]);
        cmd.names.push_back(sh_webview_json::to_utf8(names[i]));
    }
    if (!cmd.eids.empty()) g_cmd_queue.push(std::move(cmd));
}

static void cmd_new_entity(const std::wstring &json)
{
    int cancel = 0;
    if (sh_webview_json::get_int(json, L"cancel", &cancel) && cancel) {
        ui_cancel_asset_placement();
        return;
    }
    std::wstring js, lab, asset;
    sh_webview_json::get_string(json, L"asset", asset);
    sh_webview_json::get_string(json, L"json", js);
    sh_webview_json::get_string(json, L"label", lab);
    UiPendingCommand cmd;
    cmd.kind = UiCmdKind::NewEntity;
    sh_webview_json::get_int(json, L"context", &cmd.context);
    cmd.name = sh_webview_json::to_utf8(asset);
    cmd.json = sh_webview_json::to_utf8(js);
    cmd.label = sh_webview_json::to_utf8(lab);
    g_cmd_queue.push(std::move(cmd));
}

static void cmd_fly_to(const std::wstring &json)
{
    int eid = -1;
    sh_webview_json::get_int(json, L"eid", &eid);
    bool ok = eid >= 0 && g_iface && g_iface->vtbl && g_iface->vtbl->apply_edit;
    if (ok) {
        g_cam_lock = false;
        sh_apply_item it; it.kind = 4; it.id = eid; it.text = "";
        ok = ui_apply_edit_seh(&it, 1, "fly-to") != 0;
    }
    wchar_t m[96];
    _snwprintf_s(m, _countof(m), _TRUNCATE, L"{\"kind\":\"flyToResult\",\"result\":%d,\"eid\":%d}", ok ? 1 : 0, eid);
    ui_post_json(m);
}

static void cmd_push_stack(const std::wstring &json)
{
    std::vector<int> ids;
    sh_webview_json::get_int_array(json, L"eids", ids);
    bool ok = g_iface && g_iface->vtbl && g_iface->vtbl->push_to_stack && !ids.empty();
    if (ok) g_iface->vtbl->push_to_stack(g_iface, 0, ids.data(), (int)ids.size());
    wchar_t m[160];
    _snwprintf_s(m, _countof(m), _TRUNCATE,
                 L"{\"kind\":\"pushStackResult\",\"result\":%d,\"count\":%d}", ok ? 1 : 0, (int)ids.size());
    ui_post_json(m);
}

static void cmd_clear_stack(const std::wstring &)
{
    bool ok = g_iface && g_iface->vtbl && g_iface->vtbl->clear_stack;
    int had = ok ? g_iface->vtbl->clear_stack(g_iface, 0) : 0;
    wchar_t m[128];
    _snwprintf_s(m, _countof(m), _TRUNCATE,
                 L"{\"kind\":\"clearStackResult\",\"result\":%d,\"count\":%d}", ok ? 1 : 0, had);
    ui_post_json(m);
}

static void cmd_cam_lock(const std::wstring &json)
{
    int on = 0;
    sh_webview_json::get_int(json, L"on", &on);
    g_cam_lock = (on != 0);
    if (g_cam_lock) {
        double x, y, z;
        if (sh_webview_json::get_double(json, L"x", &x)) g_cam_xyz[0] = (float)x;
        if (sh_webview_json::get_double(json, L"y", &y)) g_cam_xyz[1] = (float)y;
        if (sh_webview_json::get_double(json, L"z", &z)) g_cam_xyz[2] = (float)z;
    }
}

static void cmd_cam_set(const std::wstring &json)
{
    UiPendingCommand cmd;
    cmd.kind = UiCmdKind::CamSet;
    double x, y, z;
    if (sh_webview_json::get_double(json, L"x", &x)) { cmd.cam_xyz[0] = (float)x; cmd.has_cam_x = true; }
    if (sh_webview_json::get_double(json, L"y", &y)) { cmd.cam_xyz[1] = (float)y; cmd.has_cam_y = true; }
    if (sh_webview_json::get_double(json, L"z", &z)) { cmd.cam_xyz[2] = (float)z; cmd.has_cam_z = true; }
    g_cmd_queue.push(std::move(cmd));
}

/* ---- Domain 2: Timelines and catalog / decl metadata ------------------------------------------- */

static void cmd_open_timeline(const std::wstring &json)
{
    int eid = -1;
    if (sh_webview_json::get_int(json, L"eid", &eid) && eid >= 0) {
        int for_save = 0;
        UiPendingCommand cmd;
        cmd.kind = UiCmdKind::OpenTimeline;
        cmd.eid = eid;
        cmd.for_save = sh_webview_json::get_int(json, L"forSave", &for_save) && for_save != 0;
        g_cmd_queue.push(std::move(cmd));
    }
}

static void cmd_resolve_entity_inherit(const std::wstring &json)
{
    int eid = -1;
    if (sh_webview_json::get_int(json, L"eid", &eid) && eid >= 0) {
        UiPendingCommand cmd;
        cmd.kind = UiCmdKind::ResolveEntityInherit;
        cmd.eid = eid;
        g_cmd_queue.push(std::move(cmd));
    }
}

static void cmd_save_timeline(const std::wstring &json)
{
    int eid = -1;
    std::wstring j;
    if (sh_webview_json::get_int(json, L"eid", &eid) && eid >= 0 &&
        sh_webview_json::get_string(json, L"json", j) && !j.empty()) {
        UiPendingCommand cmd;
        cmd.kind = UiCmdKind::SaveTimeline;
        cmd.eid = eid;
        cmd.json = sh_webview_json::to_utf8(j);
        g_cmd_queue.push(std::move(cmd));
    }
}

static void cmd_tl_use_selection(const std::wstring &)
{
    std::vector<int> uselids;
    int un = ui_get_selection(uselids);
    wchar_t m[96];
    if (un == 1) _snwprintf_s(m, _countof(m), _TRUNCATE, L"{\"kind\":\"tlUseSelectionResult\",\"ok\":true,\"eid\":%d}", uselids[0]);
    else _snwprintf_s(m, _countof(m), _TRUNCATE, L"{\"kind\":\"tlUseSelectionResult\",\"ok\":false,\"count\":%d}", un);
    ui_post_json(m);
}

static void cmd_enum_inherits(const std::wstring &) { ui_send_enum(0, nullptr); }

static void cmd_enum_classes(const std::wstring &json)
{
    std::wstring inh;
    sh_webview_json::get_string(json, L"inherit", inh);
    std::string i8 = sh_webview_json::to_utf8(inh);
    ui_send_enum(1, i8.c_str());
}

static void cmd_enum_events(const std::wstring &) { ui_send_events(); }
static void cmd_enum_event_docs(const std::wstring &) { ui_send_event_docs(); }
static void cmd_enum_entity_assets(const std::wstring &) { ui_send_entity_assets(); }

static void cmd_enum_arg_resclass(const std::wstring &json)
{
    std::wstring rc;
    sh_webview_json::get_string(json, L"resClass", rc);
    std::string rc8 = sh_webview_json::to_utf8(rc);
    ui_send_arg_resclass(rc8.c_str());
}

static void cmd_lookup_desc(const std::wstring &json)
{
    std::wstring inh, cls;
    sh_webview_json::get_string(json, L"inherit", inh);
    sh_webview_json::get_string(json, L"classname", cls);
    std::string i8 = sh_webview_json::to_utf8(inh), c8 = sh_webview_json::to_utf8(cls);
    ui_send_desc(i8.c_str(), c8.c_str());
}

/* ---- Domain 3: Prefabs, folders, budget and 3D preview ----------------------------------------- */

static void cmd_list_prefabs(const std::wstring &) { ui_send_prefabs(); }

static void cmd_select_prefab(const std::wstring &json)
{
    std::wstring nm, fo;
    sh_webview_json::get_string(json, L"name", nm);
    sh_webview_json::get_string(json, L"folder", fo);
    ui_send_prefab_detail(sh_webview_json::to_utf8(nm), sh_webview_json::to_utf8(fo));
}

static void cmd_budget_table(const std::wstring &) { ui_send_budget_table(); }

static void cmd_budget_usage(const std::wstring &)
{
    sh_prefab_watch watch;
    ui_prefab_watch(&watch);
    ui_send_budget_usage(watch, true);
}

static void cmd_resolve_prefab_model(const std::wstring &json)
{
    int generation = 0;
    std::wstring inherit;
    sh_webview_json::get_int(json, L"generation", &generation);
    sh_webview_json::get_string(json, L"inherit", inherit);
    std::string inherit8 = sh_webview_json::to_utf8(inherit);
    std::string model;
    float scale[6] = {1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f};
    int flags = 0;
    if (generation >= 0 && g_iface && g_iface->vtbl && g_iface->vtbl->resolve_prefab_defaults) {
        char *owned = nullptr;
        flags = g_iface->vtbl->resolve_prefab_defaults(g_iface, inherit8.c_str(), &owned, scale, 6);
        model = ui_take(owned);
    }
    std::wstring m = L"{\"kind\":\"prefabModelResolved\",\"generation\":";
    m += std::to_wstring(generation);
    m += L",\"inherit\":\""; m += sh_webview_json::escape_wide(inherit8.c_str());
    m += L"\",\"model\":\"";
    if (flags & SH_PREFAB_DEFAULT_MODEL) m += sh_webview_json::escape_wide(model.c_str());
    m += L"\",\"scale\":";
    if (flags & SH_PREFAB_DEFAULT_SCALE) {
        m += L"["; m += std::to_wstring(scale[0]); m += L",";
        m += std::to_wstring(scale[1]); m += L",";
        m += std::to_wstring(scale[2]); m += L"]";
    } else m += L"null";
    m += L",\"editorModel\":";
    m += (flags & SH_PREFAB_DEFAULT_EDITOR) ? L"true" : L"false";
    m += L",\"size\":";
    if (flags & SH_PREFAB_DEFAULT_SIZE) {
        m += L"["; m += std::to_wstring(scale[3]); m += L",";
        m += std::to_wstring(scale[4]); m += L",";
        m += std::to_wstring(scale[5]); m += L"]";
    } else m += L"null";
    m += L"}";
    ui_post_json(m.c_str());
}

static void cmd_request_prefab_mesh(const std::wstring &json)
{
    int generation = 0;
    std::wstring model;
    sh_webview_json::get_int(json, L"generation", &generation);
    sh_webview_json::get_string(json, L"model", model);
    std::string model8 = sh_webview_json::to_utf8(model);
    int queued = 0;
    if (generation >= 0 && model8.size() < 512 && g_iface && g_iface->vtbl &&
        g_iface->vtbl->request_prefab_mesh)
        queued = g_iface->vtbl->request_prefab_mesh(g_iface, (unsigned long)generation, model8.c_str());
    if (!queued && !model8.empty()) {
        std::wstring m = L"{\"kind\":\"prefabMeshUnavailable\",\"generation\":";
        m += std::to_wstring(generation);
        m += L",\"model\":\""; m += sh_webview_json::escape_wide(model8.c_str()); m += L"\"}";
        ui_post_json(m.c_str());
    }
}

static void cmd_save_prefab_meta(const std::wstring &json)
{
    std::wstring nm, fo, body;
    sh_webview_json::get_string(json, L"name", nm);
    sh_webview_json::get_string(json, L"folder", fo);
    sh_webview_json::get_string(json, L"body", body);
    ui_apply_save_prefab_meta(sh_webview_json::to_utf8(nm), sh_webview_json::to_utf8(fo), sh_webview_json::to_utf8(body));
}

static void cmd_create_prefab(const std::wstring &json)
{
    std::wstring nm;
    sh_webview_json::get_string(json, L"name", nm);
    UiPendingCommand cmd;
    cmd.kind = UiCmdKind::CreatePrefab;
    cmd.name = sh_webview_json::to_utf8(nm);
    g_cmd_queue.push(std::move(cmd));
}

static void cmd_create_module_prefab(const std::wstring &json)
{
    std::wstring nm;
    sh_webview_json::get_string(json, L"name", nm);
    UiPendingCommand cmd;
    cmd.kind = UiCmdKind::CreateModulePrefab;
    cmd.name = sh_webview_json::to_utf8(nm);
    g_cmd_queue.push(std::move(cmd));
}

static void cmd_delete_prefab(const std::wstring &json)
{
    std::wstring nm, fo;
    sh_webview_json::get_string(json, L"name", nm);
    sh_webview_json::get_string(json, L"folder", fo);
    UiPendingCommand cmd;
    cmd.kind = UiCmdKind::DeletePrefab;
    cmd.name = sh_webview_json::to_utf8(nm);
    cmd.folder = sh_webview_json::to_utf8(fo);
    g_cmd_queue.push(std::move(cmd));
}

static void cmd_delete_prefabs(const std::wstring &json)
{
    std::vector<std::wstring> names, folders;
    sh_webview_json::get_string_array(json, L"names", names);
    sh_webview_json::get_string_array(json, L"folders", folders);
    UiPendingCommand cmd;
    cmd.kind = UiCmdKind::DeletePrefabs;
    for (size_t i = 0; i < names.size(); i++) {
        cmd.names.push_back(sh_webview_json::to_utf8(names[i]));
        cmd.folders.push_back(i < folders.size() ? sh_webview_json::to_utf8(folders[i]) : std::string());
    }
    g_cmd_queue.push(std::move(cmd));
}

static void cmd_rename_prefab(const std::wstring &json)
{
    std::wstring o, nn, fo;
    sh_webview_json::get_string(json, L"oldName", o);
    sh_webview_json::get_string(json, L"newName", nn);
    sh_webview_json::get_string(json, L"folder", fo);
    UiPendingCommand cmd;
    cmd.kind = UiCmdKind::RenamePrefab;
    cmd.old_name = sh_webview_json::to_utf8(o);
    cmd.new_name = sh_webview_json::to_utf8(nn);
    cmd.folder = sh_webview_json::to_utf8(fo);
    g_cmd_queue.push(std::move(cmd));
}

static void cmd_load_prefab(const std::wstring &json)
{
    std::wstring nm, fo;
    sh_webview_json::get_string(json, L"name", nm);
    sh_webview_json::get_string(json, L"folder", fo);
    UiPendingCommand cmd;
    cmd.kind = UiCmdKind::LoadPrefab;
    cmd.context = 0;
    sh_webview_json::get_int(json, L"context", &cmd.context);
    cmd.name = sh_webview_json::to_utf8(nm);
    cmd.folder = sh_webview_json::to_utf8(fo);
    g_cmd_queue.push(std::move(cmd));
}

static void cmd_create_folder(const std::wstring &json)
{
    std::wstring nm;
    sh_webview_json::get_string(json, L"name", nm);
    UiPendingCommand cmd;
    cmd.kind = UiCmdKind::CreateFolder;
    cmd.name = sh_webview_json::to_utf8(nm);
    g_cmd_queue.push(std::move(cmd));
}

static void cmd_rename_folder(const std::wstring &json)
{
    std::wstring o, nn;
    sh_webview_json::get_string(json, L"oldName", o);
    sh_webview_json::get_string(json, L"newName", nn);
    UiPendingCommand cmd;
    cmd.kind = UiCmdKind::RenameFolder;
    cmd.old_name = sh_webview_json::to_utf8(o);
    cmd.new_name = sh_webview_json::to_utf8(nn);
    g_cmd_queue.push(std::move(cmd));
}

static void cmd_delete_folder(const std::wstring &json)
{
    std::wstring nm;
    sh_webview_json::get_string(json, L"name", nm);
    UiPendingCommand cmd;
    cmd.kind = UiCmdKind::DeleteFolder;
    cmd.name = sh_webview_json::to_utf8(nm);
    g_cmd_queue.push(std::move(cmd));
}

static void cmd_move_prefab(const std::wstring &json)
{
    std::wstring nm, fromf, tof;
    sh_webview_json::get_string(json, L"name", nm);
    sh_webview_json::get_string(json, L"fromFolder", fromf);
    sh_webview_json::get_string(json, L"toFolder", tof);
    UiPendingCommand cmd;
    cmd.kind = UiCmdKind::MovePrefab;
    cmd.name = sh_webview_json::to_utf8(nm);
    cmd.folder = sh_webview_json::to_utf8(fromf);
    cmd.target_folder = sh_webview_json::to_utf8(tof);
    g_cmd_queue.push(std::move(cmd));
}

static void cmd_move_prefabs(const std::wstring &json)
{
    std::vector<std::wstring> names, froms;
    std::wstring tof;
    sh_webview_json::get_string_array(json, L"names", names);
    sh_webview_json::get_string_array(json, L"fromFolders", froms);
    sh_webview_json::get_string(json, L"toFolder", tof);
    UiPendingCommand cmd;
    cmd.kind = UiCmdKind::MovePrefabs;
    for (size_t i = 0; i < names.size(); i++) {
        cmd.names.push_back(sh_webview_json::to_utf8(names[i]));
        cmd.folders.push_back(i < froms.size() ? sh_webview_json::to_utf8(froms[i]) : std::string());
    }
    cmd.target_folder = sh_webview_json::to_utf8(tof);
    g_cmd_queue.push(std::move(cmd));
}

static void cmd_export_prefab(const std::wstring &json)
{
    std::wstring nm, fo;
    sh_webview_json::get_string(json, L"name", nm);
    sh_webview_json::get_string(json, L"folder", fo);
    ui_begin_export_prefab_pick(nm, fo);
}

static void cmd_import_prefab(const std::wstring &) { ui_begin_pick(3); }

/* ---- Domain 4: Mods ---------------------------------------------------------------------------- */

static void cmd_mods_watch(const std::wstring &json)
{
    int active = 0;
    sh_webview_json::get_int(json, L"active", &active);
    ui_mods_set_watched(active != 0);
}

static void cmd_mods_list(const std::wstring &) { ui_mods_begin(0, false, std::string()); }

static void cmd_mods_scripts(const std::wstring &json)
{
    std::wstring salt;
    int full = 0;
    sh_webview_json::get_string(json, L"salt", salt);
    sh_webview_json::get_int(json, L"full", &full);
    ui_mods_send_scripts((full ? std::string(SH_MODS_SCRIPTS_FULL) : std::string()) +
                         sh_webview_json::to_utf8(salt));
}

static void cmd_mods_action(const std::wstring &json)
{
    /* Install always asks for its ZIPs or mod folders here, in the native picker: the
     * page never names a path to install. */
    std::wstring act, arg;
    sh_mods_message::parse_action(json, act, arg);
    if (act == L"openFolder") ui_mods_open_folder(arg);
    else if (act == L"openFile") ui_mods_open_file(arg);
    else {
        int code = ui_mods_action_code(act);
        if (!code) ui_mods_post_result(L"unknown", false, L"Unknown mods action.", nullptr);
        else if (code == SH_MODS_ACT_INSTALL) ui_mods_begin(code, true, std::string());
        else ui_mods_begin(code, false, sh_webview_json::to_utf8(arg));
    }
}

static void cmd_mods_workshop_pick_images(const std::wstring &json)
{
    int max_count = 8;
    sh_webview_json::get_int(json, L"maxCount", &max_count);
    if (max_count < 1) max_count = 1;
    if (max_count > 8) max_count = 8;
    ui_begin_workshop_images_pick(max_count);
}

/* ---- Domain 5: Assets, Workbench, previews and audio ------------------------------------- */

static void cmd_place_module_asset(const std::wstring &json)
{
    std::wstring mn, lab, revision;
    sh_webview_json::get_string(json, L"moduleName", mn);
    sh_webview_json::get_string(json, L"label", lab);
    UiPendingCommand cmd;
    cmd.kind = UiCmdKind::PlaceModuleAsset;
    sh_webview_json::get_string(json,L"revision",revision);
    cmd.decl=sh_webview_json::to_utf8(revision);
    sh_webview_json::get_int(json, L"context", &cmd.context);
    cmd.name = sh_webview_json::to_utf8(mn);
    cmd.label = sh_webview_json::to_utf8(lab);
    g_cmd_queue.push(std::move(cmd));
}

static void cmd_sound_session(const std::wstring &json)
{
    int on = 0;
    sh_webview_json::get_int(json, L"on", &on);
    UiPendingCommand cmd;
    cmd.kind = UiCmdKind::SoundSession;
    cmd.context = on ? 1 : 0;
    g_cmd_queue.push(std::move(cmd));
}

static void cmd_sound_preview(const std::wstring &json)
{
    std::wstring nm;
    sh_webview_json::get_string(json, L"name", nm);
    int seq = 0;
    sh_webview_json::get_int(json, L"seq", &seq);
    double vol = 0.0, spd = 0.0;
    UiPendingCommand cmd;
    cmd.kind = UiCmdKind::SoundPreview;
    cmd.name = sh_webview_json::to_utf8(nm);   /* empty = stop */
    cmd.context = seq;
    if (sh_webview_json::get_double(json, L"volume", &vol)) { cmd.volume = (float)vol; cmd.has_volume = true; }
    if (sh_webview_json::get_double(json, L"speed", &spd))  { cmd.speed  = (float)spd; cmd.has_speed  = true; }
    g_cmd_queue.push(std::move(cmd));
}

static void cmd_sound_preview_params(const std::wstring &json)
{
    double vol = 0.0, spd = 0.0;
    UiPendingCommand cmd;
    cmd.kind = UiCmdKind::SoundPreviewParams;
    if (sh_webview_json::get_double(json, L"volume", &vol)) { cmd.volume = (float)vol; cmd.has_volume = true; }
    if (sh_webview_json::get_double(json, L"speed", &spd))  { cmd.speed  = (float)spd; cmd.has_speed  = true; }
    g_cmd_queue.push(std::move(cmd));
}

static void cmd_material_rect(const std::wstring &json)
{
    std::wstring nm;
    sh_webview_json::get_string(json, L"name", nm);
    std::string n8 = sh_webview_json::to_utf8(nm);
    int r[4] = {0, 0, 0, 0}, ok = 0;
    if (g_iface && g_iface->vtbl && g_iface->vtbl->material_rect)
        ok = g_iface->vtbl->material_rect(g_iface, n8.c_str(), r);
    std::wstring m = L"{\"kind\":\"materialRect\",\"name\":\"";
    m += sh_webview_json::escape_wide(n8.c_str());
    m += L"\",\"ok\":"; m += (ok ? L"true" : L"false");
    m += L",\"x\":" + std::to_wstring(r[0]) + L",\"y\":" + std::to_wstring(r[1]);
    m += L",\"w\":" + std::to_wstring(r[2]) + L",\"h\":" + std::to_wstring(r[3]) + L"}";
    ui_post_json(m.c_str());
}

static void cmd_list_assets(const std::wstring &json)
{
    int akind = SH_ASSET_MATERIAL;
    sh_webview_json::get_int(json, L"assetKind", &akind);
    ui_send_asset_list(akind);
}

static void cmd_asset_request(const std::wstring &json) { ui_asset_request(json); }
static void cmd_export_asset(const std::wstring &json) { ui_begin_export(json, false); }
static void cmd_export_asset_folder(const std::wstring &json) { ui_begin_export(json, true); }
static void cmd_request_preview(const std::wstring &json)
{
    std::wstring nm;
    sh_webview_json::get_string(json, L"name", nm);
    int asset_kind = -1;
    sh_webview_json::get_int(json, L"assetKind", &asset_kind);
    std::string n8 = sh_webview_json::to_utf8(nm);
    ui_request_preview(n8.c_str(), asset_kind);
}

static void cmd_cancel_preview(const std::wstring &) { ui_cancel_preview(); }

/* ---- Domain 6: Rawmap, navmesh and settings ---------------------------------------------------- */

static void cmd_rawmap_status(const std::wstring &) { ui_send_rawmap_status(L""); }
static void cmd_rawmap_load_pick(const std::wstring &) { ui_begin_pick(0); }
static void cmd_rawmap_save_now(const std::wstring &) { ui_rawmap_configure(nullptr, nullptr, 5, nullptr); }
static void cmd_rawmap_save_pick(const std::wstring &) { ui_begin_pick(1); }

static void cmd_rawmap_load_now(const std::wstring &)
{
    char *said = nullptr;
    int ok = (g_iface && g_iface->vtbl && g_iface->vtbl->rawmap_load_now)
        ? g_iface->vtbl->rawmap_load_now(g_iface, &said) : 0;
    std::string msg = ui_take(said);
    if (!ok && msg.empty()) msg = "Rawmap loading is unavailable.";
    ui_log(ok ? "rawmap load-now: accepted" : "rawmap load-now: refused");
    ui_send_rawmap_status(ok ? L"Opening as a new map -- Save will ask you to name it."
                              : sh_webview_json::escape_wide(msg.c_str()).c_str(), nullptr, !ok);
}

static void cmd_rawmap_keep_here(const std::wstring &json)
{
    int on = 0;
    sh_webview_json::get_int(json, L"on", &on);
    ui_rawmap_configure(nullptr, nullptr, on ? 3 : 4,
                        on ? L"Saves keep going to this file until you open another map."
                           : L"Saves go back to the default rawmap file.");
}

static void cmd_navmesh_state(const std::wstring &) { ui_send_navmesh_state(); }

static void cmd_navmesh_update(const std::wstring &)
{
    if (g_iface && g_iface->vtbl && g_iface->vtbl->navmesh_view)
        ui_free_text(g_iface->vtbl->navmesh_view(g_iface, 1));
    ui_send_navmesh_state();
}

static void cmd_settings_load(const std::wstring &)
{
    if (SH_IFACE_HAS_SLOT(g_iface, settings)) {
        sh_settings_call call = {};
        call.op = SH_SETTINGS_LOAD;
        if (g_iface->vtbl->settings(g_iface, &call) && call.out) {
            std::wstring payload = ui_widen(call.out);
            ui_free_text(call.out);
            if (!payload.empty() && payload.front() == L'{') {
                std::wstring m = L"{\"kind\":\"settingsState\",";
                m += payload.substr(1);
                ui_post_json(m.c_str());
            }
        } else {
            if (call.out) ui_free_text(call.out);
            ui_post_json(L"{\"kind\":\"settingsState\",\"mapOpen\":false,\"mapRenderUnlocked\":false,\"mapBoundsUnlocked\":false,\"mapSettings\":[],\"editorSettings\":[],\"logicNodeSchemas\":{},\"declComments\":{}}");
        }
    } else {
        bool map_open = false;
        if (SH_IFACE_HAS_SLOT(g_iface, module_prefab)) {
            sh_module_prefab_call call = {};
            call.op = SH_MODULE_PREFAB_STATE;
            if (g_iface->vtbl->module_prefab(g_iface, &call))
                map_open = call.map_open != 0;
        }
        std::wstring m = L"{\"kind\":\"settingsState\",\"mapOpen\":";
        m += map_open ? L"true" : L"false";
        m += L",\"mapRenderUnlocked\":false,\"mapBoundsUnlocked\":false,\"mapSettings\":[],\"editorSettings\":[],\"logicNodeSchemas\":{},\"declComments\":{}}";
        ui_post_json(m.c_str());
    }
}

static void cmd_settings_apply(const std::wstring &json)
{
    std::wstring scope, changes_w;
    sh_webview_json::get_string(json, L"scope", scope);
    sh_webview_json::get_string(json, L"changesJson", changes_w);
    std::string changes_utf8 = sh_webview_json::to_utf8(changes_w);
    bool ok = false;
    std::string err;
    if (SH_IFACE_HAS_SLOT(g_iface, settings) && !changes_utf8.empty()) {
        sh_settings_call call = {};
        call.op = SH_SETTINGS_APPLY;
        call.map_scope = (scope == L"map" || scope == L"declComments") ? 1 : 0;
        call.changes_json = changes_utf8.c_str();
        ok = g_iface->vtbl->settings(g_iface, &call) != 0;
        if (call.out) {
            err = call.out;
            ui_free_text(call.out);
        }
    } else if (changes_utf8.empty()) {
        ok = true;
    } else {
        err = "Settings bridge is unavailable.";
    }
    std::wstring m = L"{\"kind\":\"settingsApplyResult\",\"scope\":\"";
    m += sh_webview_json::escape_wide(sh_webview_json::to_utf8(scope).c_str());
    m += ok ? L"\",\"ok\":true" : L"\",\"ok\":false";
    if (!err.empty()) {
        m += L",\"error\":\"";
        m += sh_webview_json::escape_wide(err.c_str());
        m += L"\"";
    }
    m += L"}";
    ui_post_json(m.c_str());
}

/* ---- Domain 7: Feedback and crash reports ------------------------------------------------------ */

static void cmd_report_submit(const std::wstring &json) { ui_handle_report_submit(json); }
static void cmd_crash_submit(const std::wstring &json) { ui_handle_crash_submit(json); }
static void cmd_crash_dismiss(const std::wstring &) { ui_handle_crash_dismiss(); }

/* ---- Domain 8: Window chrome ------------------------------------------------------------------- */

static void cmd_win_min(const std::wstring &) { ShowWindow(g_hwnd, SW_MINIMIZE); }

static void cmd_win_max(const std::wstring &)
{
    ShowWindow(g_hwnd, IsZoomed(g_hwnd) ? SW_RESTORE : SW_MAXIMIZE);
    ui_post_window_state(g_hwnd);
}

static void cmd_win_state(const std::wstring &) { ui_post_window_state(g_hwnd); }

static void cmd_win_drag(const std::wstring &)
{
    ReleaseCapture();
    SendMessageW(g_hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
}

static void cmd_win_resize(const std::wstring &json)
{
    std::wstring dir;
    sh_webview_json::get_string(json, L"dir", dir);
    WPARAM ht = 0;
    if      (dir == L"l")  ht = HTLEFT;       else if (dir == L"r")  ht = HTRIGHT;
    else if (dir == L"t")  ht = HTTOP;        else if (dir == L"b")  ht = HTBOTTOM;
    else if (dir == L"tl") ht = HTTOPLEFT;    else if (dir == L"tr") ht = HTTOPRIGHT;
    else if (dir == L"bl") ht = HTBOTTOMLEFT; else if (dir == L"br") ht = HTBOTTOMRIGHT;
    if (ht) { ReleaseCapture(); SendMessageW(g_hwnd, WM_NCLBUTTONDOWN, ht, 0); }
}

/* ---- Command route table (81 routes, grouped by domain) ---------------------------------------- */

static const CmdRoute kCmdRoutes[] = {
    /* Entities, inspector, selection, stack, camera and sync */
    { L"perfList",             cmd_perf_list },
    { L"select",               cmd_select },
    { L"peekEntity",           cmd_peek_entity },
    { L"checkMapEntities",     cmd_check_map_entities },
    { L"setSync",              cmd_set_sync },
    { L"save",                 cmd_save },
    { L"delete",               cmd_delete },
    { L"selectInEditor",       cmd_select_in_editor },
    { L"deselect",             cmd_deselect },
    { L"setDisplayNames",      cmd_set_display_names },
    { L"newEntity",            cmd_new_entity },
    { L"flyTo",                cmd_fly_to },
    { L"pushStack",            cmd_push_stack },
    { L"clearStack",           cmd_clear_stack },
    { L"camLock",              cmd_cam_lock },
    { L"camSet",               cmd_cam_set },

    /* Timelines and catalog / decl metadata */
    { L"openTimeline",         cmd_open_timeline },
    { L"resolveEntityInherit", cmd_resolve_entity_inherit },
    { L"saveTimeline",         cmd_save_timeline },
    { L"tlUseSelection",       cmd_tl_use_selection },
    { L"enumInherits",         cmd_enum_inherits },
    { L"enumClasses",          cmd_enum_classes },
    { L"enumEvents",           cmd_enum_events },
    { L"enumEventDocs",        cmd_enum_event_docs },
    { L"enumEntityAssets",     cmd_enum_entity_assets },
    { L"enumArgResclass",      cmd_enum_arg_resclass },
    { L"lookupDesc",           cmd_lookup_desc },

    /* Prefabs, folders, budget and 3D preview */
    { L"listPrefabs",          cmd_list_prefabs },
    { L"selectPrefab",         cmd_select_prefab },
    { L"budgetTable",          cmd_budget_table },
    { L"budgetUsage",          cmd_budget_usage },
    { L"resolvePrefabModel",   cmd_resolve_prefab_model },
    { L"requestPrefabMesh",    cmd_request_prefab_mesh },
    { L"savePrefabMeta",       cmd_save_prefab_meta },
    { L"createPrefab",         cmd_create_prefab },
    { L"createModulePrefab",   cmd_create_module_prefab },
    { L"deletePrefab",         cmd_delete_prefab },
    { L"deletePrefabs",        cmd_delete_prefabs },
    { L"renamePrefab",         cmd_rename_prefab },
    { L"loadPrefab",           cmd_load_prefab },
    { L"createFolder",         cmd_create_folder },
    { L"renameFolder",         cmd_rename_folder },
    { L"deleteFolder",         cmd_delete_folder },
    { L"movePrefabToFolder",   cmd_move_prefab },
    { L"movePrefabs",          cmd_move_prefabs },
    { L"exportPrefab",         cmd_export_prefab },
    { L"importPrefab",         cmd_import_prefab },

    /* Mods */
    { L"modsWatch",            cmd_mods_watch },
    { L"modsList",             cmd_mods_list },
    { L"modsScripts",          cmd_mods_scripts },
    { L"modsAction",           cmd_mods_action },
    { L"modsWorkshopPickImages", cmd_mods_workshop_pick_images },

    /* Assets, Workbench, previews and audio */
    { L"placeModuleAsset",     cmd_place_module_asset },
    { L"soundSession",         cmd_sound_session },
    { L"soundPreview",         cmd_sound_preview },
    { L"soundPreviewParams",   cmd_sound_preview_params },
    { L"materialRect",         cmd_material_rect },
    { L"listAssets",           cmd_list_assets },
    { L"assetRequest",         cmd_asset_request },
    { L"explorerLook",         ui_explorer_look },
    { L"exportAsset",          cmd_export_asset },
    { L"exportAssetFolder",    cmd_export_asset_folder },
    { L"requestPreview",       cmd_request_preview },
    { L"cancelPreview",        cmd_cancel_preview },

    /* Rawmap, navmesh and settings */
    { L"rawmapStatus",         cmd_rawmap_status },
    { L"rawmapLoadPick",       cmd_rawmap_load_pick },
    { L"rawmapSaveNow",        cmd_rawmap_save_now },
    { L"rawmapSavePick",       cmd_rawmap_save_pick },
    { L"rawmapLoadNow",        cmd_rawmap_load_now },
    { L"rawmapKeepHere",       cmd_rawmap_keep_here },
    { L"navmeshState",         cmd_navmesh_state },
    { L"navmeshUpdate",        cmd_navmesh_update },
    { L"settingsLoad",         cmd_settings_load },
    { L"settingsApply",        cmd_settings_apply },

    /* Feedback and crash reports */
    { L"reportSubmit",         cmd_report_submit },
    { L"crashSubmit",          cmd_crash_submit },
    { L"crashDismiss",         cmd_crash_dismiss },

    /* Window chrome */
    { L"winMin",               cmd_win_min },
    { L"winMax",               cmd_win_max },
    { L"winState",             cmd_win_state },
    { L"winDrag",              cmd_win_drag },
    { L"winResize",            cmd_win_resize }
};

void ui_dispatch_command(const std::wstring &cmd, const std::wstring &json)
{
    static const std::unordered_map<std::wstring, UiCmdHandler> kLookup = []() {
        std::unordered_map<std::wstring, UiCmdHandler> m;
        m.reserve(_countof(kCmdRoutes) * 2);
        for (const CmdRoute &r : kCmdRoutes) m.emplace(r.cmd, r.handler);
        return m;
    }();
    auto it = kLookup.find(cmd);
    if (it != kLookup.end()) it->second(json);
}
