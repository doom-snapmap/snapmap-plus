/* Asset browser catalog, Asset Workbench worker, previews, audio preview, and generated catalogs. */
#include "webview_state.h"

#include <cstdio>
#include <map>
#include <memory>
#include <utility>

#include "../sh_entity_asset_lists.h"
#include "../sh_entity_desc.h"
#include "../sh_event_catalog.h"
#include "../sh_event_docs.h"

/* ---- Asset previews ---------------------------------------------------------------------------- */

/* Auto-reset handles live as long as their workers. Only the UI thread
 * updates the selection or sends WebView messages. */
HANDLE g_preview_completion, g_asset_completion;
static std::string g_preview_name;
void ui_deliver_preview()
{
    if (!g_webview || g_preview_name.empty()) return;
    std::string name;
    name.swap(g_preview_name);
    std::string uri, reason;
    if (g_iface && g_iface->vtbl && g_iface->vtbl->get_preview) uri = ui_take(g_iface->vtbl->get_preview(g_iface));
    if (uri.empty() && SH_IFACE_HAS_SLOT(g_iface, preview_failure))
        reason = ui_take(g_iface->vtbl->preview_failure(g_iface));
    std::wstring json = L"{\"kind\":\"previewImage\",\"ok\":";
    json += uri.empty() ? L"false" : L"true";
    json += L",\"reason\":\""; json += sh_webview_json::escape_wide(reason.c_str()); json += L"\"";
    json += L",\"uri\":\"";
    json += sh_webview_json::escape_wide(uri.c_str());
    json += L"\",\"name\":\"";
    json += sh_webview_json::escape_wide(name.c_str());
    json += L"\"}";
    ui_post_json(json.c_str());
}

/* Queue preview decoding on the backend worker. Publication wakes the window. */
void ui_request_preview(const char *name, int asset_kind)
{
    if (!g_webview) return;
    int ok = 0;
    if (!g_preview_completion && SH_IFACE_HAS_SLOT(g_iface, preview_event))
        g_preview_completion = (HANDLE)g_iface->vtbl->preview_event(g_iface);
    if (g_preview_completion && g_iface && g_iface->vtbl && g_iface->vtbl->request_preview && name && *name) {
        std::string request_name;
        const char *request = name;
        if (asset_kind == SH_ASSET_IMAGE) {
            request_name = SH_PREVIEW_IMAGE_ROUTE_PREFIX;
            request_name += name;
            request = request_name.c_str();
        }
        ok = g_iface->vtbl->request_preview(g_iface, request);
        if (ok) g_preview_name = name;
    }

    std::wstring json = L"{\"kind\":\"previewRequested\",\"ok\":";
    json += ok ? L"true" : L"false";
    json += L",\"name\":\"";
    json += sh_webview_json::escape_wide(name ? name : "");
    json += L"\"}";
    ui_post_json(json.c_str());
}

void ui_cancel_preview()
{
    g_preview_name.clear();
    if (g_iface && g_iface->vtbl && g_iface->vtbl->request_preview)
        g_iface->vtbl->request_preview(g_iface, "");
}

/* ---- Asset catalog list ------------------------------------------------------------------------ */

/* One kind's whole catalog in one response for the page's cache (SnapMap + Campaign sources). */
static std::wstring ui_asset_list_json(int kind)
{
    std::string all, campaign;
    int total = 0;
    if (g_iface && g_iface->vtbl && g_iface->vtbl->list_assets) {
        int base_kind = kind & SH_ASSET_KIND_MASK;
        /* Pseudo and qualifier kinds are one name set, not a per-source catalog. */
        if (base_kind == SH_ASSET_VTONLY || base_kind == SH_ASSET_SNDBANK ||
            base_kind == SH_ASSET_LIGHTATLAS || base_kind == SH_ASSET_PARTMESH) {
            all = ui_take(g_iface->vtbl->list_assets(g_iface, kind));
        } else {
            all = ui_take(g_iface->vtbl->list_assets(g_iface, base_kind | SH_ASSET_FLAG_SNAPMAP));
            campaign = ui_take(g_iface->vtbl->list_assets(g_iface, base_kind | SH_ASSET_FLAG_CAMPAIGN));
        }
        for (char c : all) total += c == '\n';
        for (char c : campaign) total += c == '\n';
    }
    std::wstring json = L"{\"kind\":\"assetList\",\"assetKind\":";
    json += std::to_wstring(kind);
    json += L",\"count\":";
    json += std::to_wstring(total);
    json += L",\"names\":\"";
    json += sh_webview_json::escape_wide(all.c_str());
    if (!campaign.empty()) {
        json += L"\",\"campaignNames\":\"";
        json += sh_webview_json::escape_wide(campaign.c_str());
    }
    json += L"\"}";
    return json;
}

