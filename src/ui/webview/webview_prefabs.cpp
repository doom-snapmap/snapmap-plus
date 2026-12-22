/* Prefabs, folders, module prefabs, budget table/usage, and the prefabs folder watcher. */
#include "webview_state.h"

#include <shlobj.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>

#include "folder_watch.h"
#include "prefab_block.h"
#include "prefab_grab.h"
#include "prefab_host.h"

/* ---- Placement and watch state ----------------------------------------------------------------- */

static int           g_editor_context_last = 0;
static int           g_editor_mode_last = -1;       /* entityMode | blueprint << 1; -1 posts on next check */
static int           g_editor_modules_last = -2;    /* Blueprint modules selected at last editorMode post */

/* A placement to resume once its carried content has been prepared. */
static int           g_mods_wait_seq = 0;
static int           g_mods_wait_context = 0;
static std::string   g_mods_wait_name, g_mods_wait_folder, g_mods_wait_body;

/* Module placement outcome polling. */
static bool          g_module_place_is_asset = false;
static int           g_module_place_seq = 0;        /* placement being followed, 0 = none */
static ULONGLONG     g_module_place_deadline = 0;
static std::string   g_module_place_name, g_module_place_folder;

/* Object Load/Place outcome polling. */
static bool          g_place_wait = false;
static int           g_place_wait_seq = 0;
static ULONGLONG     g_place_wait_deadline = 0;
static std::string   g_place_wait_name, g_place_wait_folder;

/* The prefab the player may be holding in the 3D view, by kind; prefab_watch says whether one is. */
static std::string   g_held_obj_name, g_held_obj_folder;
static int           g_held_obj_seq = -1;

/* Budget table / live usage polling. */
static bool          g_budget_wanted = false;
static unsigned      g_budget_sent_gen = 0;
static bool          g_usage_wanted = false;
static sh_prefab_host::usage_gate g_usage_gate;

/* ---- Backend slot wrappers --------------------------------------------------------------------- */

static int ui_prefab_watch_seh(sh_prefab_watch *w)
{
    memset(w, 0, sizeof *w);
    w->modules_selected = -1;
    if (!SH_IFACE_HAS_SLOT(g_iface, prefab_watch)) return -1;
    __try { return g_iface->vtbl->prefab_watch(g_iface, w); }
    __except (EXCEPTION_EXECUTE_HANDLER) { memset(w, 0, sizeof *w); w->modules_selected = -1; return -1; }
}

int ui_prefab_watch(sh_prefab_watch *w, std::string *reason)
{
    int r = ui_prefab_watch_seh(w);
    std::string text = ui_take(w->place_reason);
    w->place_reason = nullptr;
    if (reason) *reason = text;
    return r;
}

/* Object placements share one native decision sequence. Check before resolving a prefab,
 * which can also change the serving scope of a paste that is still in hand. */
const char *ui_placement_blocked(sh_prefab_watch &watch)
{
    if (ui_new_entity_pending() || g_mods_wait_seq || g_module_place_seq || g_place_wait)
        return "Another placement is in progress. Wait for it to finish and try again.";
    if (ui_prefab_watch(&watch) != 1)
        return "Open a map in the editor and try again.";
    if (watch.held != SH_PREFAB_HELD_NONE)
        return "Place the item in hand or press Esc to cancel it, then try again.";
    return nullptr;
}

static int ui_prefab_grab_status(sh_prefab_grab_info *info)
{
    memset(info, 0, sizeof *info);
    info->outside = -1.0f;
    if (!SH_IFACE_HAS_SLOT(g_iface, prefab_grab_status)) return SH_PREFAB_GRAB_UNCHECKED;
    __try { return g_iface->vtbl->prefab_grab_status(g_iface, info); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return SH_PREFAB_GRAB_UNCHECKED; }
}

static int ui_module_prefab_seh(sh_module_prefab_call *call)
{
    int failed = call->op == SH_MODULE_PREFAB_MODS_RECORD ? -1 : 0;
    if (!SH_IFACE_HAS_SLOT(g_iface, module_prefab)) return failed;
    __try { return g_iface->vtbl->module_prefab(g_iface, call); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return failed; }
}

int ui_module_prefab_call(sh_module_prefab_call *call, std::string *out)
{
    call->out = nullptr;
    int r = ui_module_prefab_seh(call);
    std::string text = ui_take(call->out);
    call->out = nullptr;
    if (out) *out = text;
    return r;
}

/* ---- Prefab path and file helpers -------------------------------------------------------------- */

bool ui_prefab_dir(const std::string &folder, std::string &out)
{
    out.clear();
    if (!folder.empty() && !ui_valid_name(folder)) return false;
    if (!g_iface || !g_iface->vtbl || !g_iface->vtbl->resolve_prefab_path) return false;
    std::string prefix = folder.empty() ? "prefabs/" : ("prefabs/" + folder + "/");
    out = ui_take(g_iface->vtbl->resolve_prefab_path(g_iface, prefix.c_str(), ""));
    return !out.empty();
}

bool ui_prefab_file_path(const std::string &folder, const std::string &name, std::string &out)
{
    out.clear();
    if (!folder.empty() && !ui_valid_name(folder)) return false;
    if (!ui_valid_name(name)) return false;
    if (!g_iface || !g_iface->vtbl || !g_iface->vtbl->resolve_prefab_path) return false;
    std::string prefix = folder.empty() ? "prefabs/" : ("prefabs/" + folder + "/");
    std::string fname = name + ".json";
    out = ui_take(g_iface->vtbl->resolve_prefab_path(g_iface, prefix.c_str(), fname.c_str()));
    return !out.empty();
}

