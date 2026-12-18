/* Native file/folder pickers (COM IFileDialog), rawmap I/O, navmesh status, and asset export worker. */
#include "webview_state.h"

#include <knownfolders.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <wincodec.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>

#include "rawmap_picker.h"

/* ---- Rawmap and prefab file picker ------------------------------------------------------------- */

/* Single gate across every modal IFileDialog::Show(g_hwnd) owner (rawmap/prefab picker,
 * Workshop screenshots picker, asset export picker, and Mods install/key pickers) so two
 * modal dialogs can never open on g_hwnd from separate STA threads at the same time. */
static volatile LONG g_file_dialog_busy = 0;

struct UiFileDialogGuard {
    bool owned = false;
    bool try_acquire() {
        if (owned) return true;
        owned = (InterlockedCompareExchange(&g_file_dialog_busy, 1, 0) == 0);
        return owned;
    }
    void adopt() { owned = true; }
    void release() {
        if (owned) {
            owned = false;
            InterlockedExchange(&g_file_dialog_busy, 0);
        }
    }
    ~UiFileDialogGuard() { release(); }
};

/* The rawmap/prefab file picker runs off the UI thread. `busy` keeps a second dialog from opening
 * behind the first; `done` is the handoff, written last, so the interlocked write is the barrier. */
static volatile LONG g_pick_busy = 0;
static volatile LONG g_pick_done = 0;
static int           g_pick_kind = 0;        /* 0 = Load Rawmap, 1 = Save Rawmap As, 2 = Export Prefab, 3 = Import Prefab */
static volatile LONG g_pick_mods = 0;        /* the open map's mods when the picker opened */
static bool          g_pick_ok   = false;    /* false = cancelled */
static std::wstring  g_pick_path;
static std::wstring  g_pick_file_name;       /* Export Prefab: the name the dialog proposes */
static std::string   g_pick_prefab_name, g_pick_prefab_folder;   /* Export Prefab: the prefab */
static std::wstring  g_pick_folder;          /* folder the picker opens in, chosen on UI thread */

/* Run the common item dialog; `save` picks the Save-As variant. Returns false when cancelled.
 * Call from the picker thread, never from the message handler. */
static bool ui_pick_rawmap_file(bool save, int map_mods, const wchar_t *title, std::wstring &out_path,
                                 bool prefab = false, const wchar_t *file_name = nullptr)
{
    out_path.clear();

    /* The UI thread's apartment is already initialized, so this is a nesting no-op that must still be balanced;
     * RPC_E_CHANGED_MODE (a different apartment) is fine for a modal dialog and is not a failure. */
    HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    bool need_uninit = SUCCEEDED(init);

    IFileDialog *dlg = nullptr;
    HRESULT hr = CoCreateInstance(save ? CLSID_FileSaveDialog : CLSID_FileOpenDialog, nullptr,
                                  CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg));
    if (SUCCEEDED(hr) && dlg) {
        /* .json and .zip both: a .zip is the map with its mods (rawmap_picker.h). */
        const sh_rawmap_picker::choice pick = prefab ? sh_rawmap_picker::for_prefab_dialog(save)
                                                     : sh_rawmap_picker::for_dialog(save, map_mods);
        COMDLG_FILTERSPEC filters[4];
        for (unsigned i = 0; i < pick.count; ++i) {
            filters[i].pszName = pick.types[i].label;
            filters[i].pszSpec = pick.types[i].pattern;
        }
        dlg->SetFileTypes(pick.count, filters);
        dlg->SetFileTypeIndex(1);
        dlg->SetDefaultExtension(pick.extension);
        if (title) dlg->SetTitle(title);
        if (save && (file_name || pick.file_name)) dlg->SetFileName(file_name ? file_name : pick.file_name);

        /* FORCEFILESYSTEM refuses items with no path; NOCHANGEDIR keeps the dialog from moving DOOM's working
         * directory; DONTADDTORECENT skips the shell's recent-items write. */
        {
            FILEOPENDIALOGOPTIONS opt = 0;
            if (SUCCEEDED(dlg->GetOptions(&opt)))
                dlg->SetOptions(opt | FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR | FOS_DONTADDTORECENT);
        }

        /* Our own slot for the dialog's persisted state, not shared with other dialogs in this process. */
        {
            static const GUID kRawmapPickerGuid =
                { 0x7b3a9c41, 0x5e28, 0x4d6b, { 0x9f, 0x14, 0x2c, 0x8a, 0xde, 0x61, 0x3f, 0x70 } };
            dlg->SetClientGuid(kRawmapPickerGuid);
        }

        /* Open on the folder ui_pick_start_folder chose. SetFolder overrides a remembered location (SetDefaultFolder
         * alone applies only when none is remembered); SetDefaultFolder stays for a first open and a path that does
         * not exist yet. */
        if (!g_pick_folder.empty()) {
            IShellItem *folder = nullptr;
            if (SUCCEEDED(SHCreateItemFromParsingName(g_pick_folder.c_str(), nullptr, IID_PPV_ARGS(&folder))) && folder) {
                dlg->SetDefaultFolder(folder);
                dlg->SetFolder(folder);
                folder->Release();
            }
        }

        hr = dlg->Show(g_hwnd);
        if (SUCCEEDED(hr)) {
            IShellItem *item = nullptr;
            if (SUCCEEDED(dlg->GetResult(&item)) && item) {
                PWSTR wide = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &wide)) && wide) {
                    out_path = wide;
                    CoTaskMemFree(wide);
                }
                item->Release();
            }
        }
        dlg->Release();
    }

    if (need_uninit) CoUninitialize();
    return !out_path.empty();
}

/* Tell the page where the navigation view stands, when the View menu opens and after an update is asked for. */
void ui_send_navmesh_state()
{
    if (!g_webview) return;
    std::string state;
    if (g_iface && g_iface->vtbl && g_iface->vtbl->navmesh_view)
        state = ui_take(g_iface->vtbl->navmesh_view(g_iface, 0));
    bool have = !state.empty();

    std::wstring json = L"{\"kind\":\"navmeshState\",\"ok\":";
    json += have ? L"true" : L"false";
    if (have) {
        json += L",\"state\":";
        json += ui_widen(state.c_str());   /* already a JSON object -- forward it */
    }
    json += L"}";
    ui_post_json(json.c_str());
}

/* Report the rawmap paths by forwarding the backend's JSON status whole; `error` marks the note as a refusal
 * (an error toast). `confirm_file`, when set, asks the page to confirm opening it now, and must be JSON-escaped. */
void ui_send_rawmap_status(const wchar_t *note, const wchar_t *confirm_file, bool error)
{
    if (!g_webview) return;

    std::string status;
    if (g_iface && g_iface->vtbl && g_iface->vtbl->rawmap_status)
        status = ui_take(g_iface->vtbl->rawmap_status(g_iface));
    bool have = !status.empty();

    std::wstring json = L"{\"kind\":\"rawmapStatus\",\"ok\":";
    json += have ? L"true" : L"false";
    if (have) {
        json += L",\"status\":";
        json += ui_widen(status.c_str());   /* already a JSON object -- forward it, do not escape it */
    }
    json += L",\"note\":\"";
    json += note ? note : L"";
    json += L"\"";
    if (error) json += L",\"error\":true";
    if (confirm_file && *confirm_file) {
        json += L",\"confirmLoad\":\"";
        json += confirm_file;
        json += L"\"";
    }
    json += L"}";
    ui_post_json(json.c_str());
}