/* ---- Asset Workbench worker -------------------------------------------------------------------- */

/* Asset Workbench requests (assetRequest -> assetResult). Decl text and stage actions read and decode installed
 * archive records, which can take a moment, so one worker thread runs them in arrival order and the think loop
 * posts each answer. The assets slot touches no engine state. At most ASSET_QUEUE_MAX wait; a newer request
 * supersedes the oldest waiting one, which is answered at once. */
enum {
    UI_ASSET_REPLY_WORKBENCH = 0,
    UI_ASSET_REPLY_PLACEMENT = 1,
    UI_ASSET_REPLY_MAT_DIMS  = 2,
    UI_ASSET_REPLY_LIST      = 3
};

struct UiAssetJob {
    int id = 0, op = 0, kind = 0;
    int custom_reply = UI_ASSET_REPLY_WORKBENCH;
    std::string name, stage, action, args;
    bool ok = false;
    std::string out;
    std::string operation;
    std::wstring catalog;
    std::shared_ptr<LONG> cancelled;
    std::shared_ptr<unsigned char> binary;
    size_t bytes = 0;
};
#define ASSET_QUEUE_MAX 16
static SRWLOCK g_asset_lock = SRWLOCK_INIT;
struct UiAssetLane {
    std::vector<UiAssetJob> queue;
    bool running = false;
    CONDITION_VARIABLE work = CONDITION_VARIABLE_INIT;
};
/* Long world reads and folder dialogs never hold up ordinary previews. Each lane is serial. */
static UiAssetLane g_previews, g_explorer;
static std::shared_ptr<LONG> g_explorer_cancel;  /* issued on the UI thread */
static int g_explorer_session;

/* Some WebView2 hosts deny DOM pointer lock. One foreground viewport gesture
 * requests one relative delta. Nothing runs on a timer or captures the desktop. */
void ui_explorer_look(const std::wstring &json)
{
    int session = 0, id = 0, start = 0;
    sh_webview_json::get_int(json, L"session", &session);
    sh_webview_json::get_int(json, L"id", &id);
    sh_webview_json::get_int(json, L"start", &start);
    RECT client = {};
    POINT cursor = {};
    bool ok = session && session == g_explorer_session && g_hwnd && g_hwnd == GetForegroundWindow()
           && !IsIconic(g_hwnd) && GetClientRect(g_hwnd, &client) && GetCursorPos(&cursor)
           && ScreenToClient(g_hwnd, &cursor) && PtInRect(&client, cursor);
    POINT center = {client.right / 2, client.bottom / 2};
    LONG dx = cursor.x - center.x, dy = cursor.y - center.y;
    if (ok && (dx || dy))
        ok = ClientToScreen(g_hwnd, &center) && g_hwnd == GetForegroundWindow() && SetCursorPos(center.x, center.y);
    std::wstring reply = L"{\"kind\":\"explorerLook\",\"session\":" + std::to_wstring(session)
        + L",\"id\":" + std::to_wstring(id) + L",\"ok\":" + (ok ? L"true" : L"false")
        + L",\"dx\":" + std::to_wstring(start || !ok ? 0 : dx)
        + L",\"dy\":" + std::to_wstring(start || !ok ? 0 : dy) + L"}";
    ui_post_json(reply.c_str());
}
static std::vector<UiAssetJob> g_asset_done;  /* both lanes and completions use g_asset_lock */

static const wchar_t *ui_asset_op_name(int op)
{
    if (op == SH_ASSETS_EXPLORER) return L"explore";
    return op == SH_ASSETS_DECL_TEXT ? L"declText" : op == SH_ASSETS_INSPECT ? L"inspect" : L"stages";
}