static void ui_list_json_dir(const std::string &dirPath, std::vector<std::string> &names)
{
    std::wstring pattern = ui_wpath(dirPath.c_str()) + L"*.json";
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::string fn = sh_webview_json::to_utf8(fd.cFileName);
        if (fn.size() > 5 && fn.compare(fn.size() - 5, 5, ".json") == 0) {
            std::string stem = fn.substr(0, fn.size() - 5);
            if (stem.size() > 5 && stem.compare(stem.size() - 5, 5, ".meta") == 0) continue;
            names.push_back(stem);
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(names.begin(), names.end());
}

static int ui_recycle_file(const char *path)
{
    wchar_t full[MAX_PATH + 2];
    std::wstring wide = ui_widen(path);
    if (!wide.empty()) {
        DWORD len = GetFullPathNameW(wide.c_str(), MAX_PATH, full, NULL);
        if (len > 0 && len < MAX_PATH) {
            full[len + 1] = 0;   /* double NUL: one path */
            SHFILEOPSTRUCTW op;
            memset(&op, 0, sizeof op);
            op.wFunc = FO_DELETE;
            op.pFrom = full;
            op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
            if (SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted &&
                GetFileAttributesW(full) == INVALID_FILE_ATTRIBUTES) return 1;
        }
    }
    ui_log((std::string("recycle: the Recycle Bin did not take ") + path + "; deleting it outright").c_str());
    return DeleteFileW(ui_wpath(path).c_str()) ? 1 : 0;
}

static std::string ui_prefab_view(const char *path, const std::string *text, int *source = nullptr, std::string *fileType = nullptr)
{
    std::string tail, out;
    const bool details = text != nullptr;
    bool is_tail = false;
    if (!text) {
        FILE *fp = ui_open(path, L"rb");
        if (fp) {
            _fseeki64(fp, 0, SEEK_END); long long sz = _ftelli64(fp);
            for (long long take = 1024 * 1024;; take *= 2) {
                if (take > sz) take = sz;
                tail.assign((size_t)(take > 0 ? take : 0), '\0');
                if (take > 0) {
                    _fseeki64(fp, sz - take, SEEK_SET);
                    tail.resize(fread(&tail[0], 1, (size_t)take, fp));
                }
                is_tail = take < sz;
                if (!is_tail || sh_prefab_block_find_tail(tail.data(), tail.size(), nullptr) == 1) break;
            }
            fclose(fp);
        }
        text = &tail;
    }
    if (fileType) *fileType = sh_prefab_host::top_type_of_tail(text->data(), text->size());
    sh_module_prefab_call call;
    memset(&call, 0, sizeof call);
    call.op = details ? SH_MODULE_PREFAB_META_INSPECT : SH_MODULE_PREFAB_META_READ;
    call.text = text->c_str();
    call.text_len = text->size();
    call.tail = is_tail ? 1 : 0;
    call.path = path;
    int r = ui_module_prefab_call(&call, &out);
    if (details && r == 0 && out.empty()) {
        /* A backend predating full inspection can still read the stored metadata. */
        call.op = SH_MODULE_PREFAB_META_READ;
        r = ui_module_prefab_call(&call, &out);
    }
    if (source) *source = r;
    return r < 0 ? std::string() : out;
}

/* True when the prefab's details are in its own file (or it has none), so renaming or recycling that one
 * file leaves nothing behind. A prefab an earlier release saved waits for the installer to convert it. */
static bool ui_prefab_details_in_file(const std::string &path, const wchar_t **reason)
{
    int source = 0;
    ui_prefab_view(path.c_str(), nullptr, &source);
    if (source == 0 || source == 1) return true;
    *reason = source == 2 ? L"This prefab was saved by an earlier Snapmap+. Run the Snapmap+ installer to update it."
                          : L"The prefab could not be checked.";
    return false;
}

/* Move a prefab to another folder of the library. This is file organization and needs no check of the
 * prefab: a prefab an earlier release saved moves too, with the details file beside it. Both paths come from
 * ui_prefab_file_path, which keeps them inside prefabs/. */
static int ui_move_prefab_file(const std::string &from, const std::string &to, const wchar_t **reason)
{
    DWORD failed = ERROR_SUCCESS;
    int r = sh_prefab_host::move_with_sidecar(from, to,
        [](const std::string &p) { return ui_exists(p.c_str()); },
        [&failed](const std::string &a, const std::string &b) {
            if (ui_move(a.c_str(), b.c_str())) return true;
            if (failed == ERROR_SUCCESS) failed = GetLastError();
            return false;
        });
    if (r == sh_prefab_host::MOVE_OK) return 1;
    if (r == sh_prefab_host::MOVE_SIDECAR_TAKEN) { *reason = L"exists"; return 0; }
    SetLastError(failed);
    *reason = ui_fs_reason();
    return 0;
}

/* ---- Create / Delete / Rename / Move / Folder operations --------------------------------------- */

struct UiCreateMain {
    char *json;
    int  count, hovered, pre, grab_status;
    sh_prefab_grab_info grab;
};

static int ui_create_prefab_main(void *ctx)
{
    UiCreateMain *c = (UiCreateMain *)ctx;
    std::vector<int> sel;
    c->count = ui_get_selection(sel);
    bool have_hover = g_iface->vtbl->hovered_id != nullptr;
    c->hovered = have_hover ? ui_hovered_id_seh() : -1;
    c->pre = sh_prefab_host::create_precheck(sel.data(), c->count, c->hovered, have_hover);
    if (c->pre != sh_prefab_host::CREATE_GO) return 1;
    c->json = ui_serialize_selection_raw();
    c->grab_status = ui_prefab_grab_status(&c->grab);
    return 1;
}

static int ui_apply_create_prefab(const std::string &name)
{
    int result = -1;
    ui_logp("create-prefab: START name='%s'", name.c_str());
    if (!g_iface || !g_iface->vtbl || !g_iface->vtbl->resolve_prefab_path || !g_iface->vtbl->serialize_selection || name.empty()) {
        ui_log("create-prefab: ABORT (iface/slot/name missing)");
        return result;
    }
    if (!ui_valid_name(name)) {
        ui_log("create-prefab: ABORT (the name is not one Windows can hold)");
        return result;
    }
    std::string fname = name + ".json";
    std::string path = ui_take(g_iface->vtbl->resolve_prefab_path(g_iface, "prefabs/", fname.c_str()));
    if (path.empty()) {
        ui_log("create-prefab: ABORT (resolve_prefab_path failed)");
        return result;
    }
    UiCreateMain cm;
    memset(&cm, 0, sizeof cm);
    cm.pre = sh_prefab_host::CREATE_GO;
    if (!ui_on_main(ui_create_prefab_main, &cm, UI_MAIN_WAIT_MS)) {
        ui_log("create-prefab: ABORT (the game did not run the request within the wait)");
        return 7;
    }
    if (cm.pre != sh_prefab_host::CREATE_GO) {
        ui_logp("create-prefab: ABORT (%s; %d selected, hovered %d)",
                    cm.pre == sh_prefab_host::CREATE_EMPTY ? "nothing selected"
                    : cm.pre == sh_prefab_host::CREATE_NO_HOVER ? "not hovering an entity in the selection"
                    : "hovering an entity that is not selected", cm.count, cm.hovered);
        return cm.pre;
    }
    std::string buf = ui_take(cm.json);
    int n = (int)buf.size();
    int grab_status = cm.grab_status;
    const sh_prefab_grab_info &grab = cm.grab;
    ui_logf("create-prefab: serialize_selection returned n=%lu", (unsigned long)n);
    if (n <= 0) {
        if (grab_status == SH_PREFAB_GRAB_REFUSED) {
            ui_log("create-prefab: ABORT (no finite grab frame could be built from the hovered entity)");
            return 3;
        }
        ui_log("create-prefab: ABORT (the editor's copy check refused the selection)");
        return 5;
    }
    if (grab_status == SH_PREFAB_GRAB_CORRECTED) {
        ui_logp("create-prefab: grab point corrected -- the view-centre line missed the hovered entity "
                    "(native grabDistance=%g, %g units outside it); saved grabDistance=%g from its centre",
                    (double)grab.native_distance, (double)grab.outside, (double)grab.distance);
    } else if (grab_status == SH_PREFAB_GRAB_UNCHECKED) {
        double d = 0.0;
        if (sh_prefab_grab_json_check(buf.c_str(), (size_t)n, &d) == 0) {
            ui_logp("create-prefab: ABORT (grabDistance=%g: the view-centre line missed the hovered entity and "
                        "this backend cannot rebuild the frame)", d);
            return 3;
        }
    }
    sh_module_prefab_call call = {};
    call.op = SH_MODULE_PREFAB_MODS_RECORD;
    call.text = buf.c_str();
    call.text_len = buf.size();
    call.path = path.c_str();
    int rows = ui_module_prefab_call(&call);
    if (rows < 0) {
        ui_log("create-prefab: could not save the selection with its required content");
        return 6;
    }
    ui_logf("create-prefab: saved selection with %d required content row(s)", rows);
    return 1;
}

void ui_exec_create_prefab(const std::string &name)
{
    int result = ui_apply_create_prefab(name);
    std::wstring m = L"{\"kind\":\"createPrefabResult\",\"result\":"; m += std::to_wstring(result);
    m += L",\"name\":\""; m += sh_webview_json::escape_wide(name.c_str()); m += L"\"";
    m += L"}";
    ui_post_json(m.c_str());
    if (result == 1) ui_send_prefabs();
}

void ui_exec_create_module_prefab(const std::string &name)
{
    int result = -1;
    std::string summary, message;
    if (name.empty() || !ui_valid_name(name)) {
        ui_log("create-module-prefab: ABORT (name rejected)");
    } else {
        std::string path, out;
        if (!ui_prefab_file_path("", name, path)) {
            ui_log("create-module-prefab: ABORT (resolve_prefab_path failed)");
        } else if (ui_exists(path.c_str())) {
            result = 0;
            ui_log("create-module-prefab: REFUSED (a prefab with that name exists)");
        } else {
            sh_module_prefab_call call;
            memset(&call, 0, sizeof call);
            call.op = SH_MODULE_PREFAB_SAVE;
            call.path = path.c_str();
            int r = ui_module_prefab_call(&call, &out);
            result = (r == 1 || r == -2 || r == -3) ? r : -1;
            if (r == 1) summary = out;
            else message = out;
            ui_log(("create-module-prefab: name='" + name + "' result=" + std::to_string(r) + " " +
                    (r == 1 ? std::string() : out)).c_str());
        }
    }
    std::wstring m = L"{\"kind\":\"createModulePrefabResult\",\"result\":"; m += std::to_wstring(result);
    m += L",\"name\":\""; m += sh_webview_json::escape_wide(name.c_str()); m += L"\",\"summary\":";
    if (result == 1 && !summary.empty() && summary[0] == '{') {
        std::wstring w(summary.begin(), summary.end());
        m += w;
    } else m += L"{}";
    if (result != 1 && !message.empty()) {
        m += L",\"message\":\""; m += sh_webview_json::escape_wide(message.c_str()); m += L"\"";
    }
    m += L"}";
    ui_post_json(m.c_str());
    if (result == 1) ui_send_prefabs();
}

static int ui_delete_one_prefab(const std::string &folder, const std::string &name, const wchar_t **reason)
{
    *reason = L"";
    if (name.empty()) return -1;
    std::string path;
    if (!ui_prefab_file_path(folder, name, path)) return -1;
    if (!ui_prefab_details_in_file(path, reason)) return 0;
    int result = ui_recycle_file(path.c_str());
    if (result != 1) *reason = ui_fs_reason();
    return result;
}

static void ui_prefab_sweep_cache()
{
    sh_module_prefab_call call;
    memset(&call, 0, sizeof call);
    call.op = SH_MODULE_PREFAB_SWEEP;
    (void)ui_module_prefab_call(&call);
}

void ui_exec_delete_prefab(const std::string &name, const std::string &folder)
{
    const wchar_t *reason = L"";
    int result = ui_delete_one_prefab(folder, name, &reason);
    std::wstring m = L"{\"kind\":\"deletePrefabResult\",\"result\":"; m += std::to_wstring(result);
    m += L",\"reason\":\""; m += reason; m += L"\"";
    m += L",\"name\":\""; m += sh_webview_json::escape_wide(name.c_str()); m += L"\"}";
    ui_post_json(m.c_str());
    if (result == 1) {
        ui_send_prefabs();
        ui_prefab_sweep_cache();
    }
}

void ui_exec_delete_prefabs(const std::vector<std::string> &names, const std::vector<std::string> &folders)
{
    int deleted = 0, failed = 0;
    const wchar_t *reason = L"";
    for (size_t i = 0; i < names.size(); i++) {
        const std::string &folder = i < folders.size() ? folders[i] : std::string();
        const wchar_t *why = L"";
        if (ui_delete_one_prefab(folder, names[i], &why) == 1) deleted++;
        else { if (!failed) reason = why; failed++; }
    }
    std::wstring m = L"{\"kind\":\"deletePrefabsResult\",\"deleted\":"; m += std::to_wstring(deleted);
    m += L",\"failed\":"; m += std::to_wstring(failed);
    m += L",\"reason\":\""; m += reason; m += L"\"}";
    ui_post_json(m.c_str());
    if (deleted) {
        ui_send_prefabs();
        ui_prefab_sweep_cache();
    }
}

void ui_exec_rename_prefab(const std::string &old_name, const std::string &new_name, const std::string &folder)
{
    int result = -1;
    const wchar_t *reason = L"";
    if (!old_name.empty() && !new_name.empty()) {
        std::string oldp, newp;
        if (ui_prefab_file_path(folder, old_name, oldp) && ui_prefab_file_path(folder, new_name, newp)) {
            if (!ui_prefab_details_in_file(oldp, &reason)) {
                result = 0;
            } else {
                result = ui_move(oldp.c_str(), newp.c_str()) ? 1 : 0;
                reason = result == 1 ? L"" : ui_fs_reason();
            }
        }
    }
    std::wstring m = L"{\"kind\":\"renamePrefabResult\",\"result\":"; m += std::to_wstring(result);
    m += L",\"reason\":\""; m += reason; m += L"\"";
    m += L",\"oldName\":\""; m += sh_webview_json::escape_wide(old_name.c_str());
    m += L"\",\"newName\":\""; m += sh_webview_json::escape_wide(new_name.c_str()); m += L"\"}";
    ui_post_json(m.c_str());
    if (result == 1) ui_send_prefabs();
}

static int ui_move_one_prefab(const std::string &from, const std::string &name, const std::string &to,
                               const wchar_t **reason)
{
    *reason = L"";
    if (name.empty()) return -1;
    std::string oldp, newp;
    if (!ui_prefab_file_path(from, name, oldp)) return -1;
    if (!ui_prefab_file_path(to, name, newp)) return -1;
    return ui_move_prefab_file(oldp, newp, reason);
}

void ui_exec_move_prefab(const std::string &name, const std::string &from, const std::string &to)
{
    const wchar_t *reason = L"";
    int result = ui_move_one_prefab(from, name, to, &reason);
    std::wstring m = L"{\"kind\":\"movePrefabResult\",\"result\":"; m += std::to_wstring(result);
    m += L",\"reason\":\""; m += reason; m += L"\"";
    m += L",\"name\":\""; m += sh_webview_json::escape_wide(name.c_str());
    m += L"\",\"toFolder\":\""; m += sh_webview_json::escape_wide(to.c_str()); m += L"\"}";
    ui_post_json(m.c_str());
    if (result == 1) ui_send_prefabs();
}

void ui_exec_move_prefabs(const std::vector<std::string> &names, const std::vector<std::string> &froms, const std::string &to)
{
    std::vector<std::string> moved;
    int failed = 0;
    const wchar_t *reason = L"";
    for (size_t i = 0; i < names.size(); i++) {
        const std::string &from = i < froms.size() ? froms[i] : std::string();
        const wchar_t *why = L"";
        if (ui_move_one_prefab(from, names[i], to, &why) == 1) moved.push_back(names[i]);
        else { if (!failed) reason = why; failed++; }
    }
    std::wstring m = L"{\"kind\":\"movePrefabsResult\",\"moved\":[";
    for (size_t i = 0; i < moved.size(); i++) {
        if (i) m += L",";
        m += L"\""; m += sh_webview_json::escape_wide(moved[i].c_str()); m += L"\"";
    }
    m += L"],\"failed\":"; m += std::to_wstring(failed);
    m += L",\"reason\":\""; m += reason; m += L"\"";
    m += L",\"toFolder\":\""; m += sh_webview_json::escape_wide(to.c_str()); m += L"\"}";
    ui_post_json(m.c_str());
    if (!moved.empty()) ui_send_prefabs();
}

void ui_exec_create_folder(const std::string &name)
{
    int result = -1;
    const wchar_t *reason = L"";
    if (!name.empty()) {
        std::string dir;
        if (ui_prefab_dir(name, dir)) {
            ui_strip_trailing_sep(dir);
            if (CreateDirectoryW(ui_wpath(dir.c_str()).c_str(), nullptr)) result = 1;
            else { reason = ui_fs_reason(); result = 0; }
        }
    }
    std::wstring m = L"{\"kind\":\"createFolderResult\",\"result\":"; m += std::to_wstring(result);
    m += L",\"reason\":\""; m += reason; m += L"\"";
    m += L",\"name\":\""; m += sh_webview_json::escape_wide(name.c_str()); m += L"\"}";
    ui_post_json(m.c_str());
    if (result == 1) ui_send_prefabs();
}

void ui_exec_rename_folder(const std::string &old_name, const std::string &new_name)
{
    int result = -1;
    const wchar_t *reason = L"";
    if (!old_name.empty() && !new_name.empty()) {
        std::string oldd, newd;
        if (ui_prefab_dir(old_name, oldd) && ui_prefab_dir(new_name, newd)) {
            ui_strip_trailing_sep(oldd); ui_strip_trailing_sep(newd);
            result = ui_move(oldd.c_str(), newd.c_str()) ? 1 : 0;
            reason = result == 1 ? L"" : ui_fs_reason();
        }
    }
    std::wstring m = L"{\"kind\":\"renameFolderResult\",\"result\":"; m += std::to_wstring(result);
    m += L",\"reason\":\""; m += reason; m += L"\"";
    m += L",\"oldName\":\""; m += sh_webview_json::escape_wide(old_name.c_str());
    m += L"\",\"newName\":\""; m += sh_webview_json::escape_wide(new_name.c_str()); m += L"\"}";
    ui_post_json(m.c_str());
    if (result == 1) ui_send_prefabs();
}

static int ui_apply_delete_folder(const std::string &name)
{
    if (name.empty()) return -1;
    std::string dir, rootDir;
    if (!ui_prefab_dir(name, dir)) return -1;
    if (!ui_prefab_dir("", rootDir)) return -1;
    std::vector<std::string> items;
    ui_list_json_dir(dir, items);
    for (const auto &item : items) {
        if (ui_exists((rootDir + item + ".json").c_str()) ||
            ui_exists(sh_prefab_host::sidecar_path(rootDir + item + ".json").c_str())) return 0;
    }
    for (const auto &item : items) {
        const wchar_t *reason = L"";
        if (ui_move_prefab_file(dir + item + ".json", rootDir + item + ".json", &reason) != 1) return -1;
    }
    ui_strip_trailing_sep(dir);
    return RemoveDirectoryW(ui_wpath(dir.c_str()).c_str()) ? 1 : 0;
}

void ui_exec_delete_folder(const std::string &name)
{
    int result = ui_apply_delete_folder(name);
    std::wstring m = L"{\"kind\":\"deleteFolderResult\",\"result\":"; m += std::to_wstring(result);
    m += L",\"name\":\""; m += sh_webview_json::escape_wide(name.c_str()); m += L"\"}";
    ui_post_json(m.c_str());
    if (result == 1) ui_send_prefabs();
}

/* ---- Load / Place prefabs and module assets ---------------------------------------------------- */

static void ui_apply_place_module_prefab(const std::string &name, const std::string &folder, int context,
                                          const std::string &body, int &out_result, std::string &out_message)
{
    std::string msg;
    sh_module_prefab_call call;
    memset(&call, 0, sizeof call);
    call.op = SH_MODULE_PREFAB_PLACE;
    call.editor_context = context;
    call.text = body.c_str();
    call.text_len = body.size();
    int r = ui_module_prefab_call(&call, &msg);
    ui_log(("load-prefab: module prefab '" + name + "' place=" + std::to_string(r) + " seq=" +
            std::to_string(call.seq) + " (" + msg + ")").c_str());
    if (r == -6) {
        out_result = -6;
        out_message = msg;
        return;
    }
    if (r == 2 && call.seq > 0) {
        g_module_place_seq = call.seq;
        g_module_place_is_asset = false;
        g_module_place_deadline = GetTickCount64() + 10000;
        g_module_place_name = name;
        g_module_place_folder = folder;
        out_result = 2;
        return;
    }
    out_result = (r == -1 || r == -4 || r == -7) ? r : 0;
    out_message = msg;
}

static bool ui_resolve_prefab_mods(const std::string &name, const std::string &folder, int context, int resume_seq,
                                    std::string &body, int &out_result, std::string &out_message)
{
    std::string path, msg;
    if (!context || !SH_IFACE_HAS_SLOT(g_iface, module_prefab)) {
        out_result = -7;
        out_message = "Open a map in the editor and try Load / Place again.";
        return false;
    }
    if (!ui_prefab_file_path(folder, name, path)) path.clear();
    sh_module_prefab_call call;
    memset(&call, 0, sizeof call);
    call.op = SH_MODULE_PREFAB_MODS_RESOLVE;
    call.editor_context = context;
    if (resume_seq) {
        call.seq = resume_seq;
        bool same = folder == g_mods_wait_folder && name == g_mods_wait_name && body == g_mods_wait_body;
        g_mods_wait_body.clear();
        if (!same) {
            out_result = -7;
            out_message = "The prefab changed while its content was being prepared. Place it again to use the new version.";
            return false;
        }
    }
    call.text = body.c_str();
    call.text_len = body.size();
    call.path = path.c_str();
    call.name = name.c_str();
    int r = ui_module_prefab_call(&call, &msg);
    ui_log(("load-prefab: mods of '" + name + "' resolve=" + std::to_string(r) + " seq=" +
            std::to_string(call.seq)).c_str());
    if (r == 1) {
        if (!msg.empty()) body.swap(msg);
        return true;
    }
    if (r == 2 && call.seq > 0) {
        g_mods_wait_seq = call.seq;
        g_mods_wait_context = context;
        g_mods_wait_name = name;
        g_mods_wait_folder = folder;
        g_mods_wait_body = body;
        out_result = 3;
        out_message = msg;
        return false;
    }
    out_result = r == -6 ? -6 : -7;
    out_message = !msg.empty() ? msg : "This prefab's mods could not be checked, so it was not placed. Try again.";
    return false;
}

static void ui_apply_load_prefab(const std::string &name, const std::string &folder, int context, int resume_seq,
                                  int place_seq, int &out_result, bool &out_modules, std::string &out_message)
{
    out_result = -1;
    out_modules = false;
    out_message.clear();
    if (name.empty()) return;
    if (!g_iface || !g_iface->vtbl || !g_iface->vtbl->apply_edit) { ui_log("load-prefab: ABORT (iface/slot missing)"); return; }
    std::string path;
    if (!ui_prefab_file_path(folder, name, path)) {
        ui_log("load-prefab: ABORT (resolve_prefab_path failed)");
        return;
    }
    FILE *fp = ui_open(path.c_str(), L"rb");
    if (!fp) { ui_log("load-prefab: ABORT (the file could not be opened)"); return; }
    fseek(fp, 0, SEEK_END); long sz = ftell(fp); fseek(fp, 0, SEEK_SET);
    std::string body;
    if (sz > 0) { body.resize((size_t)sz); size_t got = fread(&body[0], 1, (size_t)sz, fp); body.resize(got); }
    fclose(fp);
    if (body.empty()) { ui_log("load-prefab: ABORT (empty file)"); return; }

    if (sh_webview_json::top_level_type(body) == "idSnapMap") out_modules = true;
    if (!ui_resolve_prefab_mods(name, folder, context, resume_seq, body, out_result, out_message)) return;
    body.resize(sh_prefab_block_strip(&body[0], body.size()));
    if (out_modules) {
        ui_apply_place_module_prefab(name, folder, context, body, out_result, out_message);
        return;
    }

    sh_apply_item it; it.kind = SH_APPLY_PLACE_IN_MAP; it.id = context; it.text = body.c_str();
    out_result = ui_apply_edit_seh(&it, 1, "load-prefab");
    ui_logp("load-prefab: name='%s' queued=%d for map %d", name.c_str(), out_result, context);
    if (out_result == 1) {
        g_place_wait = true;
        g_place_wait_seq = place_seq;
        g_place_wait_deadline = GetTickCount64() + 2500;
        g_place_wait_name = name;
        g_place_wait_folder = folder;
    }
}

void ui_exec_load_prefab(const std::string &name, const std::string &folder, int context, int resume_seq)
{
    int result = -1;
    bool modules = false;
    std::string message;
    sh_prefab_watch watch = {};
    if (const char *blocked = ui_placement_blocked(watch)) {
        std::wstring m = L"{\"kind\":\"loadPrefabResult\",\"result\":-7,\"name\":\"";
        m += sh_webview_json::escape_wide(name.c_str());
        m += L"\",\"message\":\""; m += sh_webview_json::escape_wide(blocked); m += L"\"}";
        ui_post_json(m.c_str());
        return;
    }
    ui_apply_load_prefab(name, folder, context, resume_seq, watch.place_seq, result, modules, message);
    if (!(modules && result == 2) && !g_place_wait) {
        std::wstring m = L"{\"kind\":\"loadPrefabResult\",\"result\":"; m += std::to_wstring(result);
        m += L",\"name\":\""; m += sh_webview_json::escape_wide(name.c_str()); m += L"\"";
        if (modules) m += L",\"prefabKind\":\"modules\"";
        if (!message.empty()) {
            m += L",\"message\":\""; m += sh_webview_json::escape_wide(message.c_str()); m += L"\"";
        }
        m += L"}";
        ui_post_json(m.c_str());
    }
}

void ui_exec_place_module_asset(const std::string &module_name, const std::string &label, int context, const std::string &revision)
{
    int result = -1;
    std::string message;
    sh_prefab_watch watch = {};
    if (const char *blocked = ui_placement_blocked(watch)) {
        result = -7;
        message = blocked;
    } else if (!module_name.empty()) {
        if (!SH_IFACE_HAS_SLOT(g_iface, module_prefab)) {
            message = "Blueprint module placement is unavailable in this backend.";
        } else {
            sh_module_prefab_call st;
            memset(&st, 0, sizeof st);
            st.op = SH_MODULE_PREFAB_STATE;
            if (ui_module_prefab_call(&st) != 1 || !st.map_open || !st.editor_context) {
                result = -4;
                message = "Open a SnapMap in Blueprint mode first.";
            } else if (context != st.editor_context) {
                result = -7;
                message = SH_PREFAB_MAP_CHANGED;
            } else if (!st.blueprint) {
                result = -4;
                message = "Switch to Blueprint mode (Tab in the editor) to place as a room module.";
            } else {
                std::string msg;
                sh_module_prefab_call call;
                memset(&call, 0, sizeof call);
                call.op = SH_MODULE_PREFAB_PLACE_MODULE;
                call.editor_context = st.editor_context;
                call.name = revision.c_str();
                call.text = module_name.c_str();
                call.text_len = module_name.size();
                int r = ui_module_prefab_call(&call, &msg);
                ui_log(("place-module-asset: '" + module_name + "' r=" + std::to_string(r) +
                        " seq=" + std::to_string(call.seq) + " (" + msg + ")").c_str());
                if (r == 2 && call.seq > 0) {
                    g_module_place_seq = call.seq;
                    g_module_place_is_asset = true;
                    g_module_place_deadline = GetTickCount64() + 10000;
                    g_module_place_name = label.empty() ? module_name : label;
                    g_module_place_folder.clear();
                    return;   /* pending: posted by ui_poll_module_place */
                }
                result = r;
                message = msg;
            }
        }
    }
    std::wstring m = L"{\"kind\":\"placeModuleAssetResult\",\"result\":";
    m += std::to_wstring(result);
    m += L",\"label\":\""; m += sh_webview_json::escape_wide(label.c_str());
    m += L"\",\"message\":\""; m += sh_webview_json::escape_wide(message.c_str()); m += L"\"}";
    ui_post_json(m.c_str());
}

void ui_poll_module_place()
{
    if (!g_module_place_seq) return;
    std::string msg;
    sh_module_prefab_call call;
    memset(&call, 0, sizeof call);
    call.op = SH_MODULE_PREFAB_STATUS;
    call.seq = g_module_place_seq;
    int r = ui_module_prefab_call(&call, &msg);
    bool late = GetTickCount64() > g_module_place_deadline;
    if (r == 2 && !late) return;
    if (r == 2) r = 0;
    std::wstring m;
    if (g_module_place_is_asset) {
        m = L"{\"kind\":\"placeModuleAssetResult\",\"result\":"; m += std::to_wstring(r);
        m += L",\"label\":\""; m += sh_webview_json::escape_wide(g_module_place_name.c_str());
        m += L"\",\"message\":\""; m += sh_webview_json::escape_wide(msg.c_str()); m += L"\"}";
    } else {
        m = L"{\"kind\":\"loadPrefabResult\",\"result\":"; m += std::to_wstring(r);
        m += L",\"name\":\""; m += sh_webview_json::escape_wide(g_module_place_name.c_str());
        m += L"\",\"prefabKind\":\"modules\",\"message\":\""; m += sh_webview_json::escape_wide(msg.c_str()); m += L"\"}";
    }
    ui_post_json(m.c_str());
    ui_log(("load-prefab: module placement " + std::to_string(g_module_place_seq) + " finished " + std::to_string(r) +
            " (" + msg + ")").c_str());
    g_module_place_seq = 0;
    g_module_place_is_asset = false;
}

void ui_poll_place_outcome()
{
    if (!g_place_wait) return;
    sh_prefab_watch watch;
    std::string reason;
    bool decided = ui_prefab_watch(&watch, &reason) >= 0 && watch.place_seq != g_place_wait_seq;
    if (!decided && GetTickCount64() < g_place_wait_deadline) return;
    g_place_wait = false;
    const char *placed = !decided ? "unknown"
                       : watch.place_result == SH_PREFAB_PLACE_QUEUED ? "queued"
                       : watch.place_result == SH_PREFAB_PLACE_STAGED ? "staged" : "failed";
    if (decided && watch.place_result == SH_PREFAB_PLACE_QUEUED) {
        g_held_obj_name = g_place_wait_name;
        g_held_obj_folder = g_place_wait_folder;
        g_held_obj_seq = watch.place_seq;
    }
    std::wstring m = L"{\"kind\":\"loadPrefabResult\",\"result\":";
    bool changed = decided && watch.place_result == SH_PREFAB_PLACE_MAP_CHANGED;
    m += changed ? L"-7" : decided && watch.place_result == SH_PREFAB_PLACE_FAILED ? L"-1" : L"1";
    if (changed) m += L",\"message\":\"" SH_PREFAB_MAP_CHANGED L"\"";
    m += L",\"name\":\""; m += sh_webview_json::escape_wide(g_place_wait_name.c_str());
    m += L"\",\"placed\":\""; m += sh_webview_json::escape_wide(placed);
    m += L"\",\"reason\":\""; m += sh_webview_json::escape_wide(decided ? reason.c_str() : "");
    m += L"\"}";
    ui_post_json(m.c_str());
    ui_log(("load-prefab: '" + g_place_wait_name + "' " + placed + (decided && !reason.empty() ? ": " + reason : "")).c_str());
}

void ui_poll_prefab_mods()
{
    if (!g_mods_wait_seq) return;
    sh_module_prefab_call call;
    memset(&call, 0, sizeof call);
    call.op = SH_MODULE_PREFAB_MODS_POLL;
    call.seq = g_mods_wait_seq;
    std::string reason;
    int r = ui_module_prefab_call(&call, &reason);
    if (r == 2) return;
    ui_logp("load-prefab: mods of '%s' (placement %d) finished %d", g_mods_wait_name.c_str(),
                g_mods_wait_seq, r);
    g_mods_wait_seq = 0;
    if (r == 1) {
        /* Resume before the next command batch can take the slot or clear the
         * original body needed to verify the file is unchanged. */
        ui_exec_load_prefab(g_mods_wait_name, g_mods_wait_folder, g_mods_wait_context, call.seq);
        if (!g_mods_wait_seq) g_mods_wait_body.clear();
        return;
    }
    std::wstring m = L"{\"kind\":\"loadPrefabResult\",\"result\":-7,\"name\":\"";
    g_mods_wait_body.clear();
    m += sh_webview_json::escape_wide(g_mods_wait_name.c_str());
    m += L"\",\"message\":\"";
    m += sh_webview_json::escape_wide(reason.c_str());
    m += L"\"}";
    ui_post_json(m.c_str());
}

/* ---- Editor mode, prefab listing, detail and metadata ------------------------------------------ */

void ui_reset_editor_mode_cache()
{
    g_editor_mode_last = -1;
    g_editor_modules_last = -2;
}

void ui_post_editor_mode(bool force, const sh_prefab_watch &watch)
{
    int entity = 0, blueprint = 0, map_open = 0;
    if (g_iface && g_iface->vtbl && g_iface->vtbl->is_entity_mode) {
        __try { entity = g_iface->vtbl->is_entity_mode(g_iface) ? 1 : 0; } __except (EXCEPTION_EXECUTE_HANDLER) { entity = 0; }
    }
    sh_module_prefab_call call;
    memset(&call, 0, sizeof call);
    call.op = SH_MODULE_PREFAB_STATE;
    if (ui_module_prefab_call(&call) == 1) { blueprint = call.blueprint ? 1 : 0; map_open = call.map_open ? 1 : 0; }
    int modules = blueprint ? watch.modules_selected : 0;
    int now = entity | (blueprint << 1) | (map_open << 2);
    if (!force && now == g_editor_mode_last && modules == g_editor_modules_last && call.editor_context == g_editor_context_last) return;
    g_editor_context_last = call.editor_context;
    g_editor_mode_last = now;
    g_editor_modules_last = modules;
    wchar_t m[128];
    _snwprintf_s(m, _countof(m), _TRUNCATE, L"{\"kind\":\"editorMode\",\"entityMode\":%d,\"blueprint\":%d,\"modules\":%d,\"mapOpen\":%d,\"context\":%d}",
                 entity, blueprint, modules, map_open, call.editor_context);
    ui_post_json(m);
}

static int ui_count_prefab_entities(const std::string &body)
{
    int entityCount = 0;
    size_t pos = 0;
    while ((pos = body.find("\"idSnapEntity\"", pos)) != std::string::npos) {
        entityCount++;
        pos += 14;
    }
    return entityCount;
}

static std::string ui_meta_kind_of(const std::string &body)
{
    size_t k = body.find("\"kind\"");
    if (k == std::string::npos) return "";
    size_t c = body.find(':', k + 6);
    if (c == std::string::npos) return "";
    size_t q1 = body.find('"', c + 1);
    if (q1 == std::string::npos) return "";
    for (size_t p = c + 1; p < q1; p++) if (body[p] != ' ' && body[p] != '\t' && body[p] != '\r' && body[p] != '\n') return "";
    size_t q2 = body.find('"', q1 + 1);
    if (q2 == std::string::npos) return "";
    return body.substr(q1 + 1, q2 - q1 - 1);
}

static int ui_meta_int(const std::string &body, const char *key)
{
    std::string k = std::string("\"") + key + "\"";
    size_t at = body.find(k);
    if (at == std::string::npos) return -1;
    size_t c = body.find(':', at + k.size());
    if (c == std::string::npos) return -1;
    return atoi(body.c_str() + c + 1);
}

static std::wstring ui_prefab_signature(const char *path)
{
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExW(ui_widen(path).c_str(), GetFileExInfoStandard, &fa)) return L"";
    unsigned long long size = ((unsigned long long)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
    unsigned long long mtime = ((unsigned long long)fa.ftLastWriteTime.dwHighDateTime << 32) | fa.ftLastWriteTime.dwLowDateTime;
    return std::to_wstring(size) + L":" + std::to_wstring(mtime);
}

static bool ui_read_prefab_scene(const char *path, std::string &body)
{
    FILE *fp = ui_open(path, L"rb");
    bool ok = false;
    body.clear();
    if (!fp) return false;
    _fseeki64(fp, 0, SEEK_END); long long sz = _ftelli64(fp); _fseeki64(fp, 0, SEEK_SET);
    if (sz > 0) {
        body.resize((size_t)sz);
        size_t got = fread(&body[0], 1, (size_t)sz, fp);
        body.resize(got);
        ok = got == (size_t)sz;
    }
    fclose(fp);
    if (!ok) body.clear();
    return ok;
}

static std::string ui_module_prefab_check(const std::string &scene, const char *path)
{
    std::string out;
    sh_module_prefab_call call;
    if (scene.empty()) return std::string();
    memset(&call, 0, sizeof call);
    call.op = SH_MODULE_PREFAB_CHECK;
    call.text = scene.c_str();
    call.text_len = scene.size();
    call.path = path;
    int r = ui_module_prefab_call(&call, &out);
    return r < 0 ? std::string() : out;
}

static std::string ui_prefab_mods_status(const std::string &meta)
{
    std::string out;
    if (meta.empty() || meta.find("\"mods\"") == std::string::npos) return std::string();
    sh_module_prefab_call call;
    memset(&call, 0, sizeof call);
    call.op = SH_MODULE_PREFAB_MODS_STATUS;
    call.text = meta.c_str();
    call.text_len = meta.size();
    int r = ui_module_prefab_call(&call, &out);
    return r < 0 ? std::string() : out;
}

void ui_send_prefab_detail(const std::string &name, const std::string &folder)
{
    if (!g_webview) return;
    int entityCount = 0, source = 0;
    bool ok = false, modules = false;
    std::string metaBody, sceneBody, fileBody;
    std::wstring sig;
    std::string pathText;
    if (!name.empty() && ui_prefab_file_path(folder, name, pathText) && ui_exists(pathText.c_str())) {
        const char *path = pathText.c_str();
        bool whole = ui_read_prefab_scene(path, fileBody);
        std::string fileType;
        metaBody = ui_prefab_view(path, whole ? &fileBody : nullptr, &source, whole ? nullptr : &fileType);
        if (whole) {
            sceneBody = fileBody;
            sceneBody.resize(sh_prefab_block_strip(&sceneBody[0], sceneBody.size()));
        }
        std::string kind = sh_prefab_host::kind_of_type(whole ? sh_webview_json::top_level_type(sceneBody)
                                                              : fileType);
        modules = kind.empty() ? ui_meta_kind_of(metaBody) == "modules" : kind == "modules";
        sig = ui_prefab_signature(path);
        ok = whole || modules;
        entityCount = modules ? ui_meta_int(metaBody, "entityCount") : ui_count_prefab_entities(sceneBody);
        if (entityCount < 0 && modules) entityCount = ui_count_prefab_entities(sceneBody);
        if (entityCount < 0) entityCount = 0;
    }
    std::wstring json = L"{\"kind\":\"prefabDetail\",\"name\":\""; json += sh_webview_json::escape_wide(name.c_str());
    json += L"\",\"folder\":\""; json += sh_webview_json::escape_wide(folder.c_str());
    json += L"\",\"sig\":\""; json += sig;
    json += L"\",\"ok\":"; json += ok ? L"true" : L"false";
    json += modules ? L",\"prefabKind\":\"modules\"" : L",\"prefabKind\":\"objects\"";
    if (source == 2) json += L",\"earlier\":true";
    json += L",\"meta\":\""; json += sh_webview_json::escape_wide(metaBody.c_str());
    json += L"\",\"scene\":\""; json += sh_webview_json::escape_wide(sceneBody.c_str());
    json += L"\",\"count\":"; json += std::to_wstring(entityCount);
    if (modules) {
        json += L",\"moduleCheck\":\""; json += sh_webview_json::escape_wide(ui_module_prefab_check(fileBody, pathText.c_str()).c_str());
        json += L"\"";
    }
    json += L",\"modsStatus\":\""; json += sh_webview_json::escape_wide(ui_prefab_mods_status(metaBody).c_str());
    json += L"\"}";
    ui_post_json(json.c_str());
}

static bool ui_view_tags(const std::string &body, std::vector<std::string> &tags)
{
    size_t k = body.find("\"tags\"");
    if (k == std::string::npos) return false;
    size_t lb = body.find('[', k); if (lb == std::string::npos) return false;
    size_t rb = body.find(']', lb); if (rb == std::string::npos) return false;
    size_t p = lb + 1;
    while (p < rb) {
        size_t q1 = body.find('"', p); if (q1 == std::string::npos || q1 >= rb) break;
        size_t q2 = q1 + 1;
        while (q2 < rb && body[q2] != '"') q2++;
        if (q2 >= rb) break;
        if (q2 > q1 + 1) tags.push_back(body.substr(q1 + 1, q2 - q1 - 1));
        p = q2 + 1;
    }
    return true;
}

void ui_send_prefabs()
{
    if (!g_webview) return;
    std::vector<std::string> rootNames;
    std::vector<std::pair<std::string, std::vector<std::string>>> folders;
    std::string rootDir;
    if (ui_prefab_dir("", rootDir)) {
        ui_list_json_dir(rootDir, rootNames);

        std::vector<std::string> subdirs;
        std::wstring pattern = ui_wpath(rootDir.c_str()) + L"*";
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                std::string dn = sh_webview_json::to_utf8(fd.cFileName);
                if (dn == "." || dn == "..") continue;
                subdirs.push_back(dn);
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        std::sort(subdirs.begin(), subdirs.end());
        for (size_t i = 0; i < subdirs.size(); i++) {
            std::vector<std::string> items;
            ui_list_json_dir(rootDir + subdirs[i] + "\\", items);
            folders.push_back(std::make_pair(subdirs[i], items));
        }
    }
    struct PrefabRow { std::string key, view; bool modules; };
    std::vector<PrefabRow> views;
    auto readView = [&](const std::string &folder, const std::string &name) {
        std::string path, fileType;
        if (!ui_prefab_file_path(folder, name, path)) return;
        std::string view = ui_prefab_view(path.c_str(), nullptr, nullptr, &fileType);
        std::string kind = sh_prefab_host::kind_of_type(fileType);
        bool modules = kind.empty() ? ui_meta_kind_of(view) == "modules" : kind == "modules";
        if (!view.empty() || modules) views.push_back({folder.empty() ? name : folder + "/" + name, std::move(view), modules});
    };
    for (size_t i = 0; i < rootNames.size(); i++) readView("", rootNames[i]);
    for (size_t i = 0; i < folders.size(); i++)
        for (size_t j = 0; j < folders[i].second.size(); j++) readView(folders[i].first, folders[i].second[j]);

    std::wstring json = L"{\"kind\":\"prefabs\",\"root\":[";
    for (size_t i = 0; i < rootNames.size(); i++) {
        if (i) json += L",";
        json += L"\""; json += sh_webview_json::escape_wide(rootNames[i].c_str()); json += L"\"";
    }
    json += L"],\"folders\":[";
    for (size_t i = 0; i < folders.size(); i++) {
        if (i) json += L",";
        json += L"{\"name\":\""; json += sh_webview_json::escape_wide(folders[i].first.c_str()); json += L"\",\"items\":[";
        const std::vector<std::string> &items = folders[i].second;
        for (size_t j = 0; j < items.size(); j++) {
            if (j) json += L",";
            json += L"\""; json += sh_webview_json::escape_wide(items[j].c_str()); json += L"\"";
        }
        json += L"]}";
    }
    json += L"],\"meta\":{";
    bool firstMeta = true;
    for (size_t v = 0; v < views.size(); v++) {
        std::vector<std::string> tags;
        if (!ui_view_tags(views[v].view, tags) || tags.empty()) continue;
        if (!firstMeta) json += L","; firstMeta = false;
        json += L"\""; json += sh_webview_json::escape_wide(views[v].key.c_str()); json += L"\":[";
        for (size_t t = 0; t < tags.size(); t++) {
            if (t) json += L",";
            json += L"\""; json += sh_webview_json::escape_wide(tags[t].c_str()); json += L"\"";
        }
        json += L"]";
    }
    json += L"},\"kinds\":{";
    bool firstKind = true;
    for (const auto &v : views) {
        if (!v.modules) continue;
        if (!firstKind) json += L",";
        firstKind = false;
        json += L"\""; json += sh_webview_json::escape_wide(v.key.c_str()); json += L"\":\"modules\"";
    }
    json += L"},\"mods\":{";
    bool firstMods = true;
    for (size_t v = 0; v < views.size(); v++) {
        std::string status = ui_prefab_mods_status(views[v].view);
        if (status.empty()) continue;
        if (!firstMods) json += L","; firstMods = false;
        json += L"\""; json += sh_webview_json::escape_wide(views[v].key.c_str()); json += L"\":\"";
        json += sh_webview_json::escape_wide(status.c_str()); json += L"\"";
    }
    json += L"}}";
    ui_post_json(json.c_str());
    sh_prefab_watch watch;
    ui_prefab_watch(&watch);
    ui_post_editor_mode(true, watch);
}

void ui_apply_save_prefab_meta(const std::string &name, const std::string &folder, const std::string &body)
{
    int result = -1;
    std::string path;
    if (!name.empty() && ui_prefab_file_path(folder, name, path)) {
        sh_module_prefab_call call;
        memset(&call, 0, sizeof call);
        call.op = SH_MODULE_PREFAB_META_WRITE;
        call.text = body.c_str();
        call.text_len = body.size();
        call.path = path.c_str();
        int w = ui_module_prefab_call(&call);
        result = w == 1 ? 1 : -1;
    }
    if (!g_webview) return;
    std::wstring m = L"{\"kind\":\"savePrefabMetaResult\",\"result\":"; m += std::to_wstring(result);
    m += L",\"name\":\""; m += sh_webview_json::escape_wide(name.c_str()); m += L"\"}";
    ui_post_json(m.c_str());
    if (result == 1) ui_send_prefabs();
}

/* ---- Budget table and live usage --------------------------------------------------------------- */

static int ui_budget_call(sh_budget_call *call)
{
    call->out = nullptr;
    if (!SH_IFACE_HAS_SLOT(g_iface, budget)) return 0;
    __try { return g_iface->vtbl->budget(g_iface, call); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

static void ui_post_budget(const wchar_t *kind, const std::string &body, const std::wstring &extra = std::wstring())
{
    std::wstring m = L"{\"kind\":\""; m += kind; m += L"\",\"data\":";
    if (body.empty()) m += L"null";
    else {
        int wl = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, body.c_str(), (int)body.size(), nullptr, 0);
        if (wl <= 0) m += L"null";
        else {
            std::wstring wb((size_t)wl, L'\0');
            MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, body.c_str(), (int)body.size(), &wb[0], wl);
            m += wb;
        }
    }
    m += extra;
    m += L"}";
    ui_post_json(m.c_str());
}

static unsigned ui_budget_read(int op, std::string &out)
{
    sh_budget_call call;
    out.clear();
    memset(&call, 0, sizeof call);
    call.op = op;
    int r = ui_budget_call(&call);
    out = ui_take(call.out);
    return r == 1 ? call.generation : 0;
}

void ui_send_budget_table()
{
    std::string body;
    unsigned gen = ui_budget_read(SH_BUDGET_TABLE, body);
    g_budget_wanted = true;
    if (!gen) { ui_post_budget(L"budgetTable", ""); return; }
    g_budget_sent_gen = gen;
    ui_post_budget(L"budgetTable", body);
}

static std::wstring ui_held_json(const sh_prefab_watch &watch)
{
    const std::string *name = nullptr, *folder = nullptr;
    const wchar_t *kind = L"";
    if (watch.held == SH_PREFAB_HELD_OBJECTS && !g_held_obj_name.empty() && watch.place_seq == g_held_obj_seq) {
        name = &g_held_obj_name; folder = &g_held_obj_folder; kind = L"objects";
    } else if (watch.held == SH_PREFAB_HELD_MODULES && !g_module_place_name.empty()) {
        name = &g_module_place_name; folder = &g_module_place_folder; kind = L"modules";
    }
    if (!name) return L",\"held\":null";
    std::wstring h = L",\"held\":{\"name\":\""; h += sh_webview_json::escape_wide(name->c_str());
    h += L"\",\"folder\":\""; h += sh_webview_json::escape_wide(folder->c_str());
    h += L"\",\"kind\":\""; h += kind; h += L"\"}";
    return h;
}

void ui_send_budget_usage(const sh_prefab_watch &watch, bool requested)
{
    if (requested) g_usage_wanted = true;
    if (!g_usage_wanted) return;
    std::string body;
    ui_budget_read(SH_BUDGET_USAGE, body);
    std::wstring held = ui_held_json(watch);
    if (g_usage_gate.changed(body, sh_webview_json::to_utf8(held)) || requested)
        ui_post_budget(L"budgetUsage", body, held);
}

void ui_budget_poll()
{
    if (!g_budget_wanted) return;
    sh_budget_call call;
    memset(&call, 0, sizeof call);
    call.op = SH_BUDGET_GENERATION;
    if (ui_budget_call(&call) && call.generation && call.generation != g_budget_sent_gen)
        ui_send_budget_table();
}

/* ---- Prefabs folder watcher -------------------------------------------------------------------- */

#define UI_WATCH_FILTER (FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | \
                          FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE)