/* Ask the backend to point a side at a chosen file. `load_path`/`save_path` (UTF-8) NULL = leave
 * alone, "" = restore that side's default. `arm` is the verb code the slot documents. */
void ui_rawmap_configure(const char *load_path, const char *save_path, int arm,
                         const wchar_t *ok_note)
{
    char *said = nullptr;
    int ok = (g_iface && g_iface->vtbl && g_iface->vtbl->rawmap_configure)
        ? g_iface->vtbl->rawmap_configure(g_iface, load_path, save_path, arm, &said) : 0;
    std::string msg = ui_take(said);
    if (!ok && msg.empty()) msg = "Rawmap configuration is unavailable.";
    /* On refusal the backend's message says why; on success the caller's sentence wins, and a null sentence
     * (Save Rawmap As) shows the backend's own, which knows whether the file was written or awaits an editor save. */
    std::wstring note = ok ? (ok_note ? std::wstring(ok_note) : sh_webview_json::escape_wide(msg.c_str()))
                           : sh_webview_json::escape_wide(msg.c_str());

    ui_log(("rawmap configure: ok=" + std::to_string(ok) + " arm=" + std::to_string(arm) + " load=" +
            (load_path ? load_path : "(unchanged)") + " save=" + (save_path ? save_path : "(unchanged)") +
            " msg=" + msg).c_str());
    ui_send_rawmap_status(note.c_str(), nullptr, !ok);
}

static DWORD WINAPI ui_pick_thread(LPVOID param)
{
    const int kind = (int)(intptr_t)param;
    std::wstring picked;
    bool ok;

    HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (kind >= 2)
        ok = ui_pick_rawmap_file(kind == 2, 0, kind == 2 ? L"Export Prefab" : L"Import Prefab", picked, true,
                                  kind == 2 && !g_pick_file_name.empty() ? g_pick_file_name.c_str() : nullptr);
    else
        ok = ui_pick_rawmap_file(kind == 1, (int)InterlockedCompareExchange(&g_pick_mods, 0, 0),
                                  kind == 1 ? L"Save Rawmap As" : L"Load Rawmap", picked);
    if (SUCCEEDED(init)) CoUninitialize();

    g_pick_kind = kind;
    g_pick_ok   = ok;
    g_pick_path = picked;
    InterlockedExchange(&g_pick_done, 1);   /* last: publishes everything written above */
    return 0;
}

static bool ui_is_dir(const std::wstring &path)
{
    DWORD a = path.empty() ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

/* The folder a dialog of `kind` opens in: the one kept for it in config.json when it still exists,
 * else Downloads for the prefab dialogs and the rawmaps folder for the rawmap ones. UI thread. */
static std::wstring ui_pick_start_folder(int kind)
{
    const char *key = sh_rawmap_picker::folder_config_key(kind);
    std::string json;
    std::wstring kept;
    if (key && ui_config_get_json(key, json, nullptr) > 0 &&
        sh_rawmap_picker::folder_from_config(json.c_str(), kept) && ui_is_dir(kept))
        return kept;
    if (sh_rawmap_picker::default_folder(kind) == sh_rawmap_picker::FOLDER_DOWNLOADS) {
        PWSTR p = nullptr;
        std::wstring dl;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Downloads, 0, nullptr, &p)) && p) dl = p;
        if (p) CoTaskMemFree(p);
        return ui_is_dir(dl) ? dl : ui_data_dir();
    }
    std::wstring dir = sh_rawmap_picker::rawmaps_folder(ui_data_dir());
    if (!dir.empty()) CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

/* Keep the folder of a file the player picked, for that dialog kind's next open. UI thread. */
static void ui_pick_keep_folder(int kind, const std::wstring &picked)
{
    const char *key = sh_rawmap_picker::folder_config_key(kind);
    std::wstring folder = sh_rawmap_picker::folder_of(picked);
    if (!key || folder.empty() || !SH_IFACE_HAS_SLOT(g_iface, config_set_json)) return;
    std::string value = sh_rawmap_picker::folder_to_config(folder);
    int r = g_iface->vtbl->config_set_json(g_iface, key, value.c_str());
    if (r == SH_CONFIG_SET_REJECTED) {
        ui_logp("dialogs: could not keep the folder for %s", key);
    }
}

void ui_begin_pick(int kind)
{
    HANDLE h;

    if (InterlockedCompareExchange(&g_file_dialog_busy, 1, 0) != 0) {
        if (kind >= 2)
            ui_post_json(kind == 2 ? L"{\"kind\":\"prefabFileResult\",\"op\":\"export\",\"ok\":false,\"message\":\"A file dialog is already open.\"}"
                                    : L"{\"kind\":\"prefabFileResult\",\"op\":\"import\",\"ok\":false,\"message\":\"A file dialog is already open.\"}");
        else ui_send_rawmap_status(L"A file dialog is already open. Finish it first.", nullptr, true);
        return;
    }
    if (InterlockedCompareExchange(&g_pick_busy, 1, 0) != 0) {
        InterlockedExchange(&g_file_dialog_busy, 0);
        if (kind >= 2)
            ui_post_json(kind == 2 ? L"{\"kind\":\"prefabFileResult\",\"op\":\"export\",\"ok\":false,\"message\":\"A file dialog is already open.\"}"
                                    : L"{\"kind\":\"prefabFileResult\",\"op\":\"import\",\"ok\":false,\"message\":\"A file dialog is already open.\"}");
        else ui_send_rawmap_status(L"A file dialog is already open. Finish it first.", nullptr, true);
        return;
    }
    /* Asked here, on the UI thread: the picker thread touches no backend slot. */
    {
        std::string status;
        if (g_iface && g_iface->vtbl && g_iface->vtbl->rawmap_status)
            status = ui_take(g_iface->vtbl->rawmap_status(g_iface));
        InterlockedExchange(&g_pick_mods, sh_rawmap_picker::map_mods_from_status(status.c_str()));
    }
    g_pick_folder = ui_pick_start_folder(kind);   /* read by the dialog's thread, which starts below */
    h = CreateThread(nullptr, 0, ui_pick_thread, (LPVOID)(intptr_t)kind, 0, nullptr);
    if (h == nullptr) {
        InterlockedExchange(&g_pick_busy, 0);
        InterlockedExchange(&g_file_dialog_busy, 0);
        ui_send_rawmap_status(L"Windows could not open the file dialog. Try again.", nullptr, true);
        return;
    }
    CloseHandle(h);
}

void ui_begin_export_prefab_pick(const std::wstring &name, const std::wstring &folder)
{
    if (InterlockedCompareExchange(&g_pick_busy, 0, 0) == 0 &&
        InterlockedCompareExchange(&g_file_dialog_busy, 0, 0) == 0) {
        g_pick_prefab_name = sh_webview_json::to_utf8(name);
        g_pick_prefab_folder = sh_webview_json::to_utf8(folder);
        g_pick_file_name = name + L".zip";
    }
    ui_begin_pick(2);
}