static void ui_post_asset_result(const UiAssetJob &job)
{
    if (job.custom_reply == UI_ASSET_REPLY_LIST) {
        /* A failed worker launch must not leave a kind pending in the page. */
        if (job.catalog.empty()) ui_post_json(ui_asset_list_json(job.kind).c_str());
        else ui_post_json(job.catalog.c_str());
        return;
    }
    if (job.custom_reply == UI_ASSET_REPLY_PLACEMENT || job.custom_reply == UI_ASSET_REPLY_MAT_DIMS) {
        const wchar_t *kind_name = job.custom_reply == UI_ASSET_REPLY_PLACEMENT
                                   ? L"modelPlacementInfoResult" : L"materialDimsResult";
        std::wstring m = L"{\"kind\":\"";
        m += kind_name;
        m += L"\",\"name\":\"";
        m += sh_webview_json::escape_wide(job.name.c_str());
        if (job.ok && !job.out.empty()) {
            m += L"\",\"ok\":true,\"data\":";
            m += ui_widen(job.out.c_str());
            m += L"}";
        } else {
            m += L"\",\"ok\":false}";
        }
        ui_post_json(m.c_str());
        return;
    }
    std::wstring m = L"{\"kind\":\"assetResult\",\"id\":";
    m += std::to_wstring(job.id);
    m += L",\"op\":\"";
    m += ui_asset_op_name(job.op);
    if (job.ok && !job.out.empty()) {
        m += L"\",\"ok\":true,\"data\":";
        m += ui_widen(job.out.c_str());
        m += L"}";
        if (job.binary && job.bytes) {
            if (ui_post_shared(job.binary.get(), job.bytes, m)) return;
            /* Older WebView2 versions accept the same bounded batch as base64. */
            m.pop_back();
            m += L",\"encoded\":\"";
            m += ui_widen(ui_base64_encode(job.binary.get(), job.bytes).c_str());
            m += L"\"}";
        }
    } else {
        m += L"\",\"ok\":false,\"error\":\"";
        m += sh_webview_json::escape_wide(job.out.empty() ? "The request failed." : job.out.c_str());
        m += L"\"}";
    }
    ui_post_json(m.c_str());
}

static void ui_read_asset(UiAssetJob &job)
{
    if (job.custom_reply == UI_ASSET_REPLY_LIST) {
        job.catalog = ui_asset_list_json(job.kind);
        return;
    }
    sh_assets_explorer_call ex = {};
    sh_assets_call &call = ex.base;
    if (job.cancelled && InterlockedCompareExchange(job.cancelled.get(), 0, 0)) {
        job.out = "The viewer was closed.";
        return;
    }
    ex.cancelled = job.cancelled.get();
    std::string dir;
    if (job.op == SH_ASSETS_EXPLORER && job.action == "exploreOutput" &&
        (job.operation == "bmodel" || job.operation == "obj" || job.operation == "glb")) {
        if (!ui_explorer_folder(dir, job.out)) return;
        ex.export_dir = dir.c_str();
    }
    call.op = job.op;
    call.kind = job.kind;
    call.name = job.name.c_str();
    call.stage = job.stage.c_str();
    call.action = job.action.c_str();
    call.args = job.args.empty() ? nullptr : job.args.c_str();
    job.ok = g_iface->vtbl->assets(g_iface, &call) != 0;
    job.out = call.out ? call.out : "";
    ui_free_text(call.out);
    if (ex.binary) {
        job.binary.reset(static_cast<unsigned char *>(ex.binary), ui_free_text);
        job.bytes = ex.bytes;
    }
}

static DWORD WINAPI asset_thread(LPVOID arg)
{
    UiAssetLane &lane = *static_cast<UiAssetLane *>(arg);
    bool streaming = false;
    if (&lane == &g_explorer) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for (;;) {
        UiAssetJob job;
        AcquireSRWLockExclusive(&g_asset_lock);
        /* Reuse the worker between camera updates without a polling timer. */
        if (streaming && lane.queue.empty())
            SleepConditionVariableSRW(&lane.work, &g_asset_lock, 1500, 0);
        if (lane.queue.empty()) {
            lane.running = false;
            ReleaseSRWLockExclusive(&g_asset_lock);
            return 0;
        }
        job = std::move(lane.queue.front());
        lane.queue.erase(lane.queue.begin());
        ReleaseSRWLockExclusive(&g_asset_lock);
        streaming = &lane == &g_explorer && job.operation != "close";
        ui_read_asset(job);

        AcquireSRWLockExclusive(&g_asset_lock);
        g_asset_done.push_back(std::move(job));
        if (g_asset_done.size() == 1) SetEvent(g_asset_completion);
        ReleaseSRWLockExclusive(&g_asset_lock);
    }
}

