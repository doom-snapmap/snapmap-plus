/* Asset browser catalog, Asset Workbench worker, previews, pins, audio preview, and generated catalogs. */
#include "webview_state.h"

#include <cstdio>
#include <map>
#include <utility>

#include "../sh_entity_asset_lists.h"
#include "../sh_entity_desc.h"
#include "../sh_event_catalog.h"
#include "../sh_event_docs.h"

/* ---- Asset pins (pinned.json) ------------------------------------------------------------------ */

static std::wstring ui_pins_path()
{
    std::wstring dir = ui_data_dir();
    return dir.empty() ? dir : dir + L"\\pinned.json";
}

void ui_send_pins()
{
    std::string data;
    std::wstring path = ui_pins_path();
    if (!path.empty()) {
        FILE *f = nullptr;
        if (_wfopen_s(&f, path.c_str(), L"rb") == 0 && f) {
            char buf[4096]; size_t r;
            while ((r = fread(buf, 1, sizeof buf, f)) > 0) data.append(buf, r);
            fclose(f);
        }
    }
    /* Escape file contents as a string so malformed JSON cannot break the envelope. */
    std::wstring m = L"{\"kind\":\"pins\",\"doc\":\"";
    m += sh_webview_json::escape_wide(data.c_str());
    m += L"\"}";
    ui_post_json(m.c_str());
}

/* Replace the full pin document via a temporary file and atomic move. */
void ui_save_pins(const std::string &doc)
{
    std::wstring path = ui_pins_path();
    if (path.empty()) return;
    std::wstring tmp = path + L".tmp";
    FILE *f = nullptr;
    if (_wfopen_s(&f, tmp.c_str(), L"wb") != 0 || !f) { ui_log("pins: could not open the temp file"); return; }
    size_t w = doc.empty() ? 0 : fwrite(doc.data(), 1, doc.size(), f);
    if (fclose(f) != 0) w = 0;
    if (w != doc.size()) { DeleteFileW(tmp.c_str()); ui_log("pins: short write, kept the previous file"); return; }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(tmp.c_str());
        ui_log("pins: could not replace pinned.json");
    }
}

/* ---- Asset previews ---------------------------------------------------------------------------- */

/* Fetch the latest worker-published PNG data URI. Probe its size before copying;
 * no rendering or engine access occurs here. */
void ui_send_preview(const char *name)
{
    if (!g_webview) return;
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
    json += sh_webview_json::escape_wide(name ? name : "");
    json += L"\"}";
    ui_post_json(json.c_str());
}

/* Queue preview decoding on the backend worker. The page polls for publication. */
void ui_request_preview(const char *name, int asset_kind)
{
    if (!g_webview) return;
    int ok = 0;
    if (g_iface && g_iface->vtbl && g_iface->vtbl->request_preview && name && *name) {
        std::string request_name;
        const char *request = name;
        if (asset_kind == SH_ASSET_IMAGE) {
            request_name = SH_PREVIEW_IMAGE_ROUTE_PREFIX;
            request_name += name;
            request = request_name.c_str();
        }
        ok = g_iface->vtbl->request_preview(g_iface, request);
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
    if (g_iface && g_iface->vtbl && g_iface->vtbl->request_preview)
        g_iface->vtbl->request_preview(g_iface, "");
}

/* ---- Asset catalog list ------------------------------------------------------------------------ */

/* One kind's whole catalog in one response for the page's cache (SnapMap + Campaign sources). */
void ui_send_asset_list(int kind)
{
    if (!g_webview) return;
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
    ui_post_json(json.c_str());
}

/* ---- Asset Workbench worker -------------------------------------------------------------------- */

/* Asset Workbench requests (assetRequest -> assetResult). Decl text and stage actions read and decode installed
 * archive records, which can take a moment, so one worker thread runs them in arrival order and the think loop
 * posts each answer. The assets slot touches no engine state. At most ASSET_QUEUE_MAX wait; a newer request
 * supersedes the oldest waiting one, which is answered at once. */
enum {
    UI_ASSET_REPLY_WORKBENCH = 0,
    UI_ASSET_REPLY_PLACEMENT = 1,
    UI_ASSET_REPLY_MAT_DIMS  = 2
};

struct UiAssetJob {
    int id = 0, op = 0, kind = 0;
    int custom_reply = UI_ASSET_REPLY_WORKBENCH;
    std::string name, stage, action, args;
    bool ok = false;
    std::string out;
};
#define ASSET_QUEUE_MAX 16
static SRWLOCK g_asset_lock = SRWLOCK_INIT;
static std::vector<UiAssetJob> g_asset_queue, g_asset_done;   /* guarded by g_asset_lock */
static bool g_asset_worker = false;                            /* guarded by g_asset_lock */
static volatile LONG g_asset_ready = 0;

static const wchar_t *ui_asset_op_name(int op)
{
    return op == SH_ASSETS_DECL_TEXT ? L"declText" : op == SH_ASSETS_INSPECT ? L"inspect" : L"stages";
}

static void ui_post_asset_result(const UiAssetJob &job)
{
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
    } else {
        m += L"\",\"ok\":false,\"error\":\"";
        m += sh_webview_json::escape_wide(job.out.empty() ? "The request failed." : job.out.c_str());
        m += L"\"}";
    }
    ui_post_json(m.c_str());
}