/* Export Prefab (kind 2) and Import Prefab (kind 3), once the dialog has a file: the backend writes
 * the ZIP, or reads a ZIP or the .json of an extracted export folder (backend/prefab_mods.c), and
 * the page gets one prefabFileResult. UI thread. */
static void ui_finish_prefab_pick(int kind, bool picked, const std::string &zip8)
{
    const wchar_t *op = kind == 2 ? L"export" : L"import";
    if (!picked) {
        std::wstring m = L"{\"kind\":\"prefabFileResult\",\"op\":\""; m += op; m += L"\",\"cancelled\":true}";
        ui_post_json(m.c_str());
        return;
    }
    std::string out;
    sh_module_prefab_call call;
    memset(&call, 0, sizeof call);
    call.zip_path = zip8.c_str();
    std::string path;
    int r;
    if (kind == 2) {
        if (!ui_prefab_file_path(g_pick_prefab_folder, g_pick_prefab_name, path)) {
            ui_post_json(L"{\"kind\":\"prefabFileResult\",\"op\":\"export\",\"ok\":false,\"message\":\"That prefab cannot be found.\"}");
            return;
        }
        call.op = SH_MODULE_PREFAB_EXPORT;
        call.path = path.c_str();
        call.name = g_pick_prefab_name.c_str();
        r = ui_module_prefab_call(&call, &out);
    } else {
        if (!ui_prefab_dir("", path)) {
            ui_post_json(L"{\"kind\":\"prefabFileResult\",\"op\":\"import\",\"ok\":false,\"message\":\"The prefabs folder cannot be found.\"}");
            return;
        }
        call.op = SH_MODULE_PREFAB_IMPORT;
        call.path = path.c_str();
        r = ui_module_prefab_call(&call, &out);
    }
    ui_log((std::string("prefab ") + (kind == 2 ? "export" : "import") + ": result=" + std::to_string(r) + " zip='" +
            zip8 + "' " + out).c_str());
    std::wstring m = L"{\"kind\":\"prefabFileResult\",\"op\":\""; m += op;
    m += L"\",\"ok\":"; m += r >= 0 && (kind == 3 || r == 1) ? L"true" : L"false";
    m += L",\"result\":"; m += std::to_wstring(r);
    if (kind == 2) {
        m += L",\"message\":\""; m += sh_webview_json::escape_wide(!out.empty() ? out.c_str() : "The prefab could not be exported. Try again."); m += L"\"";
    } else {
        /* the backend's {"ok","added","name","message"}: only its message and name are forwarded */
        std::string text = out, message, name;
        size_t at = text.find("\"message\":\"");
        if (at != std::string::npos) {
            size_t i = at + 11;
            while (i < text.size() && text[i] != '"') { if (text[i] == '\\' && i + 1 < text.size()) i++; message += text[i]; i++; }
        }
        at = text.find("\"name\":\"");
        if (at != std::string::npos) {
            size_t i = at + 8;
            while (i < text.size() && text[i] != '"') { if (text[i] == '\\' && i + 1 < text.size()) i++; name += text[i]; i++; }
        }
        m += L",\"message\":\""; m += sh_webview_json::escape_wide(message.empty() ? "The prefab could not be imported. Try again." : message.c_str());
        m += L"\",\"name\":\""; m += sh_webview_json::escape_wide(name.c_str()); m += L"\"";
    }
    m += L"}";
    ui_post_json(m.c_str());
    if (kind == 3 && r >= 0) ui_send_prefabs();  /* an existing prefab may have gained its missing content */
}

static void ui_finish_pick()
{
    const int  kind   = g_pick_kind;
    const bool picked = g_pick_ok;
    std::string p8    = picked ? sh_webview_json::to_utf8(g_pick_path) : std::string();

    /* The file name, kept before the clear below for the confirm prompt. */
    std::wstring base;
    if (picked) {
        size_t cut = g_pick_path.find_last_of(L"\\/");
        base = (cut == std::wstring::npos) ? g_pick_path : g_pick_path.substr(cut + 1);
        ui_pick_keep_folder(kind, g_pick_path);   /* this dialog opens there next time */
    }

    g_pick_path.clear();
    InterlockedExchange(&g_pick_done, 0);
    InterlockedExchange(&g_pick_busy, 0);
    InterlockedExchange(&g_file_dialog_busy, 0);

    if (kind >= 2) {
        ui_finish_prefab_pick(kind, picked, p8);
        return;
    }
    if (!picked) {
        ui_send_rawmap_status(L"");   /* cancelled -- refresh the readout, say nothing */
        return;
    }

    if (kind == 1) {
        /* Naming a destination is the request to write it: the configure slot writes from the map's save on disk,
         * or arms one editor save when the map was never saved. */
        ui_rawmap_configure(nullptr, p8.c_str(), -1, nullptr);
        return;
    }

    /* arm = 2: the picked file is opened now; the backend checks the file and the editor and refuses at once otherwise. */
    {
        char *said = nullptr;
        int accepted = 0;
        if (g_iface && g_iface->vtbl && g_iface->vtbl->rawmap_configure)
            accepted = g_iface->vtbl->rawmap_configure(g_iface, p8.c_str(), nullptr, 2, &said);
        std::string msg = ui_take(said);
        if (!accepted) {
            ui_log(("rawmap load: refused '" + p8 + "': " + msg).c_str());
            ui_send_rawmap_status(sh_webview_json::escape_wide(msg.c_str()).c_str(), nullptr, true);
        } else {
            ui_send_rawmap_status(L"", base.c_str());
        }
    }
}

static volatile LONG g_ws_img_done = 0;
static std::wstring  g_ws_img_json;

static void ui_finish_workshop_images_pick()
{
    std::wstring msg = std::move(g_ws_img_json);
    g_ws_img_json.clear();
    InterlockedExchange(&g_ws_img_done, 0);
    InterlockedExchange(&g_pick_busy, 0);
    InterlockedExchange(&g_file_dialog_busy, 0);
    if (!msg.empty()) ui_post_json(msg.c_str());
}

void ui_poll_pick()
{
    if (InterlockedCompareExchange(&g_pick_done, 0, 0) != 0) ui_finish_pick();
    if (InterlockedCompareExchange(&g_ws_img_done, 0, 0) != 0) ui_finish_workshop_images_pick();
}

/* ---- Mods install and publishing-key COM file pickers ------------------------------------------ */

/* The Install dialog, on the worker thread: one Open dialog for mod ZIPs and a mod folder's mod.json, which
 * stands for its folder (rawmap_picker.h install_target). Several may be picked, joined with newlines, and the
 * backend takes each as a mod folder or a ZIP of mods. */