static void ui_enqueue_asset_job(UiAssetJob job)
{
    if (!g_asset_completion) g_asset_completion = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    bool list = job.custom_reply == UI_ASSET_REPLY_LIST;
    if (!g_asset_completion || (list ? !SH_IFACE_HAS_SLOT(g_iface, list_assets)
                                     : !job.op || !SH_IFACE_HAS_SLOT(g_iface, assets))) {
        job.out = job.op ? "This build of Snapmap+ cannot read assets here." : "This Workbench request is not supported.";
        ui_post_asset_result(job);
        return;
    }
    UiAssetJob dropped;
    bool drop = false, start = false;
    UiAssetLane &lane = job.op == SH_ASSETS_EXPLORER ? g_explorer : g_previews;
    AcquireSRWLockExclusive(&g_asset_lock);
    if (lane.queue.size() >= ASSET_QUEUE_MAX) {
        auto it = lane.queue.begin();
        if (&lane == &g_previews) {
            while (it != lane.queue.end() && it->custom_reply == UI_ASSET_REPLY_LIST) ++it;
        } else {
            while (it != lane.queue.end() && it->operation != "view" && it->operation != "chunk"
                   && it->operation != "hit") ++it;
        }
        if (it == lane.queue.end() && job.operation != "close") {
            ReleaseSRWLockExclusive(&g_asset_lock);
            job.out = "Wait for the previous edit to finish.";
            ui_post_asset_result(job);
            return;
        }
        if (it == lane.queue.end()) it = lane.queue.begin();
        dropped = std::move(*it);
        lane.queue.erase(it);
        drop = true;
    }
    lane.queue.push_back(std::move(job));
    if (!lane.running) start = lane.running = true;
    else WakeConditionVariable(&lane.work);
    ReleaseSRWLockExclusive(&g_asset_lock);
    if (drop) {
        dropped.ok = false;
        dropped.out = "A newer request replaced this one.";
        ui_post_asset_result(dropped);
    }
    if (start) {
        HANDLE h = CreateThread(nullptr, 0, asset_thread, &lane, 0, nullptr);
        if (h) { CloseHandle(h); return; }
        /* No worker: answer everything waiting so the page never waits on it. */
        std::vector<UiAssetJob> waiting;
        AcquireSRWLockExclusive(&g_asset_lock);
        waiting.swap(lane.queue);
        lane.running = false;
        ReleaseSRWLockExclusive(&g_asset_lock);
        for (UiAssetJob &w : waiting) { w.ok = false; w.out = "Snapmap+ could not start reading this asset."; ui_post_asset_result(w); }
    }
}

/* The first catalog request also builds the resource index. Keep both the
 * archive reads and the large JSON conversion off the WebView thread. */
void ui_send_asset_list(int kind)
{
    if (!g_webview) return;
    UiAssetJob job;
    job.custom_reply = UI_ASSET_REPLY_LIST;
    job.kind = kind;
    ui_enqueue_asset_job(std::move(job));
}

void ui_asset_request(const std::wstring &json)
{
    UiAssetJob job;
    std::wstring op, name, stage, action, args;
    sh_webview_json::get_int(json, L"id", &job.id);
    sh_webview_json::get_string(json, L"op", op);
    job.op = op == L"declText" ? SH_ASSETS_DECL_TEXT : op == L"inspect" ? SH_ASSETS_INSPECT
           : op == L"stages" ? SH_ASSETS_STAGES : 0;
    sh_webview_json::get_int(json, L"assetKind", &job.kind);
    sh_webview_json::get_string(json, L"name", name);
    sh_webview_json::get_string(json, L"stage", stage);
    sh_webview_json::get_string(json, L"action", action);
    sh_webview_json::get_string(json, L"args", args);
    job.name = sh_webview_json::to_utf8(name);
    job.stage = sh_webview_json::to_utf8(stage);
    job.action = sh_webview_json::to_utf8(action);
    job.args = sh_webview_json::to_utf8(args);
    if (job.op == SH_ASSETS_INSPECT && stage == L"model" && (action == L"explore" || action == L"exploreOutput")) {
        std::wstring operation;
        sh_webview_json::get_string(args, L"op", operation);
        job.operation = sh_webview_json::to_utf8(operation);
        job.op = SH_ASSETS_EXPLORER;
        int session = 0;
        sh_webview_json::get_int(args, L"session", &session);
        if (action == L"explore" && (operation == L"open" ||
            (operation == L"close" && session == g_explorer_session))) {
            if (g_explorer_cancel) InterlockedExchange(g_explorer_cancel.get(), 1);
            g_explorer_cancel.reset();
            g_explorer_session = 0;
            if (operation == L"open") {
                g_explorer_session = session;
                g_explorer_cancel = std::make_shared<LONG>(0);
            }
        }
        if (session == g_explorer_session && operation != L"close") job.cancelled = g_explorer_cancel;
    }
    ui_enqueue_asset_job(std::move(job));
}

