/* Mods tab worker thread, generation-based push polling, and Explorer helpers. */
#include "webview_state.h"

#include <shlobj.h>
#include <cstring>
#include <deque>

#include "mods_message.h"

/* Mods jobs run on the worker. Only native map capture and actions that change the game use run_on_main. */
#define UI_MODS_START_MS   8000   /* how long a job waits for the game to start a main-thread call */
#define UI_MODS_PUSH_MS     500   /* refresh interval for a visible subscriber when its generation changes */

struct UiModsJob {
    int         action = 0;    /* SH_MODS_ACT_*, or 0 for the document only */
    bool        pick = false;  /* ask for the folder first (install) */
    std::string arg;
    int         run_rc = 0;    /* 1 ran, 0 refused, -1 not run in time, -3 the picker was cancelled */
    int         list_rc = 0;
    unsigned    list_gen = 0;  /* the backend's generation when the document was built */
    bool        pushed = false;         /* a document the page did not ask for (ui_mods_push_tick) */
    bool        apply_pending = false;  /* the file work landed; the game did not start its part in time */
    std::string run_doc, list_doc;
};

static UiModsJob     g_mods_job;
static volatile LONG g_mods_busy = 0;
static volatile LONG g_mods_done = 0;
/* The running job's phase for the page: 0 none, 1 the file work, 2 the game's part. */
static volatile LONG g_mods_phase = 0;
static LONG          g_mods_phase_posted = 0;
static bool          g_mods_watched = false;
static unsigned      g_mods_doc_gen = 0;
static ULONGLONG     g_mods_push_next = 0;
static ULONGLONG     g_mods_pub_prog_next = 0;

struct UiModsMain { sh_mods_call call; int rc; };