bool ui_pick_mods(std::wstring &out)
{
    IFileOpenDialog *dlg = nullptr;
    bool ok = false;
    out.clear();
    UiFileDialogGuard dialog_guard;
    if (!dialog_guard.try_acquire()) {
        ui_log("dialogs: mods picker refused -- another file dialog is already open");
        return false;
    }
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg))) || !dlg)
        return false;
    FILEOPENDIALOGOPTIONS opt = 0;
    if (SUCCEEDED(dlg->GetOptions(&opt)))
        dlg->SetOptions(opt | FOS_FILEMUSTEXIST | FOS_ALLOWMULTISELECT | FOS_FORCEFILESYSTEM |
                        FOS_NOCHANGEDIR | FOS_DONTADDTORECENT | FOS_PATHMUSTEXIST);
    {
        const COMDLG_FILTERSPEC types[] = { { sh_rawmap_picker::kModInstall.label, sh_rawmap_picker::kModInstall.pattern } };
        dlg->SetFileTypes(1, types);
    }
    dlg->SetTitle(L"Install mods: choose mod ZIPs, or the mod.json of a mod folder");
    dlg->SetOkButtonLabel(L"Install");
    {
        static const GUID kModFolderPickerGuid =
            { 0x3c5e8a12, 0x47d1, 0x4b9e, { 0xa6, 0x0f, 0x5b, 0x21, 0xc4, 0x7e, 0x93, 0x08 } };
        dlg->SetClientGuid(kModFolderPickerGuid);
    }
    {
        std::wstring dir = ui_local_snapmap_dir();
        if (!dir.empty()) {
            IShellItem *folder = nullptr;
            if (SUCCEEDED(SHCreateItemFromParsingName(dir.c_str(), nullptr, IID_PPV_ARGS(&folder))) && folder) {
                dlg->SetDefaultFolder(folder);
                folder->Release();
            }
        }
    }
    if (SUCCEEDED(dlg->Show(g_hwnd))) {
        IShellItemArray *items = nullptr;
        if (SUCCEEDED(dlg->GetResults(&items)) && items) {
            DWORD count = 0;
            items->GetCount(&count);
            for (DWORD i = 0; i < count; i++) {
                IShellItem *item = nullptr;
                if (FAILED(items->GetItemAt(i, &item)) || !item) continue;
                PWSTR path = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                    if (path[0]) {
                        if (!out.empty()) out += L"\n";
                        out += sh_rawmap_picker::install_target(path);
                    }
                    CoTaskMemFree(path);
                }
                item->Release();
            }
            items->Release();
        }
        ok = !out.empty();
    }
    dlg->Release();
    return ok;
}

/* ---- Workshop screenshots multi-image picker with WIC thumbnail previews ----------------------- */

std::string ui_base64_encode(const unsigned char *data, size_t len)
{
    static const char kTab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    size_t i = 0;
    while (i + 3 <= len) {
        unsigned v = ((unsigned)data[i] << 16) | ((unsigned)data[i + 1] << 8) | (unsigned)data[i + 2];
        out.push_back(kTab[(v >> 18) & 63]);
        out.push_back(kTab[(v >> 12) & 63]);
        out.push_back(kTab[(v >> 6) & 63]);
        out.push_back(kTab[v & 63]);
        i += 3;
    }
    if (i < len) {
        unsigned v = (unsigned)data[i] << 16;
        if (i + 1 < len) v |= (unsigned)data[i + 1] << 8;
        out.push_back(kTab[(v >> 18) & 63]);
        out.push_back(kTab[(v >> 12) & 63]);
        out.push_back(i + 1 < len ? kTab[(v >> 6) & 63] : '=');
        out.push_back('=');
    }
    return out;
}

static const char *ui_image_mime(const unsigned char *buf, size_t len)
{
    if (len >= 8 && buf[0] == 0x89 && buf[1] == 0x50 && buf[2] == 0x4E && buf[3] == 0x47 &&
        buf[4] == 0x0D && buf[5] == 0x0A && buf[6] == 0x1A && buf[7] == 0x0A)
        return "image/png";
    if (len >= 3 && buf[0] == 0xFF && buf[1] == 0xD8 && buf[2] == 0xFF)
        return "image/jpeg";
    if (len >= 12 && memcmp(buf, "RIFF", 4) == 0 && memcmp(buf + 8, "WEBP", 4) == 0)
        return "image/webp";
    return nullptr;
}

/* Resize a picked screenshot to at most 320 px wide JPEG via WIC so the WebView preview JSON stays
 * tiny even for eight 4K screenshots; falls back to raw base64 when WIC lacks a codec (e.g. WebP). */
static std::string ui_make_image_thumb_data_url(const unsigned char *buf, size_t len, const char *mime)
{
    std::string out;
    IWICImagingFactory *factory = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) &&
        factory) {
        IStream *in_stream = SHCreateMemStream(buf, (UINT)len);
        IWICBitmapDecoder *decoder = nullptr;
        IWICBitmapFrameDecode *frame = nullptr;
        IWICBitmapSource *source = nullptr;
        IWICBitmapScaler *scaler = nullptr;
        IWICFormatConverter *conv = nullptr;
        IStream *out_stream = nullptr;
        IWICBitmapEncoder *encoder = nullptr;
        IWICBitmapFrameEncode *enc_frame = nullptr;
        if (in_stream &&
            SUCCEEDED(factory->CreateDecoderFromStream(in_stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) &&
            decoder && SUCCEEDED(decoder->GetFrame(0, &frame)) && frame) {
            UINT w = 0, h = 0;
            if (SUCCEEDED(frame->GetSize(&w, &h)) && w > 0 && h > 0) {
                source = frame;
                if (w > 320) {
                    UINT tw = 320;
                    UINT th = (UINT)(((unsigned long long)h * tw + w / 2) / w);
                    if (th < 1) th = 1;
                    if (SUCCEEDED(factory->CreateBitmapScaler(&scaler)) && scaler &&
                        SUCCEEDED(scaler->Initialize(frame, tw, th, WICBitmapInterpolationModeFant))) {
                        source = scaler;
                    }
                }
                if (SUCCEEDED(factory->CreateFormatConverter(&conv)) && conv &&
                    SUCCEEDED(conv->Initialize(source, GUID_WICPixelFormat24bppBGR, WICBitmapDitherTypeNone, nullptr,
                                               0.0, WICBitmapPaletteTypeCustom)) &&
                    SUCCEEDED(CreateStreamOnHGlobal(nullptr, TRUE, &out_stream)) && out_stream &&
                    SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &encoder)) && encoder &&
                    SUCCEEDED(encoder->Initialize(out_stream, WICBitmapEncoderNoCache)) &&
                    SUCCEEDED(encoder->CreateNewFrame(&enc_frame, nullptr)) && enc_frame &&
                    SUCCEEDED(enc_frame->Initialize(nullptr)) &&
                    SUCCEEDED(enc_frame->WriteSource(conv, nullptr)) &&
                    SUCCEEDED(enc_frame->Commit()) &&
                    SUCCEEDED(encoder->Commit())) {
                    STATSTG st = {};
                    if (SUCCEEDED(out_stream->Stat(&st, STATFLAG_NONAME)) && st.cbSize.QuadPart > 0 &&
                        st.cbSize.QuadPart <= (1u << 20)) {
                        HGLOBAL hg = nullptr;
                        if (SUCCEEDED(GetHGlobalFromStream(out_stream, &hg)) && hg) {
                            const unsigned char *p = (const unsigned char *)GlobalLock(hg);
                            if (p) {
                                out = "data:image/jpeg;base64," + ui_base64_encode(p, (size_t)st.cbSize.QuadPart);
                                GlobalUnlock(hg);
                            }
                        }
                    }
                }
            }
        }
        if (enc_frame) enc_frame->Release();
        if (encoder) encoder->Release();
        if (out_stream) out_stream->Release();
        if (conv) conv->Release();
        if (scaler) scaler->Release();
        if (frame) frame->Release();
        if (decoder) decoder->Release();
        if (in_stream) in_stream->Release();
        factory->Release();
    }
    if (out.empty() && mime && len <= 256u * 1024u)
        out = std::string("data:") + mime + ";base64," + ui_base64_encode(buf, len);
    return out;
}