void ui_model_placement_info(const std::wstring &json)
{
    UiAssetJob job;
    std::wstring name;
    job.op = SH_ASSETS_INSPECT;
    job.custom_reply = UI_ASSET_REPLY_PLACEMENT;
    job.kind = SH_ASSET_MODEL;
    sh_webview_json::get_int(json, L"assetKind", &job.kind);
    sh_webview_json::get_string(json, L"name", name);
    job.name = sh_webview_json::to_utf8(name);
    job.stage = "model";
    job.action = "placement_info";
    if (job.name.empty()) return;
    ui_enqueue_asset_job(std::move(job));
}

void ui_material_dims(const std::wstring &json)
{
    std::wstring name;
    int kind = SH_ASSET_MATERIAL;
    sh_webview_json::get_int(json, L"assetKind", &kind);
    sh_webview_json::get_string(json, L"name", name);
    std::string n8 = sh_webview_json::to_utf8(name);
    if (n8.empty()) return;
    UiAssetJob job;
    int r[4] = { 0, 0, 0, 0 };
    if (g_iface && g_iface->vtbl && g_iface->vtbl->material_rect &&
        g_iface->vtbl->material_rect(g_iface, n8.c_str(), r) && r[2] > 0 && r[3] > 0) {
        job.args = "{\"atlasWidth\":" + std::to_string(r[2]) + ",\"atlasHeight\":" + std::to_string(r[3]) + "}";
    }
    job.op = SH_ASSETS_INSPECT;
    job.custom_reply = UI_ASSET_REPLY_MAT_DIMS;
    job.kind = kind;
    job.name = std::move(n8);
    job.stage = "model";
    job.action = "material_dims";
    ui_enqueue_asset_job(std::move(job));
}

/* Finished Workbench requests, posted from the UI thread. */
void ui_deliver_assets()
{
    std::vector<UiAssetJob> done;
    AcquireSRWLockExclusive(&g_asset_lock);
    done.swap(g_asset_done);
    ReleaseSRWLockExclusive(&g_asset_lock);
    for (const UiAssetJob &job : done) ui_post_asset_result(job);
}

/* ---- Sound preview ----------------------------------------------------------------------------- */

static float g_sound_preview_volume = 1.0f;
static float g_sound_preview_speed = 1.0f;