#define UI_WATCH_REOPEN_MS 5000

struct UiWatch {
    HANDLE       dir = INVALID_HANDLE_VALUE;
    OVERLAPPED   ov;
    DWORD        buf[4096];     /* DWORD-aligned, as ReadDirectoryChangesW requires */
    ULONGLONG    retry_at = 0;
};
static UiWatch          g_watch;
static CRITICAL_SECTION g_watch_lock;
static sh_fw_debounce   g_fw_prefabs;
static volatile LONG    g_watch_started = 0;

static bool ui_watch_dir(std::wstring &out)
{
    std::string path;
    out.clear();
    if (!ui_prefab_dir("", path)) return false;
    out = ui_wpath(path.c_str());
    while (!out.empty() && (out.back() == L'\\' || out.back() == L'/')) out.pop_back();
    return !out.empty();
}

static bool ui_watch_arm(UiWatch &w)
{
    ResetEvent(w.ov.hEvent);
    return ReadDirectoryChangesW(w.dir, w.buf, (DWORD)sizeof w.buf, TRUE, UI_WATCH_FILTER, nullptr, &w.ov, nullptr) != 0;
}

static void ui_watch_close(UiWatch &w)
{
    if (w.dir != INVALID_HANDLE_VALUE) { CancelIo(w.dir); CloseHandle(w.dir); }
    w.dir = INVALID_HANDLE_VALUE;
    w.retry_at = GetTickCount64() + UI_WATCH_REOPEN_MS;
}