static DWORD WINAPI ui_ws_images_thread(LPVOID param)
{
    const int max_count = (int)(intptr_t)param;
    static const unsigned long long kMaxBytes = 4ull * 1024u * 1024u;
    HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    std::wstring result = L"{\"kind\":\"workshopImagesPicked\",\"ok\":false,\"cancelled\":true}";

    IFileOpenDialog *dlg = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg))) && dlg) {
        FILEOPENDIALOGOPTIONS opt = 0;
        if (SUCCEEDED(dlg->GetOptions(&opt)))
            dlg->SetOptions(opt | FOS_FILEMUSTEXIST | FOS_ALLOWMULTISELECT | FOS_FORCEFILESYSTEM |
                            FOS_NOCHANGEDIR | FOS_DONTADDTORECENT | FOS_PATHMUSTEXIST);
        static const COMDLG_FILTERSPEC kImg[] = {
            { L"Images (*.png;*.jpg;*.jpeg;*.webp)", L"*.png;*.jpg;*.jpeg;*.webp" }
        };
        dlg->SetFileTypes(1, kImg);
        dlg->SetFileTypeIndex(1);
        dlg->SetTitle(L"Add screenshots");
        dlg->SetOkButtonLabel(L"Add");
        {
            static const GUID kWsImagesPickerGuid =
                { 0x8a4d2c19, 0x3b71, 0x4f05, { 0x92, 0x1e, 0x6c, 0x88, 0x4a, 0xd0, 0x51, 0x3f } };
            dlg->SetClientGuid(kWsImagesPickerGuid);
        }
        {
            PWSTR pics = nullptr;
            if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Pictures, 0, nullptr, &pics)) && pics) {
                IShellItem *folder = nullptr;
                if (SUCCEEDED(SHCreateItemFromParsingName(pics, nullptr, IID_PPV_ARGS(&folder))) && folder) {
                    dlg->SetDefaultFolder(folder);
                    folder->Release();
                }
            }
            if (pics) CoTaskMemFree(pics);
        }
        if (SUCCEEDED(dlg->Show(g_hwnd))) {
            IShellItemArray *items = nullptr;
            std::wstring json = L"{\"kind\":\"workshopImagesPicked\",\"ok\":true,\"images\":[";
            int added = 0, skipped = 0;
            if (SUCCEEDED(dlg->GetResults(&items)) && items) {
                DWORD count = 0;
                items->GetCount(&count);
                for (DWORD i = 0; i < count; i++) {
                    IShellItem *item = nullptr;
                    if (FAILED(items->GetItemAt(i, &item)) || !item) continue;
                    PWSTR wpath = nullptr;
                    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &wpath)) && wpath) {
                        if (added >= max_count) {
                            skipped++;
                        } else {
                            HANDLE hf = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                                    FILE_ATTRIBUTE_NORMAL, nullptr);
                            LARGE_INTEGER fsz = {};
                            if (hf == INVALID_HANDLE_VALUE || !GetFileSizeEx(hf, &fsz) || fsz.QuadPart <= 0 ||
                                (unsigned long long)fsz.QuadPart > kMaxBytes) {
                                if (hf != INVALID_HANDLE_VALUE) CloseHandle(hf);
                                skipped++;
                            } else {
                                std::vector<unsigned char> bytes((size_t)fsz.QuadPart);
                                DWORD rd = 0;
                                bool ok_read = ReadFile(hf, bytes.data(), (DWORD)bytes.size(), &rd, nullptr) &&
                                               rd == (DWORD)bytes.size();
                                CloseHandle(hf);
                                const char *mime = ok_read ? ui_image_mime(bytes.data(), bytes.size()) : nullptr;
                                if (!mime) {
                                    skipped++;
                                } else {
                                    std::wstring wp(wpath);
                                    size_t cut = wp.find_last_of(L"\\/");
                                    std::wstring wname = cut == std::wstring::npos ? wp : wp.substr(cut + 1);
                                    std::string p8 = sh_webview_json::to_utf8(wp);
                                    std::string n8 = sh_webview_json::to_utf8(wname);
                                    std::string data_url = ui_make_image_thumb_data_url(bytes.data(), bytes.size(), mime);
                                    if (added++) json += L",";
                                    json += L"{\"path\":\"";
                                    json += sh_webview_json::escape_wide(p8.c_str());
                                    json += L"\",\"name\":\"";
                                    json += sh_webview_json::escape_wide(n8.c_str());
                                    json += L"\",\"bytes\":";
                                    json += std::to_wstring(bytes.size());
                                    json += L",\"dataUrl\":\"";
                                    json += sh_webview_json::escape_wide(data_url.c_str());
                                    json += L"\"}";
                                }
                            }
                        }
                        CoTaskMemFree(wpath);
                    }
                    item->Release();
                }
                items->Release();
            }
            json += L"],\"skipped\":";
            json += std::to_wstring(skipped);
            json += L"}";
            result = std::move(json);
        }
        dlg->Release();
    }

    if (SUCCEEDED(init)) CoUninitialize();
    g_ws_img_json = std::move(result);
    InterlockedExchange(&g_ws_img_done, 1);
    return 0;
}

void ui_begin_workshop_images_pick(int max_count)
{
    if (max_count < 1) max_count = 1;
    if (max_count > 8) max_count = 8;
    if (InterlockedCompareExchange(&g_file_dialog_busy, 1, 0) != 0) {
        ui_post_json(L"{\"kind\":\"workshopImagesPicked\",\"ok\":false,\"message\":\"A file dialog is already open.\"}");
        return;
    }
    if (InterlockedCompareExchange(&g_pick_busy, 1, 0) != 0) {
        InterlockedExchange(&g_file_dialog_busy, 0);
        ui_post_json(L"{\"kind\":\"workshopImagesPicked\",\"ok\":false,\"message\":\"A file dialog is already open.\"}");
        return;
    }
    HANDLE h = CreateThread(nullptr, 0, ui_ws_images_thread, (LPVOID)(intptr_t)max_count, 0, nullptr);
    if (!h) {
        InterlockedExchange(&g_pick_busy, 0);
        InterlockedExchange(&g_file_dialog_busy, 0);
        ui_post_json(L"{\"kind\":\"workshopImagesPicked\",\"ok\":false,\"message\":\"Windows could not open the file dialog. Try again.\"}");
        return;
    }
    CloseHandle(h);
}

/* The publishing key's backup file: Save a backup writes one, Restore reads one. Opens in Documents, not the
 * game's folder. Picker thread only. */