static int ui_sound_preview_seh(const char *n)
{
    __try { return g_iface->vtbl->sound_preview(g_iface, n); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

void ui_exec_sound_session(int on)
{
    if (!g_iface || !g_iface->vtbl || !g_iface->vtbl->sound_session) return;
    __try { g_iface->vtbl->sound_session(g_iface, on); }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}

void ui_exec_sound_params(bool has_vol, float vol, bool has_spd, float spd)
{
    if (has_vol) g_sound_preview_volume = vol;
    if (has_spd) g_sound_preview_speed = spd;
    if (!SH_IFACE_HAS_SLOT(g_iface, sound_params)) return;
    __try { g_iface->vtbl->sound_params(g_iface, g_sound_preview_volume, g_sound_preview_speed); }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}

void ui_exec_sound_preview(const std::string &name, int seq, bool has_vol, float vol, bool has_spd, float spd)
{
    if (has_vol || has_spd) ui_exec_sound_params(has_vol, vol, has_spd, spd);
    int result = 0;
    std::string reason;
    if (!g_iface || !g_iface->vtbl || !g_iface->vtbl->sound_preview) {
        ui_log("sound-preview: ABORT (iface/slot missing -- backend too old?)");
    } else {
        const char *n = name.empty() ? nullptr : name.c_str();
        result = ui_sound_preview_seh(n);
        if (!result && n && SH_IFACE_HAS_SLOT(g_iface, sound_refusal))
            reason = ui_take(g_iface->vtbl->sound_refusal(g_iface));
    }
    std::wstring m = L"{\"kind\":\"soundPreviewResult\",\"playing\":";
    m += (result ? L"true" : L"false");
    m += L",\"seq\":"; m += std::to_wstring(seq);
    m += L",\"name\":\""; m += sh_webview_json::escape_wide(name.c_str());
    m += L"\",\"reason\":\""; m += sh_webview_json::escape_wide(reason.c_str()); m += L"\"}";
    ui_post_json(m.c_str());
}

/* ---- Generated catalogs and enum queries ------------------------------------------------------- */

static char *ui_run_enum(int classes, const char *inherit)
{
    char *out = nullptr;
    int count = 0;
    __try {
        if (g_iface && g_iface->vtbl) {
            if (classes) { if (g_iface->vtbl->enum_valid_classes) g_iface->vtbl->enum_valid_classes(g_iface, inherit ? inherit : "", &out, &count); }
            else         { if (g_iface->vtbl->enum_inherits)      g_iface->vtbl->enum_inherits(g_iface, &out, &count); }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { out = nullptr; }
    return out;
}

static void ui_post_names(std::wstring &json, const std::vector<std::string> &names)
{
    for (size_t i = 0; i < names.size(); i++) {
        if (i) json += L",";
        json += L"\""; json += sh_webview_json::escape_wide(names[i].c_str()); json += L"\"";
    }
    json += L"]}";
    ui_post_json(json.c_str());
}

void ui_send_enum(int classes, const char *inherit)
{
    if (!g_webview) return;
    std::vector<std::string> names = ui_take_packed(ui_run_enum(classes, inherit));
    std::wstring json = classes ? L"{\"kind\":\"classes\",\"inherit\":\"" : L"{\"kind\":\"inherits\"";
    if (classes) { json += sh_webview_json::escape_wide(inherit ? inherit : ""); json += L"\""; }
    json += L",\"items\":[";
    ui_post_names(json, names);
}

static char *ui_run_arg_resclass(const char *resClass)
{
    char *out = nullptr;
    int count = 0;
    __try {
        if (g_iface && g_iface->vtbl && g_iface->vtbl->enum_decls_of_resclass && resClass && resClass[0])
            g_iface->vtbl->enum_decls_of_resclass(g_iface, resClass, &out, &count);
    } __except (EXCEPTION_EXECUTE_HANDLER) { out = nullptr; }
    return out;
}

void ui_send_arg_resclass(const char *resClass)
{
    if (!g_webview) return;
    std::vector<std::string> names = ui_take_packed(ui_run_arg_resclass(resClass));
    std::wstring json = L"{\"kind\":\"argResclass\",\"resClass\":\""; json += sh_webview_json::escape_wide(resClass ? resClass : ""); json += L"\",\"items\":[";
    ui_post_names(json, names);
}

static std::string ui_ascii_lower(const std::string &s)
{
    std::string out = s;
    for (size_t i = 0; i < out.size(); i++) {
        unsigned char c = (unsigned char)out[i];
        if (c >= 'A' && c <= 'Z') out[i] = (char)(c + ('a' - 'A'));
    }
    return out;
}

static const ShEntDesc *ui_lookup_desc(const std::string &name, const char *kind)
{
    static std::map<std::string, const ShEntDesc *> *exact_idx = nullptr;
    static std::map<std::string, const ShEntDesc *> *lower_idx = nullptr;
    if (!exact_idx) {
        exact_idx = new std::map<std::string, const ShEntDesc *>();
        lower_idx = new std::map<std::string, const ShEntDesc *>();
        for (int i = 0; i < SH_ENTITY_DESCS_N; i++) {
            const ShEntDesc *d = &SH_ENTITY_DESCS[i];
            std::string k = std::string(d->kind ? d->kind : "") + "\n" + (d->name ? d->name : "");
            (*exact_idx)[k] = d;
            (*lower_idx)[ui_ascii_lower(k)] = d;
        }
    }
    if (name.empty()) return nullptr;
    std::string key = std::string(kind ? kind : "") + "\n" + name;
    auto it = exact_idx->find(key);
    if (it != exact_idx->end()) return it->second;
    auto lit = lower_idx->find(ui_ascii_lower(key));
    return lit == lower_idx->end() ? nullptr : lit->second;
}

static void ui_json_desc_obj(std::wstring &json, const ShEntDesc *d)
{
    if (!d || !d->summary[0]) { json += L"null"; return; }
    json += L"{\"summary\":\""; json += sh_webview_json::escape_wide(d->summary); json += L"\"}";
}

void ui_send_desc(const char *inherit, const char *classname)
{
    if (!g_webview) return;
    std::wstring json = L"{\"kind\":\"desc\",\"inherit\":";
    ui_json_desc_obj(json, ui_lookup_desc(inherit ? inherit : "", "inherit"));
    json += L",\"class\":";
    ui_json_desc_obj(json, ui_lookup_desc(classname ? classname : "", "class"));
    json += L"}";
    ui_post_json(json.c_str());
}

void ui_send_events()
{
    if (!g_webview) return;
    std::wstring json; json.reserve((size_t)SH_EVENT_CATALOG_N * 96 + 32);
    json = L"{\"kind\":\"events\",\"items\":[";
    for (int i = 0; i < SH_EVENT_CATALOG_N; i++) {
        if (i) json += L",";
        const ShEvtDef &d = SH_EVENT_CATALOG[i];
        json += L"{\"name\":\""; json += sh_webview_json::escape_wide(d.name); json += L"\",\"args\":[";
        for (int a = 0; a < d.argc; a++) {
            if (a) json += L",";
            const ShEvtArg &arg = d.args[a];
            json += L"{\"name\":\""; json += sh_webview_json::escape_wide(arg.name ? arg.name : ""); json += L"\"";
            json += L",\"type\":\""; json += sh_webview_json::escape_wide(arg.type ? arg.type : ""); json += L"\"}";
        }
        json += L"]}";
    }
    json += L"]}";
    ui_post_json(json.c_str());
}

void ui_send_event_docs()
{
    if (!g_webview) return;
    std::wstring json; json.reserve((size_t)SH_EVENT_DOCS_N * 192 + 32);
    json = L"{\"kind\":\"eventDocs\",\"items\":[";
    for (int i = 0; i < SH_EVENT_DOCS_N; i++) {
        if (i) json += L",";
        const ShEvtDoc &d = SH_EVENT_DOCS[i];
        json += L"{\"name\":\""; json += sh_webview_json::escape_wide(d.name ? d.name : ""); json += L"\"";
        json += L",\"summary\":\""; json += sh_webview_json::escape_wide(d.summary); json += L"\"";
        json += L",\"args\":[";
        for (int a = 0; a < d.nArgs; a++) {
            if (a) json += L",";
            const ShEvtArgDoc &ad = d.args[a];
            json += L"{\"name\":\""; json += sh_webview_json::escape_wide(ad.name ? ad.name : ""); json += L"\"";
            json += L",\"desc\":\""; json += sh_webview_json::escape_wide(ad.desc); json += L"\"}";
        }
        json += L"]}";
    }
    json += L"]}";
    ui_post_json(json.c_str());
}

static void ui_json_asset_items(std::wstring &json, const ShAssetItem *items, int n)
{
    json += L"[";
    for (int i = 0; i < n; i++) {
        if (i) json += L",";
        json += L"{\"display\":\""; json += sh_webview_json::escape_wide(items[i].display ? items[i].display : ""); json += L"\"";
        json += L",\"value\":\"";   json += sh_webview_json::escape_wide(items[i].value   ? items[i].value   : ""); json += L"\"}";
    }
    json += L"]";
}

void ui_send_entity_assets()
{
    if (!g_webview) return;
    std::wstring json; json.reserve((size_t)SH_ENTITY_ASSETS_N * 512 + 32);
    json = L"{\"kind\":\"entityAssets\",\"items\":[";
    for (int i = 0; i < SH_ENTITY_ASSETS_N; i++) {
        if (i) json += L",";
        const ShEntityAssets &ea = SH_ENTITY_ASSETS[i];
        json += L"{\"slug\":\""; json += sh_webview_json::escape_wide(ea.slug ? ea.slug : ""); json += L"\"";
        json += L",\"models\":";    ui_json_asset_items(json, ea.models,    ea.nModels);
        json += L",\"animWeb\":";   ui_json_asset_items(json, ea.animWeb,   ea.nAnimWeb);
        json += L",\"md6Anim\":";   ui_json_asset_items(json, ea.md6Anim,   ea.nMd6Anim);
        json += L",\"animAlias\":"; ui_json_asset_items(json, ea.animAlias, ea.nAnimAlias);
        json += L",\"tagName\":";   ui_json_asset_items(json, ea.tagName,   ea.nTagName);
        json += L"}";
    }
    json += L"]}";
    ui_post_json(json.c_str());
}