static int ui_mods_slot_seh(sh_mods_call *call)
{
    if (!SH_IFACE_HAS_SLOT(g_iface, mods)) return 0;
    __try { return g_iface->vtbl->mods(g_iface, call); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

/* The call, with its text (owned by the slot) taken whole into out. */
static int ui_mods_slot(sh_mods_call *call, std::string *out = nullptr)
{
    call->out = nullptr;
    int r = ui_mods_slot_seh(call);
    std::string text = ui_take(call->out);
    call->out = nullptr;
    if (out) *out = text;
    return r;
}

/* Runs on DOOM's main thread inside run_on_main. */
static int ui_mods_main_call(void *ctx)
{
    UiModsMain *m = (UiModsMain *)ctx;
    /* The main-thread dispatcher owns fault reporting and heap cleanup. */
    m->rc = SH_IFACE_HAS_SLOT(g_iface, mods) ? g_iface->vtbl->mods(g_iface, &m->call) : 0;
    return 1;
}

/* run_on_main holds one call at a time and refuses another at once, so retry until the game has
 * started this one or the start budget is spent. Once started, run_on_main waits it out. */
static int ui_mods_on_main(sh_main_call_fn fn, void *ctx)
{
    ULONGLONG until = GetTickCount64() + UI_MODS_START_MS;
    if (!g_iface || !g_iface->vtbl || !g_iface->vtbl->run_on_main) return false;
    for (;;) {
        int r = 0;
        if (g_iface->vtbl->run_on_main(g_iface, fn, ctx, 1000, &r) == 1) return r;
        if (GetTickCount64() >= until) return false;
        Sleep(40);
    }
}

/* Copy the backend's current document (FETCH runs on any thread). */
static bool ui_mods_fetch(std::string &out)
{
    sh_mods_call call;
    out.clear();
    memset(&call, 0, sizeof call);
    call.op = SH_MODS_FETCH;
    return ui_mods_slot(&call, &out) == 1;
}

static const wchar_t *ui_mods_action_name(int action) { return sh_mods_message::action_name(action); }

/* The Files view's reads change nothing, so no fresh document follows them. */
static bool ui_mods_read_only(int action)
{
    return action == SH_MODS_ACT_TILE || action == SH_MODS_ACT_FILES || action == SH_MODS_ACT_FILE_TEXT || action == SH_MODS_ACT_CONTENT ||
           action == SH_MODS_ACT_KEY || action == SH_MODS_ACT_EDITOR_IDS || action == SH_MODS_ACT_WORKSHOP_READ;
}

int ui_mods_action_code(const std::wstring &name) { return sh_mods_message::action_code(name); }

static bool ui_mods_switch(int action)
{
    return action == SH_MODS_ACT_ENABLE || action == SH_MODS_ACT_DISABLE;
}

/* Splice backend JSON (UTF-8) into an envelope (invalid bytes replaced with U+FFFD). */
static void ui_mods_post(const std::wstring &head, const std::string &body, const wchar_t *tail)
{
    std::wstring m = head;
    int wl = body.empty() ? 0 : MultiByteToWideChar(CP_UTF8, 0, body.c_str(), (int)body.size(), nullptr, 0);
    if (wl <= 0) m += L"null";
    else {
        std::wstring wb((size_t)wl, L'\0');
        MultiByteToWideChar(CP_UTF8, 0, body.c_str(), (int)body.size(), &wb[0], wl);
        m += wb;
    }
    m += tail;
    ui_post_json(m.c_str());
}

void ui_mods_post_result(const wchar_t *action, bool ok, const wchar_t *message, const wchar_t *data)
{
    ui_post_json(sh_mods_message::result_message(action, ok, message, data).c_str());
}

static int ui_mods_game_step(sh_main_call_fn fn, void *ctx)
{
    InterlockedExchange(&g_mods_phase, 2);
    int ran = ui_mods_on_main(fn, ctx);
    InterlockedExchange(&g_mods_phase, 1);
    return ran;
}

static bool ui_mods_prepare_map(const UiModsJob &job)
{
    switch (job.action) {
    case SH_MODS_ACT_MAP_ADD:
    case SH_MODS_ACT_MAP_REMOVE:
    case SH_MODS_ACT_MAP_REMOVE_PREVIEW:
    case SH_MODS_ACT_UNINSTALL:
    case SH_MODS_ACT_UNINSTALL_PREVIEW:
    case SH_MODS_ACT_MAP_UPDATE:
    case SH_MODS_ACT_CHOOSE: {
        sh_mods_call call = {};
        call.op = SH_MODS_PREPARE_MAP;
        call.action = job.action;
        call.arg = job.arg.c_str();
        return ui_mods_slot(&call) == 1;
    }
    default:
        return true;
    }
}

static DWORD WINAPI ui_mods_thread(LPVOID)
{
    UiModsJob &job = g_mods_job;
    job.run_rc = 0;
    job.list_rc = 0;
    if (job.pick) {
        std::wstring picked;
        HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        bool ok = ui_pick_mods(picked);
        if (SUCCEEDED(init)) CoUninitialize();
        if (ok) job.arg = sh_webview_json::to_utf8(picked);
        else job.run_rc = -3;
    }
    if (job.action == SH_MODS_ACT_KEY) {
        /* A backup's or a restore's file comes from the native picker here (mods_message.h key_file_request). */
        int r = sh_mods_message::key_file_request(job.arg, [](bool save, std::wstring &picked) {
            HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            bool ok = ui_pick_key_file(save, picked);
            if (SUCCEEDED(init)) CoUninitialize();
            return ok;
        });
        if (r == -3) job.run_rc = -3;
    }
    if (!ui_mods_prepare_map(job)) {
        job.run_rc = 0;
    } else if (job.action && job.run_rc != -3 && (sh_mods_worker_action(job.action) || job.action == SH_MODS_ACT_UNINSTALL)) {
        sh_mods_call call;
        memset(&call, 0, sizeof call);
        call.op = SH_MODS_RUN;
        call.action = job.action;
        call.arg = job.arg.c_str();
        call.capture = ui_mods_game_step;
        InterlockedExchange(&g_mods_phase, 1);
        int rc = ui_mods_slot(&call);
        job.run_rc = rc == -1 ? -1 : (rc == 1 && ui_mods_fetch(job.run_doc)) ? 1 : 0;
        job.apply_pending = call.busy != 0;
    } else if (job.action && job.run_rc != -3) {
        UiModsMain m;
        memset(&m, 0, sizeof m);
        m.call.op = SH_MODS_RUN;
        m.call.action = job.action;
        m.call.arg = job.arg.c_str();
        if (!ui_mods_on_main(ui_mods_main_call, &m)) job.run_rc = -1;
        else job.run_rc = (m.rc == 1 && ui_mods_fetch(job.run_doc)) ? 1 : 0;
    }
    if (job.action == SH_MODS_ACT_KEY && !job.arg.empty()) {
        SecureZeroMemory(&job.arg[0], job.arg.size());
        job.arg.clear();
    }
    if (!ui_mods_read_only(job.action) && !ui_mods_switch(job.action)) {
        sh_mods_call call = {};
        call.op = SH_MODS_LIST_VIEW;
        call.capture = ui_mods_on_main;
        job.list_rc = ui_mods_slot(&call, &job.list_doc);
        job.list_gen = call.generation;
    }
    InterlockedExchange(&g_mods_done, 1);   /* last: publishes the job above */
    return 0;
}

void ui_mods_set_watched(bool active)
{
    g_mods_watched = active;
    if (g_mods_watched) g_mods_push_next = 0;
}

/* Start a job unless one is running. Read-only queries queue in FIFO order so concurrent Settings/Workshop
 * refreshes never turn each other away. Clear cache and library switches can wait for a read. */
struct UiModsPendingRead { int action; std::string arg; };
static bool g_mods_list_pending = false;
static std::deque<UiModsPendingRead> g_mods_read_queue;

static sh_mods_message::PendingWrite g_mods_write;

bool ui_mods_begin(int action, bool pick, const std::string &arg)
{
    const wchar_t *name = ui_mods_action_name(action);
    if (InterlockedCompareExchange(&g_mods_busy, 1, 0) != 0) {
        /* Read-only jobs (workshopRead, files, key, etc.) do not emit a fresh mods document, so
         * remember pending modsList and read-only queries and dispatch them once the current job completes. */
        if (action == 0) {
            g_mods_list_pending = true;
            return false;
        }
        if (!pick && g_mods_write.defer(action, arg)) return true;
        if (!pick && sh_mods_message::queueable_read(action, arg)) {
            for (const auto &q : g_mods_read_queue) {
                if (q.action == action && q.arg == arg) return true;
            }
            if (g_mods_read_queue.size() < 16) {
                g_mods_read_queue.push_back(UiModsPendingRead{action, arg});
                return true;
            }
        }
        ui_logp("mods: %ls turned away: another mods action is still running", name);
        ui_mods_post_result(name, false, L"Another mods action is still running.", nullptr);
        return false;
    }
    g_mods_write.started(action, arg);
    g_mods_job.action = action;
    g_mods_job.pick = pick;
    g_mods_job.arg = arg;
    g_mods_job.pushed = false;
    g_mods_job.apply_pending = false;
    g_mods_job.list_gen = 0;
    g_mods_job.run_doc.clear();
    g_mods_job.list_doc.clear();
    g_mods_pub_prog_next = 0;
    HANDLE h = CreateThread(nullptr, 0, ui_mods_thread, nullptr, 0, nullptr);
    if (!h) {
        InterlockedExchange(&g_mods_busy, 0);
        if (action) ui_mods_post_result(name, false, L"Could not start the mods action.", nullptr);
        else ui_post_json(L"{\"kind\":\"mods\",\"data\":null,\"error\":\"Could not read the mods list.\"}");
        return false;
    }
    CloseHandle(h);
    if (action) {
        ui_logp("mods: %ls started", name);
    }
    return true;
}

/* The mod scripts' state and one mod's script log (SH_MODS_SCRIPTS), on the UI thread: the op reads the script
 * runtime on any thread and never touches the job's shared document, so the page may ask while a job runs. */
void ui_mods_send_scripts(const std::string &salt)
{
    std::string doc;
    sh_mods_call call;
    memset(&call, 0, sizeof call);
    call.op = SH_MODS_SCRIPTS;
    call.arg = salt.c_str();
    if (ui_mods_slot(&call, &doc) != 1) doc.clear();
    ui_mods_post(L"{\"kind\":\"modsScripts\",\"data\":", doc, L"}");
}

static void ui_mods_finish()
{
    UiModsJob &job = g_mods_job;
    const wchar_t *name = ui_mods_action_name(job.action);
    if (job.action) {
        ui_post_json(sh_mods_message::finish_message(job.action, job.run_rc, job.apply_pending, job.run_doc).c_str());
        ui_logp("mods: %ls finished (run %d, list %d)", name, job.run_rc, job.list_rc);
    }
    if (job.list_rc == 1) {
        g_mods_doc_gen = job.list_gen;
        ui_mods_post(job.pushed ? L"{\"kind\":\"mods\",\"pushed\":true,\"data\":" : L"{\"kind\":\"mods\",\"data\":",
                      job.list_doc, L"}");
    } else if (ui_mods_switch(job.action)) {
        /* Deliver the engine result before walking the library for sizes,
         * details and thumbnails. A later write can queue behind that read. */
        g_mods_list_pending = true;
    } else if (job.pushed) {
        /* A pushed refresh the game did not answer: the page keeps its document; asked again later. */
        g_mods_push_next = GetTickCount64() + 2000;
    } else if (ui_mods_read_only(job.action)) {
        /* A Files read: the page keeps its document. */
    } else ui_post_json(job.list_rc == -1
        ? L"{\"kind\":\"mods\",\"data\":null,\"error\":\"The game did not answer in time. The list is read while the editor is open.\"}"
        : L"{\"kind\":\"mods\",\"data\":null,\"error\":\"Snapmap+ could not read your mods. Press Refresh; if it stays, use Send feedback.\"}");
    bool had_list = job.list_rc == 1;
    job.run_doc.clear();
    job.list_doc.clear();
    InterlockedExchange(&g_mods_phase, 0);
    g_mods_phase_posted = 0;
    g_mods_pub_prog_next = 0;
    InterlockedExchange(&g_mods_done, 0);
    InterlockedExchange(&g_mods_busy, 0);
    if (had_list) g_mods_list_pending = false;
    std::string arg;
    int next_write = g_mods_write.take(arg);
    if (next_write && ui_mods_begin(next_write, false, arg)) return;
    if (g_mods_list_pending) {
        g_mods_list_pending = false;
        if (ui_mods_begin(0, false, std::string())) return;
    }
    while (!g_mods_read_queue.empty()) {
        UiModsPendingRead next = std::move(g_mods_read_queue.front());
        g_mods_read_queue.pop_front();
        if (ui_mods_begin(next.action, false, next.arg)) break;
    }
}

static void ui_mods_progress_tick()
{
    if (InterlockedCompareExchange(&g_mods_done, 0, 0)) return;
    LONG phase = InterlockedCompareExchange(&g_mods_phase, 0, 0);
    if (phase && phase != g_mods_phase_posted) {
        g_mods_phase_posted = phase;
        std::wstring m = L"{\"kind\":\"modsProgress\",\"action\":\"";
        m += ui_mods_action_name(g_mods_job.action);
        m += phase == 1 ? L"\",\"phase\":\"files\"}" : L"\",\"phase\":\"game\"}";
        ui_post_json(m.c_str());
    }
    if (InterlockedCompareExchange(&g_mods_busy, 0, 0) &&
        g_mods_job.action == SH_MODS_ACT_WORKSHOP &&
        g_mods_job.arg.rfind("publish\t", 0) == 0) {
        ULONGLONG now = GetTickCount64();
        if (now >= g_mods_pub_prog_next) {
            g_mods_pub_prog_next = now + 200;
            std::string doc;
            sh_mods_call call;
            memset(&call, 0, sizeof call);
            call.op = SH_MODS_PUBLISH_PROGRESS;
            if (ui_mods_slot(&call, &doc) == 1 && !doc.empty())
                ui_mods_post(L"{\"kind\":\"workshopPublishProgress\",\"data\":", doc, L"}");
        }
    }
}

static void ui_mods_push_tick()
{
    ULONGLONG now = GetTickCount64();
    if (!g_mods_watched || !g_mods_doc_gen || now < g_mods_push_next || !IsWindowVisible(g_hwnd) || IsIconic(g_hwnd)) return;
    g_mods_push_next = now + UI_MODS_PUSH_MS;
    if (InterlockedCompareExchange(&g_mods_busy, 0, 0) != 0) return;
    sh_mods_call call;
    memset(&call, 0, sizeof call);
    call.op = SH_MODS_GENERATION;
    if (ui_mods_slot(&call) == 0 && !call.generation) return;
    if (!call.generation || call.generation == g_mods_doc_gen) return;
    if (!ui_mods_begin(0, false, std::string())) return;
    g_mods_job.pushed = true;   /* the worker reads only action, pick and arg; finish reads this */
    ui_logp("mods: the backend changed outside the window (generation %u, page has %u); "
                "pushing a fresh document", call.generation, g_mods_doc_gen);
}

void ui_mods_poll()
{
    if (InterlockedCompareExchange(&g_mods_done, 0, 0) != 0) ui_mods_finish();
    ui_mods_progress_tick();
    ui_mods_push_tick();
}

/* A mod folder's own name under mods\: no separators, no drive, not "." or "..". */
static bool ui_mods_plain_folder(const std::wstring &name)
{
    if (name.empty() || name.size() > 200 || name == L"." || name == L"..") return false;
    for (wchar_t c : name)
        if (c == L'\\' || c == L'/' || c == L':' || c < 0x20 || c == L'*' || c == L'?' || c == L'"' || c == L'<' ||
            c == L'>' || c == L'|') return false;
    return true;
}

static bool ui_mods_relative_path(const std::wstring &path, wchar_t separator)
{
    size_t at = 0;
    for (;;) {
        size_t cut = path.find(separator, at);
        if (!ui_mods_plain_folder(path.substr(at, cut - at))) return false;
        if (cut == std::wstring::npos) return true;
        at = cut + 1;
    }
}

static bool ui_mods_relative_folder(const std::wstring &path)
{
    return path.size() <= 400 && ui_mods_relative_path(path, L'\\');
}

/* A subscribed Workshop release folder key ("workshop/<8-char-id>"). */
static bool ui_mods_workshop_folder(const std::wstring &folder, std::wstring &id_out)
{
    if (folder.size() != 9 + 8 || folder.rfind(L"workshop/", 0) != 0) return false;
    std::wstring id = folder.substr(9);
    if (!(id[0] >= L'a' && id[0] <= L'z')) return false;
    for (size_t i = 1; i < 8; i++)
        if (!((id[i] >= L'a' && id[i] <= L'z') || (id[i] >= L'0' && id[i] <= L'9'))) return false;
    id_out = id;
    return true;
}

/* Open the store folder in Explorer, creating it when it is not there yet; with `folder`, that mod
 * folder inside it instead (it must exist), named by its path under mods\ or workshop/<id>. */
void ui_mods_open_folder(const std::wstring &folder)
{
    sh_mods_call call;
    std::string root;
    std::wstring ws_id;
    bool is_ws = ui_mods_workshop_folder(folder, ws_id);
    bool ok = false;
    if (!folder.empty() && !is_ws && !ui_mods_relative_folder(folder)) {
        ui_mods_post_result(L"openFolder", false, L"That folder is not a mod folder.", nullptr);
        return;
    }
    std::string ws_arg;
    memset(&call, 0, sizeof call);
    call.op = SH_MODS_ROOT;
    if (is_ws) {
        ws_arg = sh_webview_json::to_utf8(folder);
        call.arg = ws_arg.c_str();
    }
    if (ui_mods_slot(&call, &root) == 1) {
        std::wstring w = ui_widen(root.c_str());
        if (!w.empty()) {
            if (folder.empty()) SHCreateDirectoryExW(nullptr, w.c_str(), nullptr);
            else {
                if (!is_ws) {
                    w += L"\\";
                    w += folder;
                }
                DWORD at = GetFileAttributesW(w.c_str());
                if (at == INVALID_FILE_ATTRIBUTES || !(at & FILE_ATTRIBUTE_DIRECTORY)) {
                    ui_mods_post_result(L"openFolder", false, L"That mod folder is no longer there.", nullptr);
                    return;
                }
            }
            PIDLIST_ABSOLUTE pidl = nullptr;
            if (SUCCEEDED(SHParseDisplayName(w.c_str(), nullptr, &pidl, 0, nullptr)) && pidl) {
                ok = SUCCEEDED(SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0));
                CoTaskMemFree(pidl);
            }
        }
    }
    ui_mods_post_result(L"openFolder", ok, ok ? L"" : L"The mods folder could not be opened.", nullptr);
}

void ui_mods_open_doomforge(const std::wstring &folder)
{
    static const wchar_t *const kLaunchMsg =
        L"Launch Doomforge first, then click Open in Doomforge to switch directly to this mod.";
    sh_mods_call call;
    std::string root;
    std::wstring ws_id;
    if (folder.empty() || ui_mods_workshop_folder(folder, ws_id) || !ui_mods_relative_folder(folder)) {
        ui_mods_post_result(L"openDoomforge", false, L"That folder is not a local mod folder.", nullptr);
        return;
    }
    memset(&call, 0, sizeof call);
    call.op = SH_MODS_ROOT;
    if (ui_mods_slot(&call, &root) != 1) {
        ui_mods_post_result(L"openDoomforge", false, L"The mods folder could not be resolved.", nullptr);
        return;
    }
    std::wstring w = ui_widen(root.c_str());
    if (w.empty()) {
        ui_mods_post_result(L"openDoomforge", false, L"The mods folder could not be resolved.", nullptr);
        return;
    }
    w += L"\\";
    w += folder;
    DWORD at = GetFileAttributesW(w.c_str());
    if (at == INVALID_FILE_ATTRIBUTES || !(at & FILE_ATTRIBUTE_DIRECTORY)) {
        ui_mods_post_result(L"openDoomforge", false, L"That mod folder is no longer there.", nullptr);
        return;
    }
    wchar_t full_buf[4096];
    DWORD full_len = GetFullPathNameW(w.c_str(), (DWORD)(sizeof full_buf / sizeof full_buf[0]), full_buf, nullptr);
    std::wstring abs_w = (full_len > 0 && full_len < (sizeof full_buf / sizeof full_buf[0]))
                             ? std::wstring(full_buf, full_len)
                             : w;
    if (abs_w.compare(0, 4, L"\\\\?\\") == 0) {
        if (abs_w.compare(4, 4, L"UNC\\") == 0) abs_w = L"\\\\" + abs_w.substr(8);
        else abs_w = abs_w.substr(4);
    }
    std::string utf8_dir = sh_webview_json::to_utf8(abs_w);
    std::string payload = "{\"cmd\":\"openWorkspace\",\"modDir\":\"";
    for (unsigned char c : utf8_dir) {
        if (c == '"' || c == '\\') {
            payload.push_back('\\');
            payload.push_back((char)c);
        } else if (c < 0x20) {
            char esc[7];
            _snprintf_s(esc, sizeof esc, _TRUNCATE, "\\u%04x", (unsigned)c);
            payload += esc;
        } else {
            payload.push_back((char)c);
        }
    }
    payload += "\"}\n";

    const wchar_t *pipe_name = L"\\\\.\\pipe\\doomforge-studio";
    HANDLE h = CreateFileW(pipe_name, GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY) {
        if (WaitNamedPipeW(pipe_name, 250))
            h = CreateFileW(pipe_name, GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    if (h == INVALID_HANDLE_VALUE) {
        ui_mods_post_result(L"openDoomforge", false, kLaunchMsg, nullptr);
        return;
    }
    DWORD written = 0;
    BOOL ok = WriteFile(h, payload.data(), (DWORD)payload.size(), &written, nullptr) &&
              written == (DWORD)payload.size();
    CloseHandle(h);
    ui_mods_post_result(L"openDoomforge", ok != FALSE, ok ? L"" : kLaunchMsg, nullptr);
}

/* A file's path below its mod folder for Open in editor: '/'-separated plain names, no drive, no "."
 * or ".." part. */
static bool ui_mods_relative_file(const std::wstring &path)
{
    return ui_mods_relative_path(path, L'/');
}

/* Allow only safe non-executable text and asset extensions through ShellExecuteW. */
static bool ui_mods_allowed_open_extension(const std::wstring &rel)
{
    size_t slash = rel.find_last_of(L'/');
    size_t name_start = (slash == std::wstring::npos) ? 0 : slash + 1;
    size_t dot = rel.find_last_of(L'.');
    if (dot == std::wstring::npos || dot <= name_start || dot + 1 >= rel.size()) return false;
    std::wstring ext = rel.substr(dot);
    static const wchar_t *const kAllowed[] = {
        L".json", L".decl", L".lua", L".txt", L".md", L".cfg",
        L".png", L".jpg", L".jpeg", L".webp", L".tga", L".dds",
        L".wav", L".ogg", L".glb", L".gltf", L".lwo", L".bimage", L".wem"
    };
    for (const wchar_t *ok_ext : kAllowed) {
        if (_wcsicmp(ext.c_str(), ok_ext) == 0) return true;
    }
    return false;
}

/* Open in editor (the Files view): one file of a mod folder, "<folder>\t<path below it>", in the
 * program Windows opens it with; a kind with none (a .decl) gets Windows' own Open with dialog. */
void ui_mods_open_file(const std::wstring &arg)
{
    size_t tab = arg.find(L'\t');
    std::wstring folder = tab == std::wstring::npos ? L"" : arg.substr(0, tab), rel = tab == std::wstring::npos ? L"" : arg.substr(tab + 1);
    sh_mods_call call;
    std::string root;
    std::wstring ws_id;
    bool is_ws = ui_mods_workshop_folder(folder, ws_id);
    bool ok = false;
    if ((!is_ws && !ui_mods_relative_folder(folder)) || !ui_mods_relative_file(rel)) {
        ui_mods_post_result(L"openFile", false, L"That file is not inside a mod folder.", nullptr);
        return;
    }
    if (!ui_mods_allowed_open_extension(rel)) {
        ui_mods_post_result(L"openFile", false, L"For safety, Snapmap+ only opens text and asset files from the Files view. Open the mod folder in Explorer to view other files.", nullptr);
        return;
    }
    std::string ws_arg;
    memset(&call, 0, sizeof call);
    call.op = SH_MODS_ROOT;
    if (is_ws) {
        ws_arg = sh_webview_json::to_utf8(folder);
        call.arg = ws_arg.c_str();
    }
    if (ui_mods_slot(&call, &root) == 1) {
        std::wstring w = ui_widen(root.c_str()) + (is_ws ? L"\\" : (L"\\" + folder + L"\\")) + rel;
        for (wchar_t &c : w) if (c == L'/') c = L'\\';
        DWORD at = GetFileAttributesW(w.c_str());
        if (at == INVALID_FILE_ATTRIBUTES || (at & FILE_ATTRIBUTE_DIRECTORY)) {
            ui_mods_post_result(L"openFile", false, L"That file is no longer in the mod's folder; press Refresh.", nullptr);
            return;
        }
        INT_PTR r = (INT_PTR)ShellExecuteW(g_hwnd, L"open", w.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        if (r == SE_ERR_NOASSOC) r = (INT_PTR)ShellExecuteW(g_hwnd, L"openas", w.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        ok = r > 32;
    }
    ui_mods_post_result(L"openFile", ok, ok ? L"" : L"Windows could not open the file. Open it from the mod's folder instead.", nullptr);
}