bool ui_pick_key_file(bool save, std::wstring &out)
{
    IFileDialog *dlg = nullptr;
    bool ok = false;
    out.clear();
    UiFileDialogGuard dialog_guard;
    if (!dialog_guard.try_acquire()) {
        ui_log("dialogs: key file picker refused -- another file dialog is already open");
        return false;
    }
    if (FAILED(CoCreateInstance(save ? CLSID_FileSaveDialog : CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&dlg))) || !dlg)
        return false;
    static const COMDLG_FILTERSPEC kKey[] = { { L"Snapmap+ publishing key backup (*.snapmap-plus-key)", L"*.snapmap-plus-key" } };
    dlg->SetFileTypes(1, kKey);
    dlg->SetFileTypeIndex(1);
    dlg->SetDefaultExtension(L"snapmap-plus-key");
    dlg->SetTitle(save ? L"Save a backup of your publishing key" : L"Restore your publishing key from a backup");
    if (save) dlg->SetFileName(L"publishing-key.snapmap-plus-key");
    {
        FILEOPENDIALOGOPTIONS opt = 0;
        if (SUCCEEDED(dlg->GetOptions(&opt)))
            dlg->SetOptions(opt | FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR | FOS_DONTADDTORECENT |
                            (save ? FOS_OVERWRITEPROMPT : FOS_FILEMUSTEXIST));
    }
    {
        static const GUID kKeyPickerGuid =
            { 0x5d1f7c20, 0x9a4e, 0x4c38, { 0xb1, 0x6d, 0x0e, 0x73, 0x2a, 0xf9, 0x44, 0xc5 } };
        dlg->SetClientGuid(kKeyPickerGuid);
    }
    {
        PWSTR docs = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &docs)) && docs) {
            IShellItem *folder = nullptr;
            if (SUCCEEDED(SHCreateItemFromParsingName(docs, nullptr, IID_PPV_ARGS(&folder))) && folder) {
                dlg->SetDefaultFolder(folder);
                folder->Release();
            }
        }
        if (docs) CoTaskMemFree(docs);
    }
    if (SUCCEEDED(dlg->Show(g_hwnd))) {
        IShellItem *item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item)) && item) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                out = path;
                CoTaskMemFree(path);
                ok = true;
            }
            item->Release();
        }
    }
    dlg->Release();
    return ok;
}

/* ---- Asset export worker and picker ------------------------------------------------------------ */

struct UiExportJob {
    bool reports_progress = false;
    bool folder = false;          /* a folder export (exportAssetFolder) */
    int kind = 0, variant = 0;
    std::string name, format;     /* exportAsset: the asset and its format; exportAssetFolder: the prefix and mode */
    std::wstring label;           /* what the dialog title and the messages call it */
    std::wstring start_dir;       /* where the dialog opens */
};
struct UiExportMsg {
    bool progress;
    std::wstring json;
    std::wstring keep_dir;        /* nonempty: keep this folder for the dialog's next open */
};
static SRWLOCK g_export_lock = SRWLOCK_INIT;
static std::vector<UiExportMsg> g_export_msgs;     /* guarded by g_export_lock */
static volatile LONG g_export_busy = 0;
static volatile LONG g_export_ready = 0;
#define SH_EXPORT_FOLDER_MAX_HOST 200000          /* asset_export.h SH_EXPORT_FOLDER_MAX */
#define SH_EXPORT_FOLDER_SLICE_HOST 64            /* asset_export.h SH_EXPORT_FOLDER_SLICE */
#define SH_EXPORT_ERRORS_HOST 64                  /* asset_export.h SH_EXPORT_ERRORS_MAX */

static void ui_export_queue(const std::wstring &json, const std::wstring &keep_dir = std::wstring(), bool progress = false)
{
    UiExportMsg m;
    m.progress = progress;
    m.json = json;
    m.keep_dir = keep_dir;
    AcquireSRWLockExclusive(&g_export_lock);
    if (progress && !g_export_msgs.empty() && g_export_msgs.back().progress)
        g_export_msgs.back() = std::move(m);
    else
        g_export_msgs.push_back(std::move(m));
    ReleaseSRWLockExclusive(&g_export_lock);
    InterlockedExchange(&g_export_ready, 1);
}

static std::wstring ui_export_q(const std::string &utf8)
{
    return L"\"" + sh_webview_json::escape_wide(utf8.c_str()) + L"\"";
}
static std::wstring ui_export_qw(const std::wstring &wide)
{
    return ui_export_q(sh_webview_json::to_utf8(wide));
}

static void ui_export_fail(const wchar_t *op, const std::string &message)
{
    ui_export_queue(std::wstring(L"{\"kind\":\"exportAssetResult\",\"op\":\"") + op + L"\",\"ok\":false,\"message\":"
                    + ui_export_q(message.empty() ? std::string("The export did not finish.") : message) + L"}");
}

static bool ui_export_pick(bool folder, const std::wstring &title, const std::wstring &file_name,
                           const std::wstring &start_dir, std::wstring &out_path)
{
    out_path.clear();
    IFileDialog *dlg = nullptr;
    HRESULT hr = CoCreateInstance(folder ? CLSID_FileOpenDialog : CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&dlg));
    if (FAILED(hr) || !dlg) return false;
    std::wstring ext;
    if (!folder) {
        ext = sh_rawmap_picker::extension_of(file_name);
        const sh_rawmap_picker::choice pick = sh_rawmap_picker::for_asset_export(ext.c_str());
        COMDLG_FILTERSPEC filters[4];
        for (unsigned i = 0; i < pick.count; ++i) { filters[i].pszName = pick.types[i].label; filters[i].pszSpec = pick.types[i].pattern; }
        dlg->SetFileTypes(pick.count, filters);
        dlg->SetFileTypeIndex(1);
        if (pick.extension) dlg->SetDefaultExtension(pick.extension);
        if (!file_name.empty()) dlg->SetFileName(file_name.c_str());
    }
    dlg->SetTitle(title.c_str());
    {
        FILEOPENDIALOGOPTIONS opt = 0;
        if (SUCCEEDED(dlg->GetOptions(&opt)))
            dlg->SetOptions(opt | FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR | FOS_DONTADDTORECENT |
                            (folder ? FOS_PICKFOLDERS | FOS_PATHMUSTEXIST : FOS_OVERWRITEPROMPT));
    }
    {
        static const GUID kAssetExportGuid =
            { 0x3e6f1b52, 0x8a4d, 0x4c19, { 0xb2, 0x7e, 0x51, 0x0d, 0x9c, 0x43, 0xa6, 0x18 } };
        dlg->SetClientGuid(kAssetExportGuid);
    }
    if (!start_dir.empty()) {
        IShellItem *dir = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(start_dir.c_str(), nullptr, IID_PPV_ARGS(&dir))) && dir) {
            dlg->SetDefaultFolder(dir);
            dlg->SetFolder(dir);
            dir->Release();
        }
    }
    if (SUCCEEDED(dlg->Show(g_hwnd))) {
        IShellItem *item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item)) && item) {
            PWSTR wide = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &wide)) && wide) { out_path = wide; CoTaskMemFree(wide); }
            item->Release();
        }
    }
    dlg->Release();
    return !out_path.empty();
}

/* The Explorer worker owns the native dialog. No destination path crosses from JavaScript. */
bool ui_explorer_folder(std::string &path, std::string &error)
{
    UiFileDialogGuard dialog;
    if (!dialog.try_acquire()) {
        error = "Finish the other file dialog first.";
        return false;
    }
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (FAILED(hr)) {
        error = "Could not open the export folder picker.";
        return false;
    }
    std::wstring dir;
    bool chosen = ui_export_pick(true, L"Export the selected geometry into a folder", L"", L"", dir);
    CoUninitialize();
    if (!chosen) { error = "Export cancelled."; return false; }
    path = sh_webview_json::to_utf8(dir);
    return !path.empty();
}