static DWORD WINAPI asset_thread(LPVOID)
{
    for (;;) {
        UiAssetJob job;
        AcquireSRWLockExclusive(&g_asset_lock);
        if (g_asset_queue.empty()) {
            g_asset_worker = false;
            ReleaseSRWLockExclusive(&g_asset_lock);
            return 0;
        }
        job = std::move(g_asset_queue.front());
        g_asset_queue.erase(g_asset_queue.begin());
        ReleaseSRWLockExclusive(&g_asset_lock);

        sh_assets_call call = {};
        call.op = job.op;
        call.kind = job.kind;
        call.name = job.name.c_str();
        call.stage = job.stage.c_str();
        call.action = job.action.c_str();
        call.args = job.args.empty() ? nullptr : job.args.c_str();
        job.ok = g_iface->vtbl->assets(g_iface, &call) != 0;
        job.out = call.out ? call.out : "";
        ui_free_text(call.out);

        AcquireSRWLockExclusive(&g_asset_lock);
        g_asset_done.push_back(std::move(job));
        ReleaseSRWLockExclusive(&g_asset_lock);
        InterlockedExchange(&g_asset_ready, 1);
    }
}

static void ui_enqueue_asset_job(UiAssetJob job)
{
    if (!job.op || !SH_IFACE_HAS_SLOT(g_iface, assets)) {
        job.out = job.op ? "This build of Snapmap+ cannot read assets here." : "This Workbench request is not supported.";
        ui_post_asset_result(job);
        return;
    }
    UiAssetJob dropped;
    bool drop = false, start = false;
    AcquireSRWLockExclusive(&g_asset_lock);
    if (g_asset_queue.size() >= ASSET_QUEUE_MAX) {
        dropped = std::move(g_asset_queue.front());
        g_asset_queue.erase(g_asset_queue.begin());
        drop = true;
    }
    g_asset_queue.push_back(std::move(job));
    if (!g_asset_worker) start = g_asset_worker = true;
    ReleaseSRWLockExclusive(&g_asset_lock);
    if (drop) {
        dropped.ok = false;
        dropped.out = "A newer request replaced this one.";
        ui_post_asset_result(dropped);
    }
    if (start) {
        HANDLE h = CreateThread(nullptr, 0, asset_thread, nullptr, 0, nullptr);
        if (h) { CloseHandle(h); return; }
        /* No worker: answer everything waiting so the page never waits on it. */
        std::vector<UiAssetJob> waiting;
        AcquireSRWLockExclusive(&g_asset_lock);
        waiting.swap(g_asset_queue);
        g_asset_worker = false;
        ReleaseSRWLockExclusive(&g_asset_lock);
        for (UiAssetJob &w : waiting) { w.ok = false; w.out = "Snapmap+ could not start reading this asset."; ui_post_asset_result(w); }
    }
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
    int r[4] = { 0, 0, 0, 0 };
    if (g_iface && g_iface->vtbl && g_iface->vtbl->material_rect &&
        g_iface->vtbl->material_rect(g_iface, n8.c_str(), r) && r[2] > 0 && r[3] > 0) {
        std::wstring m = L"{\"kind\":\"materialDimsResult\",\"name\":\"";
        m += sh_webview_json::escape_wide(n8.c_str());
        m += L"\",\"ok\":true,\"data\":{\"width\":";
        m += std::to_wstring(r[2]);
        m += L",\"height\":";
        m += std::to_wstring(r[3]);
        m += L"}}";
        ui_post_json(m.c_str());
        return;
    }
    UiAssetJob job;
    job.op = SH_ASSETS_INSPECT;
    job.custom_reply = UI_ASSET_REPLY_MAT_DIMS;
    job.kind = kind;
    job.name = std::move(n8);
    job.stage = "model";
    job.action = "material_dims";
    ui_enqueue_asset_job(std::move(job));
}

/* Finished Workbench requests, posted from the UI thread. */
void ui_poll_asset_requests()
{
    if (InterlockedCompareExchange(&g_asset_ready, 0, 0) == 0) return;
    std::vector<UiAssetJob> done;
    InterlockedExchange(&g_asset_ready, 0);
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

static const ShEntDesc *ui_lookup_desc(const std::string &name)
{
    static std::map<std::string, const ShEntDesc *> *idx = nullptr;
    if (!idx) {
        idx = new std::map<std::string, const ShEntDesc *>();
        for (int i = 0; i < SH_ENTITY_DESCS_N; i++) (*idx)[SH_ENTITY_DESCS[i].name] = &SH_ENTITY_DESCS[i];
    }
    if (name.empty()) return nullptr;
    auto it = idx->find(name);
    return it == idx->end() ? nullptr : it->second;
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
    ui_json_desc_obj(json, ui_lookup_desc(inherit ? inherit : ""));
    json += L",\"class\":";
    ui_json_desc_obj(json, ui_lookup_desc(classname ? classname : ""));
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