static void ui_watch_open(UiWatch &w)
{
    std::wstring dir;
    if (w.dir != INVALID_HANDLE_VALUE || GetTickCount64() < w.retry_at) return;
    if (!ui_watch_dir(dir)) { w.retry_at = GetTickCount64() + UI_WATCH_REOPEN_MS; return; }
    w.dir = CreateFileW(dir.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
    if (w.dir == INVALID_HANDLE_VALUE) { w.retry_at = GetTickCount64() + UI_WATCH_REOPEN_MS; return; }
    if (!ui_watch_arm(w)) { ui_watch_close(w); return; }
    ui_log("watch: following the prefabs folder");
}

static DWORD WINAPI ui_watch_thread(LPVOID)
{
    UiWatch &w = g_watch;
    for (;;) {
        ui_watch_open(w);
        if (w.dir == INVALID_HANDLE_VALUE) { Sleep(UI_WATCH_REOPEN_MS); continue; }
        DWORD r = WaitForSingleObject(w.ov.hEvent, UI_WATCH_REOPEN_MS);
        if (r == WAIT_TIMEOUT) continue;
        if (r != WAIT_OBJECT_0) { Sleep(1000); continue; }
        DWORD bytes = 0;
        if (!GetOverlappedResult(w.dir, &w.ov, &bytes, FALSE)) { ui_watch_close(w); continue; }
        {
            ULONGLONG now = GetTickCount64();
            EnterCriticalSection(&g_watch_lock);
            sh_fw_note(&g_fw_prefabs, now);
            LeaveCriticalSection(&g_watch_lock);
        }
        if (!ui_watch_arm(w)) ui_watch_close(w);
    }
}

static void ui_watch_start()
{
    if (InterlockedCompareExchange(&g_watch_started, 1, 0) != 0) return;
    InitializeCriticalSection(&g_watch_lock);
    sh_fw_init(&g_fw_prefabs, SH_FW_PREFABS_QUIET_MS);
    memset(&g_watch.ov, 0, sizeof g_watch.ov);
    g_watch.ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE h = CreateThread(nullptr, 0, ui_watch_thread, nullptr, 0, nullptr);
    if (h) CloseHandle(h);
    else ui_log("watch: the prefabs folder watcher could not start; the list refreshes only when asked");
}

void ui_watch_tick()
{
    if (!g_watch_started) {
        if (g_iface && g_webview_ready) ui_watch_start();
        return;
    }
    ULONGLONG now = GetTickCount64();
    bool prefabs = false;
    unsigned covered = 0;
    EnterCriticalSection(&g_watch_lock);
    if (sh_fw_due(&g_fw_prefabs, now)) { covered = sh_fw_done(&g_fw_prefabs); prefabs = true; }
    LeaveCriticalSection(&g_watch_lock);
    if (prefabs) {
        ui_logp("watch: the prefabs folder changed (%u change(s)); list refreshed", covered);
        ui_send_prefabs();
    }
}