struct UiExportProgress {
    bool folder;
    unsigned assets_done, assets_total;
    ULONGLONG last;
    sh_export_phase last_phase;
};

static void ui_export_progress(void *user, sh_export_phase phase, unsigned done, unsigned total)
{
    UiExportProgress &state = *static_cast<UiExportProgress *>(user);
    if (phase == SH_EXPORT_ASSETS) {
        state.assets_done = done;
        state.assets_total = total;
    }
    ULONGLONG now = GetTickCount64();
    if (state.last && now - state.last < 100 && (state.folder || state.last_phase == phase)) return;
    state.last = now;
    state.last_phase = phase;
    const wchar_t *stage = phase == SH_EXPORT_MATERIALS ? L"materials" : phase == SH_EXPORT_WRITING ? L"writing" : L"assets";
    std::wstring json = std::wstring(L"{\"kind\":\"exportAssetProgress\",\"op\":\"") + (state.folder ? L"folder" : L"asset")
        + L"\",\"stage\":\"" + stage + L"\",\"done\":" + std::to_wstring(done) + L",\"total\":" + std::to_wstring(total);
    if (state.folder)
        json += L",\"assetsDone\":" + std::to_wstring(state.assets_done) + L",\"assetsTotal\":" + std::to_wstring(state.assets_total);
    ui_export_queue(json + L"}", std::wstring(), true);
}

static bool ui_export_call(int op, const UiExportJob &job, const std::string &args, std::string &out)
{
    if (!SH_IFACE_HAS_SLOT(g_iface, assets)) return false;
    sh_assets_progress_call tracked = {};
    sh_assets_call &call = tracked.base;
    call.op = op;
    UiExportProgress progress = {job.folder};
    if (job.reports_progress && (op == SH_ASSETS_EXPORT || op == SH_ASSETS_EXPORT_FOLDER)) {
        call.op = job.folder ? SH_ASSETS_EXPORT_FOLDER_TRACKED : SH_ASSETS_EXPORT_TRACKED;
        tracked.notify = ui_export_progress;
        tracked.user = &progress;
    }
    call.kind = job.kind;
    call.name = job.name.c_str();
    call.stage = "";
    call.action = job.format.c_str();
    call.args = args.c_str();
    bool ok = g_iface->vtbl->assets(g_iface, &call) != 0;
    out = call.out ? call.out : "";
    ui_free_text(call.out);
    return ok;
}

static long long ui_export_num(const std::string &json, const char *key)
{
    std::string k = std::string("\"") + key + "\":";
    size_t at = json.find(k);
    if (at == std::string::npos) return -1;
    return _strtoi64(json.c_str() + at + k.size(), nullptr, 10);
}

static std::wstring ui_export_str(const std::string &json, const wchar_t *key)
{
    std::wstring v;
    sh_webview_json::get_string(ui_widen(json.c_str()), key, v);
    return v;
}

static std::string ui_export_errors(const std::string &json)
{
    size_t at = json.rfind("\"errors\":[");
    if (at == std::string::npos) return std::string();
    at += 10;
    size_t end = json.rfind(']');
    if (end == std::string::npos || end < at) return std::string();
    return json.substr(at, end - at);
}

static void ui_export_one(const UiExportJob &job, UiFileDialogGuard &dialog_guard)
{
    std::string plan, out;
    char vbuf[32];
    sprintf_s(vbuf, "%d", job.variant);
    if (!ui_export_call(SH_ASSETS_EXPORT, job, std::string("{\"plan\":true,\"variant\":") + vbuf + "}", plan)) {
        ui_export_fail(L"asset", plan);
        return;
    }
    const bool folder = plan.find("\"folder\":true") != std::string::npos;
    const std::wstring file_name = ui_export_str(plan, L"fileName");
    std::wstring picked;
    bool ok_pick = ui_export_pick(folder, folder ? L"Export " + job.label + L" into a folder" : L"Export " + job.label,
                                  file_name, job.start_dir, picked);
    dialog_guard.release();
    if (!ok_pick) {
        ui_export_queue(L"{\"kind\":\"exportAssetResult\",\"op\":\"asset\",\"cancelled\":true}");
        return;
    }
    const std::wstring keep = folder ? picked : sh_rawmap_picker::folder_of(picked);
    ui_export_queue(L"{\"kind\":\"exportAssetStarted\",\"op\":\"asset\",\"message\":"
                    + ui_export_qw(L"Exporting " + (file_name.empty() ? job.label : file_name) + L"...") + L"}", keep);

    const std::string p8 = sh_webview_json::to_utf8(picked);
    std::string args = "{\"path\":\"" + sh_webview_json::escape_utf8(p8) + "\",\"variant\":" + vbuf + "}";
    if (!ui_export_call(SH_ASSETS_EXPORT, job, args, out)) { ui_export_fail(L"asset", out); return; }
    long long count = ui_export_num(out, "count");
    std::wstring msg;
    if (folder) {
        msg = L"Exported " + std::to_wstring(count < 0 ? 0 : count) + (count == 1 ? L" file" : L" files") + L" to " + picked + L".";
    } else {
        size_t cut = picked.find_last_of(L"\\/");
        msg = L"Exported " + (cut == std::wstring::npos ? picked : picked.substr(cut + 1)) + L".";
        if (!ui_export_str(out, L"textureFolder").empty())
            msg += L" Keep the accompanying textures folder beside the GLB.";
    }
    ui_export_queue(L"{\"kind\":\"exportAssetResult\",\"op\":\"asset\",\"ok\":true,\"message\":" + ui_export_qw(msg)
                    + L",\"path\":" + ui_export_qw(picked) + L",\"exported\":" + std::to_wstring(count < 0 ? 0 : count) + L"}");
}

static void ui_export_folder(const UiExportJob &job, UiFileDialogGuard &dialog_guard)
{
    std::wstring dir;
    bool ok_pick = ui_export_pick(true, L"Export " + job.label + L" into a folder", std::wstring(), job.start_dir, dir);
    dialog_guard.release();
    if (!ok_pick) {
        ui_export_queue(L"{\"kind\":\"exportAssetResult\",\"op\":\"folder\",\"cancelled\":true}");
        return;
    }
    ui_export_queue(L"{\"kind\":\"exportAssetStarted\",\"op\":\"folder\",\"message\":"
                    + ui_export_qw(L"Exporting " + job.label + L"...") + L"}", dir);

    const std::string d8 = "\"" + sh_webview_json::escape_utf8(sh_webview_json::to_utf8(dir)) + "\"";
    long long start = 0, total = -1, exported = 0, skipped = 0, failed = 0;
    int nerr = 0;
    std::string errors, out;
    for (int guard = 0; guard <= SH_EXPORT_FOLDER_MAX_HOST / SH_EXPORT_FOLDER_SLICE_HOST + 1; ++guard) {
        char head[96];
        sprintf_s(head, "{\"start\":%lld,\"count\":%d,\"dir\":", start, SH_EXPORT_FOLDER_SLICE_HOST);
        if (!ui_export_call(SH_ASSETS_EXPORT_FOLDER, job, head + d8 + "}", out)) {
            if (total < 0) { ui_export_fail(L"folder", out); return; }
            failed += total - start;
            std::string why = out.empty() ? std::string("The export stopped.") : out;
            if (nerr < SH_EXPORT_ERRORS_HOST) {
                if (nerr++) errors += ",";
                errors += "{\"name\":\"" + sh_webview_json::escape_utf8(job.name) + "\",\"skipped\":false,\"why\":\""
                        + sh_webview_json::escape_utf8(why) + "\"}";
            }
            break;
        }
        long long t = ui_export_num(out, "total"), next = ui_export_num(out, "next");
        if (t < 0 || next < start) { ui_export_fail(L"folder", "The export answered in a form this build does not read."); return; }
        total = t;
        long long e = ui_export_num(out, "exported"), s = ui_export_num(out, "skipped"), f = ui_export_num(out, "failed");
        exported += e > 0 ? e : 0; skipped += s > 0 ? s : 0; failed += f > 0 ? f : 0;
        std::string slice = ui_export_errors(out);
        for (size_t i = 0; i < slice.size() && nerr < SH_EXPORT_ERRORS_HOST;) {
            size_t open = slice.find('{', i);
            if (open == std::string::npos) break;
            bool in = false;
            size_t j = open;
            for (; j < slice.size(); ++j) {
                char c = slice[j];
                if (in) { if (c == '\\') ++j; else if (c == '"') in = false; }
                else if (c == '"') in = true;
                else if (c == '}') break;
            }
            if (j >= slice.size()) break;
            if (nerr++) errors += ",";
            errors += slice.substr(open, j + 1 - open);
            i = j + 1;
        }
        start = next;
        if (start >= total) break;
        if (!job.reports_progress) {
            ui_export_queue(L"{\"kind\":\"exportAssetProgress\",\"op\":\"folder\",\"done\":" + std::to_wstring(start)
                            + L",\"total\":" + std::to_wstring(total) + L"}");
        }
    }
    if (total < 0) total = 0;
    std::wstring msg;
    if (!total) msg = L"There was nothing to export in " + job.label + L".";
    else {
        msg = L"Exported " + std::to_wstring(exported) + L" of " + std::to_wstring(total) + L" to " + dir;
        if (skipped) msg += L"; " + std::to_wstring(skipped) + L" skipped";
        if (failed) msg += L"; " + std::to_wstring(failed) + L" failed";
        msg += L".";
    }
    ui_export_queue(L"{\"kind\":\"exportAssetResult\",\"op\":\"folder\",\"ok\":true,\"message\":" + ui_export_qw(msg)
                    + L",\"outDir\":" + ui_export_qw(dir) + L",\"total\":" + std::to_wstring(total)
                    + L",\"exported\":" + std::to_wstring(exported) + L",\"skipped\":" + std::to_wstring(skipped)
                    + L",\"failed\":" + std::to_wstring(failed) + L",\"errors\":[" + ui_widen(errors.c_str()) + L"]}");
}

static DWORD WINAPI export_thread(LPVOID param)
{
    UiExportJob *job = (UiExportJob *)param;
    UiFileDialogGuard dialog_guard;
    dialog_guard.adopt();
    HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    std::string capabilities;
    job->reports_progress = ui_export_call(SH_ASSETS_STAGES, *job, "{}", capabilities)
                         && capabilities.find("\"exportProgress\":true") != std::string::npos;
    if (job->folder) ui_export_folder(*job, dialog_guard);
    else ui_export_one(*job, dialog_guard);
    dialog_guard.release();
    if (SUCCEEDED(init)) CoUninitialize();
    delete job;
    InterlockedExchange(&g_export_busy, 0);
    return 0;
}

void ui_begin_export(const std::wstring &json, bool folder)
{
    const wchar_t *op = folder ? L"folder" : L"asset";
    if (!SH_IFACE_HAS_SLOT(g_iface, assets)) { ui_export_fail(op, "This build of Snapmap+ cannot export assets."); return; }
    if (InterlockedCompareExchange(&g_export_busy, 1, 0) != 0) {
        ui_post_json((std::wstring(L"{\"kind\":\"exportAssetResult\",\"op\":\"") + op
                      + L"\",\"ok\":false,\"busy\":true,\"message\":\"An export or file dialog is already open.\"}").c_str());
        return;
    }
    if (InterlockedCompareExchange(&g_file_dialog_busy, 1, 0) != 0) {
        InterlockedExchange(&g_export_busy, 0);
        ui_post_json((std::wstring(L"{\"kind\":\"exportAssetResult\",\"op\":\"") + op
                      + L"\",\"ok\":false,\"message\":\"An export or file dialog is already open.\"}").c_str());
        return;
    }
    UiExportJob *job = new UiExportJob();
    std::wstring name, format, type;
    job->folder = folder;
    sh_webview_json::get_int(json, L"assetKind", &job->kind);
    sh_webview_json::get_string(json, L"type", type);
    if (folder) {
        sh_webview_json::get_string(json, L"prefix", name);
        sh_webview_json::get_string(json, L"mode", format);
        job->label = name.empty() ? (type.empty() ? std::wstring(L"this category") : type) : name;
    } else {
        sh_webview_json::get_string(json, L"name", name);
        sh_webview_json::get_string(json, L"format", format);
        sh_webview_json::get_int(json, L"variant", &job->variant);
        if (job->variant < 0) job->variant = 0;
        size_t cut = name.find_last_of(L'/');
        job->label = cut == std::wstring::npos ? name : name.substr(cut + 1);
    }
    job->name = sh_webview_json::to_utf8(name);
    job->format = sh_webview_json::to_utf8(format);
    job->start_dir = ui_pick_start_folder(sh_rawmap_picker::KIND_ASSET_EXPORT);
    if (!folder && job->name.empty()) {
        delete job;
        InterlockedExchange(&g_file_dialog_busy, 0);
        InterlockedExchange(&g_export_busy, 0);
        ui_export_fail(op, "Select an asset to export first.");
        return;
    }
    HANDLE h = CreateThread(nullptr, 8u << 20, export_thread, job, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (!h) {
        delete job;
        InterlockedExchange(&g_file_dialog_busy, 0);
        InterlockedExchange(&g_export_busy, 0);
        ui_export_fail(op, "Snapmap+ could not start the export.");
        return;
    }
    CloseHandle(h);
}

void ui_poll_export()
{
    if (InterlockedCompareExchange(&g_export_ready, 0, 0) == 0) return;
    std::vector<UiExportMsg> msgs;
    InterlockedExchange(&g_export_ready, 0);
    AcquireSRWLockExclusive(&g_export_lock);
    msgs.swap(g_export_msgs);
    ReleaseSRWLockExclusive(&g_export_lock);
    for (const UiExportMsg &m : msgs) {
        if (!m.keep_dir.empty() && SH_IFACE_HAS_SLOT(g_iface, config_set_json)) {
            const char *key = sh_rawmap_picker::folder_config_key(sh_rawmap_picker::KIND_ASSET_EXPORT);
            std::string value = sh_rawmap_picker::folder_to_config(m.keep_dir);
            if (g_iface->vtbl->config_set_json(g_iface, key, value.c_str()) == SH_CONFIG_SET_REJECTED)
                ui_logp("dialogs: could not keep the folder for %s", key);
        }
        ui_post_json(m.json.c_str());
    }
}
