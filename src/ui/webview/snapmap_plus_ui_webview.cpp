/* One STA thread serves the WebView2 page, drains the deferred command queue, and polls the editor. */
#include "webview_state.h"

#include <dwmapi.h>
#include <shlobj.h>
#include <wrl.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <utility>

#include "WebView2.h"
#include "WebView2EnvironmentOptions.h"
#include "config_message.h"
#include "game_identity.h"
#include "host_image.h"
#include "log_rotate.h"
#include "mockup_html.h"
#include "mods_message.h"
#include "prefab_host.h"
#include "theme_bootstrap.h"
#include "webview_profile.h"
#ifdef SH_DIAG
#include <fstream>
#endif
#include "../../common/profile_dir.h"

using namespace Microsoft::WRL;

/* The release this window was built as; "dev" for a local build. */
#ifndef SNAPMAP_PLUS_VERSION
#define SNAPMAP_PLUS_VERSION "dev"
#endif

/* ---- Shared host state (declared in webview_state.h) ------------------------------------------- */

sh_iface        *g_iface = nullptr;
HWND             g_hwnd = nullptr;
ICoreWebView2   *g_webview = nullptr;
bool             g_webview_ready = false;
const std::string g_version = SNAPMAP_PLUS_VERSION;
std::string      g_game;
bool             g_pair_mismatch = false;

bool             g_sync_on = false;       /* "Synchronize with editor" checkbox */
int              g_displayed_eid = -1;    /* entity the state panel is showing */
uint64_t         g_last_list_sig = 0;
uint64_t         g_last_state_sig = 0;
uint64_t         g_last_sel_sig = 0;      /* forward-sync: last editor-selection signature */

volatile bool    g_cam_lock = false;
float            g_cam_xyz[3] = {0.0f, 0.0f, 0.0f};

UiCommandQueue   g_cmd_queue;

/* ---- Core lifecycle & polling state (private to this translation unit) ------------------------- */

static ICoreWebView2Controller              *g_controller = nullptr;
static BOOL g_devtools_enabled = FALSE;
static ComPtr<ICoreWebView2Environment>      g_webview_environment;
static ComPtr<ICoreWebView2Environment12>    g_webview_environment12;
static ComPtr<ICoreWebView2_17>              g_webview17;
static std::wstring                          g_html;
static std::string                           g_html_utf8;
static const wchar_t *const                  kEmbeddedPageUrl = L"https://app.snapmap-plus.local/index.html";

static unsigned int  g_config_status_flags = 0;
static bool          g_config_status_posted = false;
static volatile bool g_cam_read_published = false;  /* force one readout after each page navigation */
static int           g_last_selcount = -1;          /* last broadcast editor-selection count */

/* Pending object placement outcome for newEntity (Asset Browser / New Timeline). */
static bool          g_new_entity_wait = false;
static int           g_new_entity_wait_seq = 0;
static ULONGLONG     g_new_entity_wait_deadline = 0;
static std::string   g_new_entity_wait_label;

/* The page announces nothing until it receives this result; NOT_RUN means the main-thread call never started. */
#define UI_DELETE_NOT_RUN (-1000)

/* Every entity the editor holds, its reference and name whole. */
struct UiEnt { int eid; std::string id, name; int hidden; };
static std::vector<UiEnt> g_ents;

/* Rebuild the Timeline and Encounter Manager list when the entity signature changes. */
struct UiTl { int eid; std::string id, name; };
static std::vector<UiTl> g_tls;
static unsigned long g_list_seq = 0;

struct UiCollectPerf {
    unsigned calls, state_calls;
    unsigned long long collect_total_us, collect_max_us;
    unsigned long long poll_total_us, poll_max_us;
    unsigned long long selection_total_us, selection_max_us;
    unsigned long long state_total_us, state_max_us;
    int min_entities, max_entities, max_selection_count;
};
static UiCollectPerf g_collect_perf = {};

/* ---- Owned backend text and logging helpers ---------------------------------------------------- */

void ui_free_text(void *text)
{
    if (text && g_iface && g_iface->vtbl && g_iface->vtbl->free_text) g_iface->vtbl->free_text(g_iface, text);
}

std::string ui_take(char *text)
{
    std::string s(text ? text : "");
    ui_free_text(text);
    return s;
}

std::vector<std::string> ui_take_packed(char *text)
{
    std::vector<std::string> names;
    for (const char *p = text; p && *p; p += strlen(p) + 1) names.push_back(p);
    ui_free_text(text);
    return names;
}

static const char *kUiLogPath = "snapmap-plus\\logs\\snapmap-plus-ui.log";

void ui_log(const char *msg)
{
    static bool rolled = false;
    CreateDirectoryA("snapmap-plus", nullptr);
    CreateDirectoryA("snapmap-plus\\logs", nullptr);
    FILE *f = nullptr;
    if (!rolled) {
        rolled = true;
        log_rotate_if_large(kUiLogPath, LOG_ROTATE_CAP_BYTES);
    }
    if (fopen_s(&f, kUiLogPath, "a") == 0 && f) {
        SYSTEMTIME t; GetLocalTime(&t);
        fprintf(f, "[%02d:%02d:%02d.%03d] %s\n",
                t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, msg);
        fclose(f);
    }
}

void ui_logp(const char *fmt, ...)
{
    va_list ap, copy;
    va_start(ap, fmt);
    va_copy(copy, ap);
    int n = _vscprintf(fmt, copy);
    va_end(copy);
    std::string line(n > 0 ? (size_t)n : 0, '\0');
    if (n > 0) vsnprintf(&line[0], (size_t)n + 1, fmt, ap);
    va_end(ap);
    ui_log(line.c_str());
}

void ui_logf(const char *fmt, unsigned long a) { ui_logp(fmt, a); }

/* ---- Performance timing ------------------------------------------------------------------------ */

static unsigned long long ui_perf_now_us()
{
    static LARGE_INTEGER freq = []() { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f; }();
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    if (freq.QuadPart <= 0) return 0;
    unsigned long long ticks = (unsigned long long)now.QuadPart;
    unsigned long long hz = (unsigned long long)freq.QuadPart;
    return (ticks / hz) * 1000000ull + ((ticks % hz) * 1000000ull) / hz;
}

static void ui_perf_flush_collect(const char *reason)
{
    if (g_collect_perf.calls == 0) return;
    ui_logp("perf poll-window: end=%s calls=%u entities=%d..%d selected_max=%d total_avg_us=%llu total_max_us=%llu collect_avg_us=%llu collect_max_us=%llu selection_avg_us=%llu selection_max_us=%llu state_calls=%u state_avg_us=%llu state_max_us=%llu",
            reason ? reason : "unknown", g_collect_perf.calls,
            g_collect_perf.min_entities, g_collect_perf.max_entities,
            g_collect_perf.max_selection_count,
            g_collect_perf.poll_total_us / g_collect_perf.calls, g_collect_perf.poll_max_us,
            g_collect_perf.collect_total_us / g_collect_perf.calls, g_collect_perf.collect_max_us,
            g_collect_perf.selection_total_us / g_collect_perf.calls, g_collect_perf.selection_max_us,
            g_collect_perf.state_calls,
            g_collect_perf.state_calls ? g_collect_perf.state_total_us / g_collect_perf.state_calls : 0,
            g_collect_perf.state_max_us);
    g_collect_perf = {};
}

static void ui_perf_note_collect(unsigned long long us, int entities, const char *reason)
{
    if (!reason || strcmp(reason, "poll") != 0) {
        ui_logp("perf collect: reason=%s entities=%d duration_us=%llu",
                reason ? reason : "unknown", entities, us);
        return;
    }

    if (g_collect_perf.calls == 0) {
        g_collect_perf.min_entities = entities;
        g_collect_perf.max_entities = entities;
    } else {
        if (entities < g_collect_perf.min_entities) g_collect_perf.min_entities = entities;
        if (entities > g_collect_perf.max_entities) g_collect_perf.max_entities = entities;
    }
    g_collect_perf.calls++;
    g_collect_perf.collect_total_us += us;
    if (us > g_collect_perf.collect_max_us) g_collect_perf.collect_max_us = us;
    if (us >= 5000) {
        ui_logp("perf collect-slow: entities=%d duration_us=%llu", entities, us);
    }
}

static void ui_perf_note_poll(unsigned long long total_us, unsigned long long collect_us,
                               unsigned long long selection_us, unsigned long long state_us,
                               bool state_called, int entities, int selection_count)
{
    g_collect_perf.poll_total_us += total_us;
    if (total_us > g_collect_perf.poll_max_us) g_collect_perf.poll_max_us = total_us;
    g_collect_perf.selection_total_us += selection_us;
    if (selection_us > g_collect_perf.selection_max_us) g_collect_perf.selection_max_us = selection_us;
    if (state_called) {
        g_collect_perf.state_calls++;
        g_collect_perf.state_total_us += state_us;
        if (state_us > g_collect_perf.state_max_us) g_collect_perf.state_max_us = state_us;
    }
    if (selection_count > g_collect_perf.max_selection_count)
        g_collect_perf.max_selection_count = selection_count;
    if (total_us >= 10000) {
        ui_logp("perf poll-slow: entities=%d selected=%d total_us=%llu collect_us=%llu selection_us=%llu state_us=%llu",
                entities, selection_count, total_us, collect_us, selection_us,
                state_called ? state_us : 0);
    }
    if (g_collect_perf.calls >= 90) ui_perf_flush_collect("30-second-window");
}

/* ---- Hashing, path, and Win32 file helpers ----------------------------------------------------- */

static uint64_t hstr(uint64_t h, const char *s) { while (*s) { h = (h ^ (unsigned char)*s) * 1099511628211ull; s++; } return h; }
static uint64_t hint(uint64_t h, int v) { for (int i = 0; i < 4; i++) { h = (h ^ (unsigned char)(v & 0xff)) * 1099511628211ull; v >>= 8; } return h; }

bool ui_valid_name(const std::string &n) { return sh_prefab_host::valid_name(n); }

void ui_strip_trailing_sep(std::string &s)
{
    if (!s.empty() && (s.back() == '\\' || s.back() == '/')) s.pop_back();
}

std::wstring ui_widen(const char *utf8)
{
    std::wstring w;
    if (!utf8) return w;
    int wl = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
    if (wl > 0) { w.resize(wl - 1); if (wl > 1) MultiByteToWideChar(CP_UTF8, 0, utf8, -1, &w[0], wl); }
    return w;
}

std::wstring ui_wpath(const char *utf8)
{
    std::wstring w = ui_widen(utf8);
    for (wchar_t &c : w) if (c == L'/') c = L'\\';
    if (w.compare(0, 4, L"\\\\?\\") == 0) return w;
    if (w.size() >= 3 && w[1] == L':' && w[2] == L'\\') return L"\\\\?\\" + w;
    if (w.compare(0, 2, L"\\\\") == 0) return L"\\\\?\\UNC\\" + w.substr(2);
    return w;
}

std::wstring ui_local_snapmap_dir()
{
    PWSTR p = sh_profile_dir();
    std::wstring dir = p ? p : L"";
    if (p) CoTaskMemFree(p);
    return dir;
}

std::wstring ui_data_dir()
{
    std::wstring dir = ui_local_snapmap_dir();
    if (!dir.empty()) SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    return dir;
}

FILE *ui_open(const char *utf8_path, const wchar_t *mode)
{
    FILE *f = nullptr;
    if (!utf8_path || _wfopen_s(&f, ui_wpath(utf8_path).c_str(), mode) != 0) return nullptr;
    return f;
}

bool ui_exists(const char *utf8_path) { return GetFileAttributesW(ui_wpath(utf8_path).c_str()) != INVALID_FILE_ATTRIBUTES; }
bool ui_move(const char *from, const char *to) { return MoveFileW(ui_wpath(from).c_str(), ui_wpath(to).c_str()) != 0; }

const wchar_t *ui_fs_reason()
{
    DWORD e = GetLastError();
    switch (e) {
    case ERROR_ALREADY_EXISTS: case ERROR_FILE_EXISTS: return L"exists";
    case ERROR_SHARING_VIOLATION: case ERROR_LOCK_VIOLATION: case ERROR_ACCESS_DENIED: return L"inUse";
    case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: return L"missing";
    case ERROR_DIR_NOT_EMPTY: return L"notEmpty";
    default: {
        ui_logp("file operation failed: Windows error %lu", (unsigned long)e);
        return L"";
    }
    }
}

/* ---- Main-thread marshaling & SEH-guarded engine reads ----------------------------------------- */

bool ui_on_main(sh_main_call_fn fn, void *ctx, int timeout_ms)
{
    int r = 0;
    return g_iface && g_iface->vtbl && g_iface->vtbl->run_on_main &&
           g_iface->vtbl->run_on_main(g_iface, fn, ctx, timeout_ms, &r) == 1;
}

void ui_post_json(const wchar_t *json) { if (g_webview) g_webview->PostWebMessageAsJson(json); }

void ui_post_window_state(HWND hwnd)
{
    if (!hwnd) return;
    ui_post_json(IsZoomed(hwnd)
        ? L"{\"kind\":\"windowState\",\"maximized\":true}"
        : L"{\"kind\":\"windowState\",\"maximized\":false}");
}

static int ui_editor_ready()
{
    int r = 0;
    __try {
        if (SH_IFACE_HAS_SLOT(g_iface, editor_ready_poll))
            r = g_iface->vtbl->editor_ready_poll(g_iface) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { r = 0; }
    return r;
}

static int ui_entity_count_seh(int *out_ready)
{
    __try {
        if (!g_iface || !g_iface->vtbl) return 0;
        if (out_ready && g_iface->vtbl->editor_ready_poll) *out_ready = g_iface->vtbl->editor_ready_poll(g_iface) ? 1 : 0;
        return g_iface->vtbl->entity_count ? g_iface->vtbl->entity_count(g_iface) : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

static int ui_valid_id_seh(int id)
{
    __try { return !g_iface->vtbl->is_valid_id || g_iface->vtbl->is_valid_id(g_iface, id); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

static char *ui_id_string_seh(int id)
{
    __try { return g_iface->vtbl->id_to_string ? g_iface->vtbl->id_to_string(g_iface, id) : nullptr; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

static char *ui_displayname_seh(int id)
{
    __try { return g_iface->vtbl->get_displayname ? g_iface->vtbl->get_displayname(g_iface, id) : nullptr; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

static char *ui_classname_seh(int id)
{
    __try { return g_iface->vtbl->get_classname_copy ? g_iface->vtbl->get_classname_copy(g_iface, id) : nullptr; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

static char *ui_inherit_seh(int id)
{
    __try { return g_iface->vtbl->get_inherit_copy ? g_iface->vtbl->get_inherit_copy(g_iface, id) : nullptr; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

static char *ui_declsource_seh(int id)
{
    __try { return g_iface->vtbl->get_declsource_copy ? g_iface->vtbl->get_declsource_copy(g_iface, id) : nullptr; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

static int ui_dev_hidden_seh(int id)
{
    __try { return g_iface->vtbl->id_dev_layer_hidden && g_iface->vtbl->id_dev_layer_hidden(g_iface, id) ? 1 : 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

char *ui_serialize_selection_raw()
{
    __try { return g_iface->vtbl->serialize_selection(g_iface); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

int ui_hovered_id_seh()
{
    __try { return g_iface->vtbl->hovered_id(g_iface); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

int ui_apply_edit_seh(const sh_apply_item *it, int count, const char *op)
{
    __try { return g_iface->vtbl->apply_edit(g_iface, it, count, op) ? 1 : 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

int ui_apply_sync_seh(const sh_apply_item *it, int count, const char *op)
{
    __try {
        if (g_iface->vtbl->apply_sync) {
            int result = g_iface->vtbl->apply_sync(g_iface, it, count, op);
            return result == SH_APPLY_IN_PROGRESS ? result : result == count ? 1 : 0;
        }
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

int ui_is_entity_mode_seh()
{
    __try {
        return (g_iface && g_iface->vtbl && g_iface->vtbl->is_entity_mode &&
                g_iface->vtbl->is_entity_mode(g_iface)) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

static int ui_get_selection_seh(int *out, int max)
{
    int n = 0;
    __try {
        if (g_iface && g_iface->vtbl && g_iface->vtbl->get_selection) {
            n = g_iface->vtbl->get_selection(g_iface, out, max);
            if (n < 0) n = 0;
            if (n > max) n = max;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { n = 0; }
    return n;
}

int ui_get_selection(std::vector<int> &ids)
{
    int count = ui_entity_count_seh(nullptr);
    ids.assign((size_t)(count > 0 ? count : 0) + 1, 0);
    ids.resize((size_t)ui_get_selection_seh(ids.data(), (int)ids.size()));
    return (int)ids.size();
}

/* ---- Entity / timeline list & state publishing ------------------------------------------------- */

static int ui_collect(int *out_ready)
{
    if (out_ready) *out_ready = 0;
    g_ents.clear();
    if (!g_iface || !g_iface->vtbl) return 0;
    int count = ui_entity_count_seh(out_ready);
    for (int id = 0; id < count; id++) {
        if (!ui_valid_id_seh(id)) continue;
        std::string s = ui_take(ui_id_string_seh(id));
        if (s.empty() || s.compare(0, 5, "NULL_") == 0) continue;
        UiEnt e;
        e.eid = id;
        e.id = s;
        e.name = ui_take(ui_displayname_seh(id));
        e.hidden = ui_dev_hidden_seh(id);
        g_ents.push_back(e);
    }
    return (int)g_ents.size();
}

static int ui_collect_timed(int *out_ready, const char *reason, unsigned long long *elapsed_us = nullptr)
{
    unsigned long long started = ui_perf_now_us();
    int n = ui_collect(out_ready);
    unsigned long long finished = ui_perf_now_us();
    unsigned long long elapsed = finished >= started ? finished - started : 0;
    if (elapsed_us) *elapsed_us = elapsed;
    ui_perf_note_collect(elapsed, n, reason);
    return n;
}

static void ui_rescan_timelines(int n)
{
    g_tls.clear();
    if (!g_iface || !g_iface->vtbl || !g_iface->vtbl->get_classname_copy) return;
    for (int i = 0; i < n; i++) {
        if (g_ents[i].hidden) continue;
        std::string c = ui_take(ui_classname_seh(g_ents[i].eid));
        if (c == "idTarget_Timeline" || c == "idEncounterManager") {
            UiTl t;
            t.eid = g_ents[i].eid;
            t.id = g_ents[i].id;
            t.name = g_ents[i].name;
            g_tls.push_back(t);
        }
    }
}

static void ui_rescan_timelines_timed(int n, const char *reason)
{
    unsigned long long started = ui_perf_now_us();
    ui_rescan_timelines(n);
    unsigned long long finished = ui_perf_now_us();
    ui_logp("perf timeline-rescan: reason=%s entities=%d timelines=%d duration_us=%llu",
            reason ? reason : "unknown", n, (int)g_tls.size(),
            finished >= started ? finished - started : 0);
}

static bool ui_collect_state(int id, std::string &decl, std::string &cls, std::string &inh, std::string &dnm)
{
    decl.clear(); cls.clear(); inh.clear(); dnm.clear();
    if (!g_iface || !g_iface->vtbl || !ui_valid_id_seh(id)) return false;
    decl = ui_take(ui_declsource_seh(id));
    cls = ui_take(ui_classname_seh(id));
    inh = ui_take(ui_inherit_seh(id));
    dnm = ui_take(ui_displayname_seh(id));
    return true;
}

static uint64_t ui_list_sig(int n)
{
    uint64_t h = 1469598103934665603ull;
    for (int i = 0; i < n; i++) {
        h = hint(h, g_ents[i].eid);
        h = hstr(h, g_ents[i].id.c_str());
        h = hstr(h, g_ents[i].name.c_str());
        h = hint(h, g_ents[i].hidden);
    }
    return h ^ (uint64_t)n;
}

static void ui_emit_list(int n, int ready, const char *reason)
{
    if (!g_webview) return;
    unsigned long long started = ui_perf_now_us();
    unsigned long seq = ++g_list_seq;
    std::wstring json; json.reserve(((size_t)n + g_tls.size()) * 96 + 96);
    json += L"{\"kind\":\"list\",\"seq\":"; json += std::to_wstring(seq);
    json += L",\"version\":\""; json += sh_webview_json::escape_wide(g_version.c_str());
    json += L"\",\"renderer\":\""; json += sh_webview_json::escape_wide(sh_host_renderer_name());
    json += L"\",\"game\":\""; json += sh_webview_json::escape_wide(g_game.c_str());
    {
        std::string off;
        if (SH_IFACE_HAS_SLOT(g_iface, features_off)) off = ui_take(g_iface->vtbl->features_off(g_iface));
        json += L"\",\"featuresOff\":\""; json += sh_webview_json::escape_wide(off.c_str());
    }
    json += L"\",\"editorReady\":"; json += ready ? L"true" : L"false";
    json += L",\"count\":"; json += std::to_wstring(n);
    json += L",\"entities\":[";
    for (int i = 0; i < n; i++) {
        if (i) json += L",";
        json += L"{\"eid\":"; json += std::to_wstring(g_ents[i].eid);
        json += L",\"id\":\""; json += sh_webview_json::escape_wide(g_ents[i].id.c_str());
        json += L"\",\"name\":\""; json += sh_webview_json::escape_wide(g_ents[i].name.c_str());
        json += L"\",\"hidden\":"; json += g_ents[i].hidden ? L"true" : L"false";
        json += L"}";
    }
    json += L"],\"timelines\":[";
    for (size_t i = 0; i < g_tls.size(); i++) {
        if (i) json += L",";
        json += L"{\"eid\":"; json += std::to_wstring(g_tls[i].eid);
        json += L",\"id\":\""; json += sh_webview_json::escape_wide(g_tls[i].id.c_str());
        json += L"\",\"name\":\""; json += sh_webview_json::escape_wide(g_tls[i].name.c_str());
        json += L"\"}";
    }
    json += L"]}";
    unsigned long long built = ui_perf_now_us();
    HRESULT hr = g_webview->PostWebMessageAsJson(json.c_str());
    unsigned long long posted = ui_perf_now_us();
    ui_logp("perf list-emit: seq=%lu reason=%s entities=%d timelines=%d json_chars=%llu build_us=%llu post_us=%llu hr=0x%08lx",
            seq, reason ? reason : "unknown", n, (int)g_tls.size(),
            (unsigned long long)json.size(), built >= started ? built - started : 0,
            posted >= built ? posted - built : 0, (unsigned long)hr);
}

void ui_send_list(const char *reason)
{
    int ready = 0; int n = ui_collect_timed(&ready, reason);
    uint64_t sig = ui_list_sig(n);
    if (sig != g_last_list_sig) ui_rescan_timelines_timed(n, reason);
    g_last_list_sig = sig;
    ui_emit_list(n, ready, reason);
}

void ui_send_state(int id, bool autoflag)
{
    if (!g_webview) return;
    std::string declText, clsText, inhText, dnmText;
    bool ok = ui_collect_state(id, declText, clsText, inhText, dnmText);
    const char *decl = declText.c_str(), *cls = clsText.c_str(), *inh = inhText.c_str(), *dnm = dnmText.c_str();
    uint64_t sig = hstr(hstr(hstr(hstr(1469598103934665603ull, decl), cls), inh), dnm) ^ (uint64_t)id;
    if (autoflag && sig == g_last_state_sig) return;
    g_last_state_sig = sig;
    std::wstring json = L"{\"kind\":\"state\",\"auto\":"; json += autoflag ? L"true" : L"false";
    json += L",\"eid\":"; json += std::to_wstring(id);
    json += L",\"ok\":"; json += ok ? L"true" : L"false";
    json += L",\"decl\":\"";        json += sh_webview_json::escape_wide(decl); json += L"\"";
    json += L",\"classname\":\"";   json += sh_webview_json::escape_wide(cls);  json += L"\"";
    json += L",\"inherit\":\"";     json += sh_webview_json::escape_wide(inh);  json += L"\"";
    json += L",\"displayname\":\""; json += sh_webview_json::escape_wide(dnm);  json += L"\"}";
    g_webview->PostWebMessageAsJson(json.c_str());
}

void ui_send_entity_peek(int id)
{
    if (!g_webview) return;
    std::string declText, clsText, inhText, dnmText;
    bool ok = ui_collect_state(id, declText, clsText, inhText, dnmText);
    std::wstring json = L"{\"kind\":\"entityDeclPeek\",\"eid\":";
    json += std::to_wstring(id);
    json += L",\"ok\":";            json += ok ? L"true" : L"false";
    json += L",\"decl\":\"";        json += sh_webview_json::escape_wide(declText.c_str()); json += L"\"";
    json += L",\"classname\":\"";   json += sh_webview_json::escape_wide(clsText.c_str());  json += L"\"";
    json += L",\"inherit\":\"";     json += sh_webview_json::escape_wide(inhText.c_str());  json += L"\"";
    json += L",\"displayname\":\""; json += sh_webview_json::escape_wide(dnmText.c_str());  json += L"\"}";
    g_webview->PostWebMessageAsJson(json.c_str());
}

void ui_send_map_decl_snapshot()
{
    if (!g_webview) return;
    int ready = 0;
    int n = ui_collect_timed(&ready, "map-decl-check");
    std::wstring json;
    json.reserve((size_t)n * 220u + 128u);
    json += L"{\"kind\":\"mapDeclSnapshot\",\"editorReady\":";
    json += ready ? L"true" : L"false";
    json += L",\"entities\":[";
    int emitted = 0;
    std::string declText, clsText, inhText, dnmText;
    for (int i = 0; i < n; i++) {
        const auto &e = g_ents[i];
        if (e.id.compare(0, 16, "snapmaps/filter/") == 0) continue;
        if (!ui_collect_state(e.eid, declText, clsText, inhText, dnmText)) continue;
        if (emitted++) json += L",";
        json += L"{\"eid\":";           json += std::to_wstring(e.eid);
        json += L",\"id\":\"";          json += sh_webview_json::escape_wide(e.id.c_str());      json += L"\"";
        json += L",\"name\":\"";        json += sh_webview_json::escape_wide(dnmText.c_str());   json += L"\"";
        json += L",\"hidden\":";        json += e.hidden ? L"true" : L"false";
        json += L",\"classname\":\"";   json += sh_webview_json::escape_wide(clsText.c_str());   json += L"\"";
        json += L",\"inherit\":\"";     json += sh_webview_json::escape_wide(inhText.c_str());   json += L"\"";
        json += L",\"decl\":\"";        json += sh_webview_json::escape_wide(declText.c_str());  json += L"\"}";
    }
    json += L"]}";
    g_webview->PostWebMessageAsJson(json.c_str());
}

/* ---- Camera origin read/write ------------------------------------------------------------------ */

static void ui_cam_write()
{
    __try {
        if (g_iface && g_iface->vtbl && g_iface->vtbl->set_editor_vec3)
            g_iface->vtbl->set_editor_vec3(g_iface, g_cam_xyz);
    } __except (EXCEPTION_EXECUTE_HANDLER) { }
}

static void ui_cam_read_send()
{
    float cam[3] = {0.0f, 0.0f, 0.0f};
    int ok = 0;
    __try {
        if (g_iface && g_iface->vtbl && g_iface->vtbl->get_editor_vec3) { g_iface->vtbl->get_editor_vec3(g_iface, cam); ok = 1; }
    } __except (EXCEPTION_EXECUTE_HANDLER) { ok = 0; }
    if (!ok) return;
    if (g_cam_read_published &&
        fabsf(cam[0] - g_cam_xyz[0]) < 1e-4f &&
        fabsf(cam[1] - g_cam_xyz[1]) < 1e-4f &&
        fabsf(cam[2] - g_cam_xyz[2]) < 1e-4f) return;
    g_cam_xyz[0] = cam[0]; g_cam_xyz[1] = cam[1]; g_cam_xyz[2] = cam[2];
    wchar_t m[192];
    _snwprintf_s(m, _countof(m), _TRUNCATE, L"{\"kind\":\"camera\",\"x\":%.6f,\"y\":%.6f,\"z\":%.6f}", cam[0], cam[1], cam[2]);
    ui_post_json(m);
    g_cam_read_published = true;
}

/* ---- Main-thread editor edit handlers ---------------------------------------------------------- */

static int ui_apply_save(const UiPendingCommand &cmd)
{
    int result = -2;
    __try {
        if (!g_iface || !g_iface->vtbl) return -2;
        int id = cmd.eid;
        if (id < 0) return -2;
        if (g_iface->vtbl->is_valid_id && !g_iface->vtbl->is_valid_id(g_iface, id)) return -2;
        /* One call carries the whole edit: the backend writes the pair, rebuilds the body under it, names the
         * entity and redraws it once (entity_state.h). */
        auto apply = g_iface->vtbl->apply_entity_state;
        if (!apply) return -2;
        sh_entity_state_edit edit = { cmd.classname.c_str(), cmd.inherit.c_str(), cmd.decl.c_str(),
                                      cmd.displayname.c_str() };
        int r = apply(g_iface, id, &edit);
        result = r == 1 ? 1 : r == 0 ? 0 : -2;
    } __except (EXCEPTION_EXECUTE_HANDLER) { result = -2; }
    return result;
}

/* Window deletion runs DOOM's own Delete Selection through one backend call (delete_entities); a backend without
 * that slot refuses. Runs on the main thread inside ui_main_edits. */
static void ui_apply_deletes(const std::vector<int> &eids, int &status, sh_delete_result &result)
{
    memset(&result, 0, sizeof result);
    status = SH_DELETE_UNAVAILABLE;
    __try {
        if (SH_IFACE_HAS_SLOT(g_iface, delete_entities) && !eids.empty())
            status = g_iface->vtbl->delete_entities(g_iface, eids.data(), (int)eids.size(), &result);
    } __except (EXCEPTION_EXECUTE_HANDLER) { status = SH_DELETE_FAULT; }
}

static int ui_apply_select_in_editor(const std::vector<int> &eids)
{
    ui_logf("select-in-editor: apply start ids=%lu", (unsigned long)eids.size());
    int busy = 0;
    if (g_iface && g_iface->vtbl && g_iface->vtbl->manipulation_in_progress)
        busy = g_iface->vtbl->manipulation_in_progress(g_iface);
    if (busy) {
        ui_log(busy == 2 ? "select-in-editor: REFUSED -- a native editor action is finishing"
                          : "select-in-editor: REFUSED -- editor is mid-manipulation (grab/hold)");
        return busy;
    }
    __try {
        if (g_iface && g_iface->vtbl) {
            if (g_iface->vtbl->clear_selection) { ui_log("select-in-editor: clear"); g_iface->vtbl->clear_selection(g_iface); }
            if (g_iface->vtbl->add_to_selection)
                for (size_t i = 0; i < eids.size(); i++) {
                    int id = eids[i];
                    if (id < 0) continue;
                    if (g_iface->vtbl->is_valid_id && !g_iface->vtbl->is_valid_id(g_iface, id)) { ui_logf("select-in-editor: skip invalid id=%lu", (unsigned long)id); continue; }
                    ui_logf("select-in-editor: add id=%lu", (unsigned long)id);
                    g_iface->vtbl->add_to_selection(g_iface, id);
                }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { ui_log("select-in-editor: SEH in apply"); }
    ui_log("select-in-editor: apply done");
    return 0;
}

static void ui_apply_deselect()
{
    __try {
        if (g_iface && g_iface->vtbl && g_iface->vtbl->clear_selection) g_iface->vtbl->clear_selection(g_iface);
    } __except (EXCEPTION_EXECUTE_HANDLER) { ui_log("deselect: SEH in apply"); }
}

static int ui_set_one_name_seh(int id, const char *name)
{
    __try {
        if (!g_iface || !g_iface->vtbl || !g_iface->vtbl->set_entity_0x170) return 0;
        if (g_iface->vtbl->is_valid_id && !g_iface->vtbl->is_valid_id(g_iface, id)) return 0;
        g_iface->vtbl->set_entity_0x170(g_iface, id, name);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

static void ui_apply_set_display_names(const std::vector<int> &eids, const std::vector<std::string> &names,
                                        int &applied, int &failed)
{
    applied = 0; failed = 0;
    for (size_t i = 0; i < eids.size() && i < names.size(); i++) {
        if (ui_set_one_name_seh(eids[i], names[i].c_str())) applied++;
        else failed++;
    }
}

static void ui_post_delete_result(int status, const sh_delete_result &r)
{
    wchar_t m[320];
    char l[256];
    if (status == UI_DELETE_NOT_RUN) {
        ui_post_json(L"{\"kind\":\"deleteResult\",\"status\":\"timeout\"}");
        ui_log("delete: the game did not run the request within the wait; nothing was deleted");
        return;
    }
    _snwprintf_s(m, _countof(m), _TRUNCATE,
                 L"{\"kind\":\"deleteResult\",\"status\":%d,\"busy\":%d,\"requested\":%d,\"targets\":%d,"
                 L"\"released\":%d,\"firstId\":%d,\"deselected\":%d,\"rolledBack\":%d}",
                 status, r.busy, r.requested, r.targets, r.released, r.first_id,
                 r.deselected, r.rolled_back);
    ui_post_json(m);
    _snprintf_s(l, sizeof l, _TRUNCATE,
                "delete: status=%d busy=%d requested=%d targets=%d released=%d first=%d "
                "deselected=%d hover_cleared=%d wire_cleared=%d rolled_back=%d",
                status, r.busy, r.requested, r.targets, r.released, r.first_id,
                r.deselected, r.hover_cleared, r.wire_cleared, r.rolled_back);
    ui_log(l);
}

struct UiMainEdits {
    const UiPendingCommand *cmd;
    bool cam_only;
    int save_result;
    int delete_status;
    sh_delete_result delete_result;
    int select_refused;
    int set_names_applied;
    int set_names_failed;
};

static int ui_main_edits(void *ctx)
{
    UiMainEdits *e = (UiMainEdits *)ctx;
    if (e->cam_only) {
        ui_cam_write();
        return 1;
    }
    if (!e->cmd) return 1;
    switch (e->cmd->kind) {
    case UiCmdKind::SaveEntity:
        e->save_result = ui_apply_save(*e->cmd);
        break;
    case UiCmdKind::DeleteEntities:
        ui_apply_deletes(e->cmd->eids, e->delete_status, e->delete_result);
        break;
    case UiCmdKind::SelectInEditor:
        e->select_refused = ui_apply_select_in_editor(e->cmd->eids);
        break;
    case UiCmdKind::Deselect:
        ui_apply_deselect();
        break;
    case UiCmdKind::SetDisplayNames:
        ui_apply_set_display_names(e->cmd->eids, e->cmd->names, e->set_names_applied, e->set_names_failed);
        break;
    case UiCmdKind::CamSet:
        ui_cam_write();
        break;
    default:
        break;
    }
    return 1;
}

/* ---- Timeline serialization & save, and new-entity placement ----------------------------------- */

#define SH_UI_SERIALIZE_THREW ((char *)(intptr_t)-1)

static char *ui_serialize_entity_seh(int id)
{
    __try { return g_iface->vtbl->serialize_entity(g_iface, id); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return SH_UI_SERIALIZE_THREW; }
}

static int ui_serialize_entity_whole(int id, std::string &buf, const char *what)
{
    char l[256];
    buf.clear();
    if (!(g_iface && g_iface->vtbl && g_iface->vtbl->serialize_entity && id >= 0)) {
        _snprintf_s(l, sizeof l, _TRUNCATE, "%s: entity %d NOT ATTEMPTED -- interface/vtable missing or bad id", what, id);
        ui_log(l);
        return 0;
    }
    char *json = ui_serialize_entity_seh(id);
    if (json == SH_UI_SERIALIZE_THREW) {
        _snprintf_s(l, sizeof l, _TRUNCATE, "%s: entity %d RAISED inside serialize_entity -- engine fault", what, id);
        ui_log(l);
        return 0;
    }
    buf = ui_take(json);
    if (buf.empty()) {
        _snprintf_s(l, sizeof l, _TRUNCATE, "%s: entity %d could not be read", what, id);
        ui_log(l);
    }
    return (int)buf.size();
}

struct UiSerializeMain { int id; std::string *buf; const char *what; int n; };

static int ui_serialize_entity_main(void *ctx)
{
    UiSerializeMain *m = (UiSerializeMain *)ctx;
    m->n = ui_serialize_entity_whole(m->id, *m->buf, m->what);
    return 1;
}

static int ui_serialize_entity_on_main(int id, std::string &buf, const char *what)
{
    UiSerializeMain m = { id, &buf, what, 0 };
    if (!ui_on_main(ui_serialize_entity_main, &m, UI_MAIN_WAIT_MS)) {
        ui_logp("%s: entity %d not read -- the game did not run the request within the wait", what, id);
        return 0;
    }
    return m.n;
}

static void ui_exec_open_timeline(int eid)
{
    std::string buf;
    int len = ui_serialize_entity_on_main(eid, buf, "timeline-open");
    if (!g_webview) return;
    bool ok = len > 0;
    std::wstring m = L"{\"kind\":\"timelineData\",\"eid\":"; m += std::to_wstring(eid);
    m += L",\"ok\":"; m += ok ? L"true" : L"false";
    m += L",\"json\":\""; if (ok) m += sh_webview_json::escape_wide(buf.c_str()); m += L"\"}";
    g_webview->PostWebMessageAsJson(m.c_str());
}

static void ui_exec_resolve_entity(int eid)
{
    std::string buf;
    int len = ui_serialize_entity_on_main(eid, buf, "entity-resolve");
    if (!g_webview) return;
    bool ok = len > 0;
    std::wstring m = L"{\"kind\":\"entityInherit\",\"eid\":"; m += std::to_wstring(eid);
    m += L",\"ok\":"; m += ok ? L"true" : L"false";
    m += L",\"json\":\""; if (ok) m += sh_webview_json::escape_wide(buf.c_str()); m += L"\"}";
    g_webview->PostWebMessageAsJson(m.c_str());
}

static void ui_exec_save_timeline(int eid, const std::string &json_utf8)
{
    int result = 0;
    if (eid >= 0 && !json_utf8.empty()) {
        if (!g_iface || !g_iface->vtbl || !g_iface->vtbl->apply_sync) {
            ui_log("save-timeline: ABORT (iface/slot missing)");
        } else {
            sh_apply_item it; it.kind = 0; it.id = eid; it.text = json_utf8.c_str();
            result = ui_apply_sync_seh(&it, 1, "save-timeline");
            ui_logp("save-timeline: eid=%d ok=%d", eid, result);
        }
    }
    std::wstring m = L"{\"kind\":\"saveTimelineResult\",\"eid\":"; m += std::to_wstring(eid);
    m += L",\"result\":"; m += std::to_wstring(result); m += L"}";
    ui_post_json(m.c_str());
}

/* A single outstanding asset job owns its input. The UI thread keeps
 * pumping while its worker composes the stock unit and indexes it. Only
 * the UI poll submits a paste, after rechecking the target and selection. */
struct UiAssetPlacement {
    std::string json, label, reason;
    int context = 0;
    HANDLE thread = nullptr;
    volatile LONG cancelled = 0;
    ULONGLONG progress_at = 0;
};
static UiAssetPlacement g_asset_placement;

bool ui_new_entity_pending() { return g_asset_placement.thread || g_new_entity_wait; }

void ui_cancel_asset_placement()
{
    auto &job = g_asset_placement;
    if (job.thread) InterlockedExchange(&job.cancelled, 1);
}

static DWORD WINAPI ui_prepare_asset(void *arg)
{
    auto &job = *static_cast<UiAssetPlacement *>(arg);
    sh_module_prefab_call call = {};
    call.op = SH_MODULE_PREFAB_PREPARE_ASSET;
    call.cancel_flag = &job.cancelled;
    call.editor_context = job.context;
    call.text = job.json.c_str();
    call.text_len = job.json.size();
    int r = ui_module_prefab_call(&call);
    if (call.out) {
        if (call.out[0]) job.reason = call.out;
        ui_free_text(call.out);
    }
    return r == 1 ? 1 : 0;
}

static void ui_new_entity_reply(const std::string &label, int result, const char *reason = nullptr)
{
    std::wstring m = L"{\"kind\":\"newEntityResult\",\"result\":"; m += std::to_wstring(result);
    if (reason) { m += L",\"reason\":\""; m += sh_webview_json::escape_wide(reason); m += L"\""; }
    m += L",\"label\":\""; m += sh_webview_json::escape_wide(label.c_str()); m += L"\"}";
    ui_post_json(m.c_str());
}

static void ui_exec_new_entity(const std::string &json_utf8, const std::string &label,
                               bool asset, int context, bool prepared = false)
{
    int result = -1;
    sh_prefab_watch watch = {};
    if (const char *blocked = ui_placement_blocked(watch)) {
        /* A rejected second request must not clear the active job's progress. */
        ui_new_entity_reply(label, prepared ? -8 : -5, blocked);
        return;
    }
    if (!json_utf8.empty()) {
        if (!g_iface || !g_iface->vtbl || !g_iface->vtbl->apply_edit) {
            ui_log("new-entity: ABORT (iface/slot missing)");
        } else if (g_iface->vtbl->is_entity_mode && !ui_is_entity_mode_seh()) {
            ui_log("new-entity: REFUSED (editor is not in Object mode)");
            result = -4;
        } else if (g_iface->vtbl->hovered_id && ui_hovered_id_seh() >= 0) {
            ui_log("new-entity: REFUSED (hovering an entity -- the engine will not paste there)");
            result = -2;
        } else {
            std::vector<int> ne_selids;
            if (ui_get_selection(ne_selids) > 0) {
                ui_log("new-entity: REFUSED (editor selection is not empty)");
                result = -3;
            } else if (asset && !prepared) {
                sh_module_prefab_call st = {};
                st.op = SH_MODULE_PREFAB_STATE;
                if (ui_module_prefab_call(&st) != 1 || !st.map_open || !context || st.editor_context != context) result = -7;
                else {
                    auto &job = g_asset_placement;
                    job.json = json_utf8;
                    job.label = label;
                    job.reason.clear();
                    job.context = st.editor_context;
                    InterlockedExchange(&job.cancelled, 0);
                    job.progress_at = GetTickCount64() + 250;
                    job.thread = CreateThread(nullptr, 0, ui_prepare_asset, &job, 0, nullptr);
                    if (job.thread) return;
                    job = {};
                }
            } else {
                sh_apply_item it;
                it.kind = asset ? SH_APPLY_PREPARED_ASSET : 2;
                it.id = asset ? context : 0;
                it.text = json_utf8.c_str();
                result = ui_apply_edit_seh(&it, 1, "new-entity");
                ui_logp("new-entity: '%s' queued=%d (stage + auto pick-up), %zu bytes",
                        label.c_str(), result, json_utf8.size());
                if (result == 1) {
                    g_new_entity_wait = true;
                    g_new_entity_wait_seq = watch.place_seq;
                    /* The timeout starts only after native placement was requested. */
                    g_new_entity_wait_deadline = GetTickCount64() + 10000;
                    g_new_entity_wait_label = label;
                }
            }
        }
    }
    if (!g_new_entity_wait) ui_new_entity_reply(label, result);
}

static void ui_poll_new_entity_outcome()
{
    auto &job = g_asset_placement;
    if (job.thread) {
        DWORD pid = 0, result = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &pid);
        if (pid == GetCurrentProcessId() && (GetAsyncKeyState(VK_ESCAPE) & 0x8000)) ui_cancel_asset_placement();
        if (WaitForSingleObject(job.thread, 0) != WAIT_OBJECT_0) {
            if (!job.cancelled && job.progress_at && GetTickCount64() >= job.progress_at) {
                job.progress_at = 0;
                ui_new_entity_reply(job.label, 3);
            }
            return;
        }
        GetExitCodeThread(job.thread, &result);
        CloseHandle(job.thread);
        job.thread = nullptr;
        sh_module_prefab_call st = {};
        st.op = SH_MODULE_PREFAB_STATE;
        if (job.cancelled) ui_new_entity_reply(job.label, -6);
        else if (ui_module_prefab_call(&st) != 1 || !st.map_open || st.editor_context != job.context)
            ui_new_entity_reply(job.label, -7);
        else if (result != 1) ui_new_entity_reply(job.label, -1, job.reason.empty() ? nullptr : job.reason.c_str());
        else ui_exec_new_entity(job.json, job.label, true, job.context, true);
        job = {};
    }
    if (!g_new_entity_wait) return;
    sh_prefab_watch watch;
    std::string reason;
    bool decided = ui_prefab_watch(&watch, &reason) >= 0 && watch.place_seq != g_new_entity_wait_seq;
    if (!decided && GetTickCount64() < g_new_entity_wait_deadline) return;
    g_new_entity_wait = false;
    const char *placed = !decided ? "unknown"
                       : watch.place_result == SH_PREFAB_PLACE_QUEUED ? "queued"
                       : watch.place_result == SH_PREFAB_PLACE_STAGED ? "staged" : "failed";
    int res = !decided ? 0
            : watch.place_result == SH_PREFAB_PLACE_MAP_CHANGED ? -7
            : watch.place_result == SH_PREFAB_PLACE_QUEUED ? 1
            : watch.place_result == SH_PREFAB_PLACE_STAGED ? 2 : -1;
    std::wstring m = L"{\"kind\":\"newEntityResult\",\"result\":"; m += std::to_wstring(res);
    m += L",\"label\":\""; m += sh_webview_json::escape_wide(g_new_entity_wait_label.c_str());
    m += L"\",\"placed\":\""; m += sh_webview_json::escape_wide(placed);
    m += L"\",\"reason\":\""; m += sh_webview_json::escape_wide(decided ? reason.c_str() : "");
    m += L"\"}";
    ui_post_json(m.c_str());
    ui_log(("new-entity: '" + g_new_entity_wait_label + "' " + placed +
            (decided && !reason.empty() ? ": " + reason : "")).c_str());
}

/* ---- Zero-copy shared-buffer prefab mesh completion -------------------------------------------- */

bool ui_post_shared(const void *bytes, size_t count, const std::wstring &metadata)
{
    ComPtr<ICoreWebView2SharedBuffer> shared;
    BYTE *dst = nullptr;
    if (!bytes || !count || !g_webview_environment12 || !g_webview17 ||
        FAILED(g_webview_environment12->CreateSharedBuffer((UINT64)count, shared.GetAddressOf())) || !shared ||
        FAILED(shared->get_Buffer(&dst)) || !dst) return false;
    memcpy(dst, bytes, count);
    return SUCCEEDED(g_webview17->PostSharedBufferToScript(shared.Get(),
                     COREWEBVIEW2_SHARED_BUFFER_ACCESS_READ_ONLY, metadata.c_str()));
}

static void ui_send_prefab_mesh_completion()
{
    if (!g_iface || !g_iface->vtbl || !g_iface->vtbl->get_prefab_mesh) return;
    void *blob = nullptr;
    int needed = g_iface->vtbl->get_prefab_mesh(g_iface, &blob);
    if (needed <= 0 || !blob) { ui_free_text(blob); return; }

    std::wstring meta = L"{\"kind\":\"prefabMesh\",\"bytes\":";
    meta += std::to_wstring(needed); meta += L"}";
    if (!ui_post_shared(blob, (size_t)needed, meta))
        ui_post_json(L"{\"kind\":\"prefabMeshTransportUnavailable\"}");
    ui_free_text(blob);
}

/* ---- Config transport -------------------------------------------------------------------------- */

int ui_config_get_json(const std::string &key, std::string &value, unsigned int *out_flags)
{
    unsigned int flags = 0;
    char *json = nullptr;
    value.clear();
    if (out_flags) *out_flags = 0;
    if (key.empty() || g_pair_mismatch || !SH_IFACE_HAS_SLOT(g_iface, config_get_json))
        return -1;
    int got = g_iface->vtbl->config_get_json(g_iface, key.c_str(), &json, &flags);
    if (out_flags) *out_flags = flags;
    value = ui_take(json);
    return got < 0 ? -1 : (int)value.size();
}

static void ui_post_config_value(const std::string &key)
{
    std::string value;
    unsigned int flags = 0;
    int got = ui_config_get_json(key, value, &flags);
    g_config_status_flags |= flags;
    std::wstring message = L"{\"kind\":\"configValue\",\"key\":\"";
    message += sh_webview_json::escape_wide(key.c_str());
    message += L"\",\"valueJson\":\"";
    if (got >= 0) message += sh_webview_json::escape_wide(value.c_str());
    message += L"\",\"result\":";
    message += got >= 0 ? L"1}" : L"0}";
    ui_post_json(message.c_str());
}

static void ui_post_config_set_result(const std::string &key, int result)
{
    std::wstring message = L"{\"kind\":\"configSetResult\",\"key\":\"";
    message += sh_webview_json::escape_wide(key.c_str());
    message += L"\",\"result\":";
    message += std::to_wstring(result);
    message += L"}";
    ui_post_json(message.c_str());
}

static void ui_post_config_status()
{
    if (g_config_status_posted) return;
    std::wstring message = L"{\"kind\":\"configStatus\",\"flags\":";
    message += std::to_wstring(g_config_status_flags);
    message += L"}";
    ui_post_json(message.c_str());
    g_config_status_posted = true;
}

/* ---- Native window and WebView2 lifecycle ------------------------------------------------------ */

static LRESULT CALLBACK UiWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_SIZE:
        if (g_controller) { RECT rc; GetClientRect(hwnd, &rc); g_controller->put_Bounds(rc); }
        ui_post_window_state(hwnd);
        return 0;
    case WM_CLOSE: {
        static bool told = false;
        if (!told && g_webview_ready) { told = true; ui_post_json(L"{\"kind\":\"closeRefused\"}"); }
        return 0;
    }
    case WM_NCCALCSIZE:
        if (wp) {
            if (IsZoomed(hwnd)) {
                NCCALCSIZE_PARAMS *p = (NCCALCSIZE_PARAMS *)lp;
                int fx = GetSystemMetrics(SM_CXFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
                int fy = GetSystemMetrics(SM_CYFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
                p->rgrc[0].left += fx; p->rgrc[0].right -= fx;
                p->rgrc[0].top  += fy; p->rgrc[0].bottom -= fy;
            }
            return 0;
        }
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void ui_create_window()
{
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc); wc.lpfnWndProc = UiWndProc; wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW); wc.lpszClassName = L"SnapmapPlusStudioWebView";
    wc.style = CS_NOCLOSE;
    RegisterClassExW(&wc);
    g_hwnd = CreateWindowExW(0, L"SnapmapPlusStudioWebView", L"Snapmap+",
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 1440, 900, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (g_hwnd) {
        MARGINS shadow = {1, 1, 1, 1};
        HRESULT hr = DwmExtendFrameIntoClientArea(g_hwnd, &shadow);
        if (FAILED(hr)) ui_logf("DwmExtendFrameIntoClientArea failed hr=0x%08lx", (unsigned long)hr);
    }
    if (g_hwnd)
        SetWindowPos(g_hwnd, nullptr, 0, 0, 0, 0,
                     SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    ui_logf("window created (hwnd=%lu)", (unsigned long)(uintptr_t)g_hwnd);
}

void ui_model_placement_info(const std::wstring &json);
void ui_material_dims(const std::wstring &json);

static HRESULT on_message(ICoreWebView2 *, ICoreWebView2WebMessageReceivedEventArgs *args)
{
    if (!args) return S_OK;
    LPWSTR source = nullptr;
    bool trusted = SUCCEEDED(args->get_Source(&source)) && source &&
                   (_wcsicmp(source, kEmbeddedPageUrl) == 0);
    if (source) CoTaskMemFree(source);
    if (!trusted) return S_OK;
    LPWSTR jp = nullptr;
    if (SUCCEEDED(args->get_WebMessageAsJson(&jp)) && jp) {
        sh_config_message config_message = sh_extract_config_message(jp, SIZE_MAX, SIZE_MAX);
        if (config_message.kind != SH_CONFIG_MESSAGE_OTHER) {
            CoTaskMemFree(jp);
            std::string key, value;
            bool fields_valid = config_message.fields_valid;
            if (fields_valid) {
                key = sh_webview_json::to_utf8(config_message.key);
                if (config_message.kind == SH_CONFIG_MESSAGE_SET)
                    value = sh_webview_json::to_utf8(config_message.value_json);
                fields_valid = !key.empty() && key.find('\0') == std::string::npos;
                if (config_message.kind == SH_CONFIG_MESSAGE_SET)
                    fields_valid = fields_valid && value.find('\0') == std::string::npos;
            }
            if (config_message.kind == SH_CONFIG_MESSAGE_GET) {
                if (!fields_valid) key.clear();
                ui_post_config_value(key);
            } else {
                int result = SH_CONFIG_SET_REJECTED;
                if (fields_valid && SH_IFACE_HAS_SLOT(g_iface, config_set_json))
                    result = g_iface->vtbl->config_set_json(g_iface, key.c_str(), value.c_str());
                if (!fields_valid) key.clear();
                ui_post_config_set_result(key, result);
            }
            return S_OK;
        }

        std::wstring json(jp); CoTaskMemFree(jp);
        if (g_pair_mismatch) return S_OK;
        std::wstring cmd = sh_mods_message::route(json);
        if (cmd.empty()) {
            std::wstring kind;
            sh_webview_json::get_string(json, L"kind", kind);
            ui_logp("page: a message with no \"cmd\" route was ignored (kind \"%.40ls\", %u characters)",
                    kind.c_str(), (unsigned)json.size());
        } else if (cmd == L"modelPlacementInfo") {
            ui_model_placement_info(json);
        } else if (cmd == L"materialDims") {
            ui_material_dims(json);
        } else {
            ui_dispatch_command(cmd, json);
        }
    }
    return S_OK;
}

static HRESULT on_nav_completed(ICoreWebView2 *, ICoreWebView2NavigationCompletedEventArgs *args)
{
    BOOL success = FALSE;
    if (!args || FAILED(args->get_IsSuccess(&success)) || !success) {
        COREWEBVIEW2_WEB_ERROR_STATUS status = COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN;
        if (args) args->get_WebErrorStatus(&status);
        ui_logf("NavigationCompleted FAILED status=%lu", (unsigned long)status);
        return S_OK;
    }
    g_cam_lock = false;
    g_cam_read_published = false;
    g_webview_ready = true;
    if (g_pair_mismatch) {
        ui_post_json(L"{\"kind\":\"installMismatch\"}");
        return S_OK;
    }
    ui_post_config_status();
    ui_send_list("navigation-completed");
    return S_OK;
}

static HRESULT on_web_resource_requested(ICoreWebView2 *, ICoreWebView2WebResourceRequestedEventArgs *args)
{
    if (!args || !g_webview_environment) return S_OK;
    ComPtr<ICoreWebView2WebResourceRequest> req;
    if (FAILED(args->get_Request(&req)) || !req) return S_OK;
    LPWSTR uri = nullptr;
    if (FAILED(req->get_Uri(&uri)) || !uri) return S_OK;
    bool match = (_wcsicmp(uri, kEmbeddedPageUrl) == 0);
    CoTaskMemFree(uri);
    if (!match) return S_OK;

    const size_t len = g_html_utf8.size();
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, len ? len : 1);
    if (!mem) return E_OUTOFMEMORY;
    void *dst = GlobalLock(mem);
    if (!dst) { GlobalFree(mem); return E_OUTOFMEMORY; }
    if (len) memcpy(dst, g_html_utf8.data(), len);
    GlobalUnlock(mem);

    ComPtr<IStream> stream;
    HRESULT hr = CreateStreamOnHGlobal(mem, TRUE, stream.GetAddressOf());
    if (FAILED(hr) || !stream) { GlobalFree(mem); return hr; }
    ULARGE_INTEGER sz; sz.QuadPart = (ULONGLONG)len;
    stream->SetSize(sz);
    LARGE_INTEGER zero = {};
    stream->Seek(zero, STREAM_SEEK_SET, nullptr);

    ComPtr<ICoreWebView2WebResourceResponse> resp;
    hr = g_webview_environment->CreateWebResourceResponse(
        stream.Get(), 200, L"OK",
        L"Content-Type: text/html; charset=utf-8\r\nCache-Control: no-store",
        resp.GetAddressOf());
    if (SUCCEEDED(hr) && resp) args->put_Response(resp.Get());
    return S_OK;
}

static HRESULT on_navigation_starting(ICoreWebView2 *, ICoreWebView2NavigationStartingEventArgs *args)
{
    if (!args) return S_OK;
    LPWSTR uri = nullptr;
    bool allowed = false;
    if (SUCCEEDED(args->get_Uri(&uri)) && uri) {
        allowed = (_wcsicmp(uri, kEmbeddedPageUrl) == 0);
        CoTaskMemFree(uri);
    }
    if (!allowed) args->put_Cancel(TRUE);
    return S_OK;
}

static HRESULT on_new_window_requested(ICoreWebView2 *, ICoreWebView2NewWindowRequestedEventArgs *args)
{
    if (args) args->put_Handled(TRUE);
    return S_OK;
}

static HRESULT on_controller_created(HRESULT result, ICoreWebView2Controller *controller)
{
    if (FAILED(result) || !controller) { ui_logf("controller creation FAILED hr=0x%08lx", (unsigned long)result); return result; }
    g_controller = controller; g_controller->AddRef();
    {
        ComPtr<ICoreWebView2Controller4> controller4;
        if (SUCCEEDED(g_controller->QueryInterface(__uuidof(ICoreWebView2Controller4),
                                                   reinterpret_cast<void **>(controller4.GetAddressOf()))) &&
            controller4) {
            controller4->put_AllowExternalDrop(FALSE);
        }
    }
    g_controller->get_CoreWebView2(&g_webview);
    if (!g_webview) { ui_log("get_CoreWebView2 null"); return E_FAIL; }
    g_webview17.Reset();
    g_webview->QueryInterface(__uuidof(ICoreWebView2_17), reinterpret_cast<void **>(g_webview17.GetAddressOf()));
    {
        ICoreWebView2Settings *settings = nullptr;
        if (SUCCEEDED(g_webview->get_Settings(&settings)) && settings) {
            settings->put_AreDefaultContextMenusEnabled(FALSE);
            settings->put_AreDevToolsEnabled(g_devtools_enabled);
            settings->Release();
        }
    }
    RECT rc; GetClientRect(g_hwnd, &rc); g_controller->put_Bounds(rc);
    EventRegistrationToken tok;
    g_webview->add_NavigationStarting(
        Callback<ICoreWebView2NavigationStartingEventHandler>(on_navigation_starting).Get(), &tok);
    g_webview->add_NewWindowRequested(
        Callback<ICoreWebView2NewWindowRequestedEventHandler>(on_new_window_requested).Get(), &tok);
    g_webview->add_WebMessageReceived(Callback<ICoreWebView2WebMessageReceivedEventHandler>(on_message).Get(), &tok);
    g_webview->add_NavigationCompleted(Callback<ICoreWebView2NavigationCompletedEventHandler>(on_nav_completed).Get(), &tok);
    g_webview->AddWebResourceRequestedFilter(kEmbeddedPageUrl, COREWEBVIEW2_WEB_RESOURCE_CONTEXT_DOCUMENT);
    g_webview->add_WebResourceRequested(
        Callback<ICoreWebView2WebResourceRequestedEventHandler>(on_web_resource_requested).Get(), &tok);
    HRESULT navigate = g_webview->Navigate(kEmbeddedPageUrl);
    g_controller->put_IsVisible(TRUE);
    if (FAILED(navigate)) {
        ui_logf("Navigate FAILED hr=0x%08lx", (unsigned long)navigate);
        return navigate;
    }
    ui_logp("controller ready: navigated to embedded HTML (%zu bytes)", g_html_utf8.size());
    return S_OK;
}

static HRESULT on_environment_created(HRESULT result, ICoreWebView2Environment *env)
{
    if (FAILED(result) || !env) { ui_logf("environment creation FAILED hr=0x%08lx", (unsigned long)result); return result; }
    g_webview_environment = env;
    g_webview_environment12.Reset();
    env->QueryInterface(__uuidof(ICoreWebView2Environment12), reinterpret_cast<void **>(g_webview_environment12.GetAddressOf()));
    return env->CreateCoreWebView2Controller(g_hwnd, Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(on_controller_created).Get());
}

#ifdef SH_DIAG
static int ui_devtools_port(const wchar_t *local)
{
    if (!local || !*local) return 0;
    std::wstring path = std::wstring(local) + L"\\devtools-port";
    std::ifstream file(path.c_str(), std::ios::binary);
    return sh_webview_profile::diagnostic_port(file);
}
#endif

static void ui_start_webview()
{
    std::wstring local = ui_local_snapmap_dir();
    if (local.empty()) { ui_log("The Snapmap+ profile could not be opened"); return; }
    std::wstring udf = sh_webview_profile::path(local);
    ComPtr<ICoreWebView2EnvironmentOptions> options;
    std::wstring browser_args =
        L"--disable-renderer-backgrounding "
        L"--disable-background-timer-throttling "
        L"--disable-backgrounding-occluded-windows "
        L"--disable-features=CalculateNativeWinOcclusion,IntensiveWakeUpThrottling";
#ifdef SH_DIAG
    int devtools_port = ui_devtools_port(local.c_str());
    g_devtools_enabled = devtools_port != 0;
    if (devtools_port) {
        wchar_t port_arg[64];
        _snwprintf_s(port_arg, _countof(port_arg), _TRUNCATE, L" --remote-debugging-port=%d", devtools_port);
        browser_args += port_arg;
        ui_logf("devtools: remote debugging on 127.0.0.1:%d (diagnostic build, devtools-port file)", devtools_port);
    }
#endif
    {
        auto opts = Make<CoreWebView2EnvironmentOptions>();
        if (opts && SUCCEEDED(opts->put_AdditionalBrowserArguments(browser_args.c_str()))) {
            options = opts;
        }
    }
    HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(nullptr, udf.c_str(), options.Get(),
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(on_environment_created).Get());
    if (FAILED(hr)) ui_logf("Create env FAILED hr=0x%08lx", (unsigned long)hr);
}

static void ui_pump_until(ULONGLONG deadline)
{
    MSG msg;
    for (;;) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        ULONGLONG now = GetTickCount64();
        if (now >= deadline) break;
        DWORD wait_ms = (DWORD)(deadline - now);
        if (wait_ms > 33) wait_ms = 33;
        HANDLE events[2];
        DWORD count = 0;
        if (g_asset_completion) events[count++] = g_asset_completion;
        if (g_preview_completion) events[count++] = g_preview_completion;
        DWORD wr = MsgWaitForMultipleObjects(count, events, FALSE, wait_ms, QS_ALLINPUT);
        if (wr == WAIT_TIMEOUT || wr == WAIT_FAILED) break;
        if (wr - WAIT_OBJECT_0 < count) {
            if (events[wr - WAIT_OBJECT_0] == g_asset_completion) ui_deliver_assets();
            else ui_deliver_preview();
        }
    }
}

/* ---- UI request drain and polling loop (~30 Hz) ------------------------------------------------ */

static void ui_think_loop()
{
    bool was_visible = false;
    unsigned frame = 0;
    for (;;) {
        frame++;
        if (g_pair_mismatch) {
            bool ready = g_webview_ready;
            if (ready != was_visible) { ShowWindow(g_hwnd, ready ? SW_SHOW : SW_HIDE); was_visible = ready; }
            ui_pump_until(GetTickCount64() + 33);
            continue;
        }

        /* Drain every queued deferred command in arrival order without colliding payloads. */
        std::deque<UiPendingCommand> batch;
        g_cmd_queue.drain(batch);
        bool wrote_cam = false;
        for (const UiPendingCommand &cmd : batch) {
            switch (cmd.kind) {
            case UiCmdKind::SaveEntity: {
                UiMainEdits edits = {};
                edits.cmd = &cmd;
                edits.save_result = -2;
                if (!ui_on_main(ui_main_edits, &edits, UI_MAIN_WAIT_MS))
                    ui_log("engine edits: the game did not take them within the wait; dropped");
                wchar_t m[80];
                _snwprintf_s(m, _countof(m), _TRUNCATE, L"{\"kind\":\"saveResult\",\"result\":%d}", edits.save_result);
                ui_post_json(m);
                ui_send_list("save");
                if (edits.save_result == 1 && cmd.eid >= 0) ui_send_state(cmd.eid, false);
                break;
            }
            case UiCmdKind::DeleteEntities: {
                UiMainEdits edits = {};
                edits.cmd = &cmd;
                edits.delete_status = UI_DELETE_NOT_RUN;
                if (!ui_on_main(ui_main_edits, &edits, UI_MAIN_WAIT_MS))
                    ui_log("engine edits: the game did not take them within the wait; dropped");
                ui_post_delete_result(edits.delete_status, edits.delete_result);
                ui_send_list("delete");
                break;
            }
            case UiCmdKind::SelectInEditor: {
                UiMainEdits edits = {};
                edits.cmd = &cmd;
                if (!ui_on_main(ui_main_edits, &edits, UI_MAIN_WAIT_MS))
                    ui_log("engine edits: the game did not take them within the wait; dropped");
                if (cmd.eids.size() == 1) g_displayed_eid = cmd.eids[0];
                if (edits.select_refused)
                    ui_post_json(edits.select_refused == 2 ? L"{\"kind\":\"selectRefused\",\"reason\":\"native\"}"
                                                           : L"{\"kind\":\"selectRefused\",\"reason\":\"hold\"}");
                break;
            }
            case UiCmdKind::Deselect: {
                UiMainEdits edits = {};
                edits.cmd = &cmd;
                if (!ui_on_main(ui_main_edits, &edits, UI_MAIN_WAIT_MS))
                    ui_log("engine edits: the game did not take them within the wait; dropped");
                g_last_sel_sig = 0;
                break;
            }
            case UiCmdKind::SetDisplayNames: {
                UiMainEdits edits = {};
                edits.cmd = &cmd;
                edits.set_names_applied = 0;
                edits.set_names_failed = (int)cmd.eids.size();
                if (!ui_on_main(ui_main_edits, &edits, UI_MAIN_WAIT_MS))
                    ui_log("engine edits: the game did not take them within the wait; dropped");
                wchar_t m[128];
                _snwprintf_s(m, _countof(m), _TRUNCATE, L"{\"kind\":\"setDisplayNamesResult\",\"applied\":%d,\"failed\":%d}",
                             edits.set_names_applied, edits.set_names_failed);
                ui_post_json(m);
                ui_logp("set-display-names: applied=%d failed=%d", edits.set_names_applied, edits.set_names_failed);
                g_last_list_sig = 0;
                ui_send_list("set-names");
                if (g_displayed_eid >= 0) {
                    for (int eid : cmd.eids) {
                        if (eid == g_displayed_eid) {
                            ui_send_state(g_displayed_eid, true);
                            break;
                        }
                    }
                }
                break;
            }
            case UiCmdKind::CamSet: {
                if (cmd.has_cam_x) g_cam_xyz[0] = cmd.cam_xyz[0];
                if (cmd.has_cam_y) g_cam_xyz[1] = cmd.cam_xyz[1];
                if (cmd.has_cam_z) g_cam_xyz[2] = cmd.cam_xyz[2];
                UiMainEdits edits = {};
                edits.cmd = &cmd;
                if (!ui_on_main(ui_main_edits, &edits, UI_MAIN_WAIT_MS))
                    ui_log("engine edits: the game did not take them within the wait; dropped");
                wrote_cam = true;
                break;
            }
            case UiCmdKind::CreatePrefab:        ui_exec_create_prefab(cmd.name); break;
            case UiCmdKind::CreateModulePrefab:  ui_exec_create_module_prefab(cmd.name); break;
            case UiCmdKind::DeletePrefab:        ui_exec_delete_prefab(cmd.name, cmd.folder); break;
            case UiCmdKind::DeletePrefabs:       ui_exec_delete_prefabs(cmd.names, cmd.folders); break;
            case UiCmdKind::RenamePrefab:        ui_exec_rename_prefab(cmd.old_name, cmd.new_name, cmd.folder); break;
            case UiCmdKind::LoadPrefab:          ui_exec_load_prefab(cmd.name, cmd.folder, cmd.context, 0); break;
            case UiCmdKind::CreateFolder:        ui_exec_create_folder(cmd.name); break;
            case UiCmdKind::RenameFolder:        ui_exec_rename_folder(cmd.old_name, cmd.new_name); break;
            case UiCmdKind::DeleteFolder:        ui_exec_delete_folder(cmd.name); break;
            case UiCmdKind::MovePrefab:          ui_exec_move_prefab(cmd.name, cmd.folder, cmd.target_folder); break;
            case UiCmdKind::MovePrefabs:         ui_exec_move_prefabs(cmd.names, cmd.folders, cmd.target_folder); break;
            case UiCmdKind::NewEntity:           ui_exec_new_entity(cmd.json, cmd.label, !cmd.name.empty(), cmd.context); break;
            case UiCmdKind::PlaceModuleAsset:    ui_exec_place_module_asset(cmd.name, cmd.label, cmd.context, cmd.decl); break;
            case UiCmdKind::SoundSession:        ui_exec_sound_session(cmd.context); break;
            case UiCmdKind::SoundPreviewParams:  ui_exec_sound_params(cmd.has_volume, cmd.volume, cmd.has_speed, cmd.speed); break;
            case UiCmdKind::SoundPreview:        ui_exec_sound_preview(cmd.name, cmd.context, cmd.has_volume, cmd.volume, cmd.has_speed, cmd.speed); break;
            case UiCmdKind::OpenTimeline:        ui_exec_open_timeline(cmd.eid); break;
            case UiCmdKind::ResolveEntityInherit: ui_exec_resolve_entity(cmd.eid); break;
            case UiCmdKind::SaveTimeline:        ui_exec_save_timeline(cmd.eid, cmd.json); break;
            }
        }
        if (g_cam_lock && !wrote_cam) {
            UiMainEdits cam_edits = {};
            cam_edits.cam_only = true;
            ui_on_main(ui_main_edits, &cam_edits, UI_MAIN_CAM_WAIT_MS);
        }

        /* Background workers and asynchronous placement/folder polls. */
        ui_poll_pick();
        ui_mods_poll();
        ui_poll_export();
        ui_watch_tick();
        ui_poll_module_place();
        ui_poll_place_outcome();
        ui_poll_new_entity_outcome();
        ui_poll_prefab_mods();
        ui_poll_reports_and_crashes(frame);

        if (g_webview_ready) {
            bool ready = ui_editor_ready() != 0;
            if (ready && !was_visible) {
                ui_logp("perf lifecycle: editor-visible frame=%u", frame);
                ShowWindow(g_hwnd, SW_SHOW); UpdateWindow(g_hwnd);
                ui_send_list("editor-visible");
                ui_post_json(L"{\"kind\":\"editorReopened\"}");
                was_visible = true;
            } else if (!ready && was_visible) {
                ui_perf_flush_collect("editor-hidden");
                ui_log("perf lifecycle: editor-hidden");
                ui_post_json(L"{\"kind\":\"editorHidden\"}");
                ui_post_json(L"{\"kind\":\"editorMode\",\"entityMode\":0,\"blueprint\":0,\"modules\":0,\"mapOpen\":0}");
                ui_reset_editor_mode_cache();
                ShowWindow(g_hwnd, SW_HIDE); was_visible = false;
            }

            /* Sample camera coordinates at UI cadence; change gating avoids idle messages. */
            if (was_visible && !g_cam_lock) ui_cam_read_send();

            /* Periodic auto tasks (~ every 10 frames = ~330 ms): list change poll, editor-selection sync,
             * displayed-state change poll. All emit only on an actual change. */
            if (was_visible && (frame % 10 == 0)) {
                unsigned long long poll_started = ui_perf_now_us(), collect_us = 0;
                int n = ui_collect_timed(nullptr, "poll", &collect_us);
                uint64_t sig = ui_list_sig(n);
                if (sig != g_last_list_sig) {
                    ui_rescan_timelines_timed(n, "entity-change");
                    g_last_list_sig = sig;
                    ui_emit_list(n, ready, "entity-change");
                }

                unsigned long long selection_started = ui_perf_now_us();
                std::vector<int> selids;
                int sn = ui_get_selection(selids);
                if (sn != g_last_selcount) {
                    g_last_selcount = sn;
                    wchar_t m[64]; _snwprintf_s(m, _countof(m), _TRUNCATE, L"{\"kind\":\"selCount\",\"count\":%d}", sn);
                    ui_post_json(m);
                }
                sh_prefab_watch watch;
                ui_prefab_watch(&watch);
                ui_post_editor_mode(false, watch);
                ui_budget_poll();
                ui_send_budget_usage(watch, false);
                if (g_sync_on) {
                    std::sort(selids.begin(), selids.end());
                    uint64_t ssig = 1469598103934665603ull;
                    for (int a = 0; a < sn; a++) ssig = hint(ssig, selids[a]);
                    ssig ^= (uint64_t)sn;
                    if (ssig != g_last_sel_sig) {
                        g_last_sel_sig = ssig;
                        std::wstring m = L"{\"kind\":\"editorSelect\",\"eids\":[";
                        for (int a = 0; a < sn; a++) { if (a) m += L","; m += std::to_wstring(selids[a]); }
                        m += L"]}";
                        ui_post_json(m.c_str());
                        if (sn == 1) g_displayed_eid = selids[0];
                    }
                }
                unsigned long long selection_finished = ui_perf_now_us();
                bool state_called = g_displayed_eid >= 0;
                unsigned long long state_started = selection_finished;
                if (state_called) ui_send_state(g_displayed_eid, true);
                unsigned long long state_finished = ui_perf_now_us();
                unsigned long long poll_finished = ui_perf_now_us();
                ui_perf_note_poll(poll_finished >= poll_started ? poll_finished - poll_started : 0,
                                   collect_us,
                                   selection_finished >= selection_started ? selection_finished - selection_started : 0,
                                   state_finished >= state_started ? state_finished - state_started : 0,
                                   state_called, n, sn);
            }
        }

        if (g_webview_ready) ui_send_prefab_mesh_completion();

        ui_pump_until(GetTickCount64() + 33);
    }
}

extern "C" __declspec(dllexport) DWORD WINAPI sh_ui_init(LPVOID param_1)
{
    sh_ui_argblock *args = reinterpret_cast<sh_ui_argblock *>(param_1);
    g_iface = args ? args->iface : nullptr;
    std::string backend_version = args ? sh_game_identity::backend_version(args->argc, args->argv) : std::string();
    g_pair_mismatch = g_iface && (sh_iface_vtbl_bytes(g_iface) != sizeof(sh_iface_vtbl) ||
                                  backend_version != g_version);
    g_game = args ? sh_game_identity::from_argv(args->argc, args->argv) : std::string();

    ui_log("=== sh_ui_init: the Snapmap+ window is starting ===");
    ui_log(g_iface ? "interface handed over: yes" : "interface handed over: NO (null)");
    if (g_pair_mismatch) {
        ui_logp("install mismatch: the backend is %s with a %u-byte interface, this window "
                "%s with %u; showing the reinstall notice only", backend_version.empty() ? "(unnamed)" : backend_version.c_str(),
                (unsigned)sh_iface_vtbl_bytes(g_iface), g_version.c_str(), (unsigned)sizeof(sh_iface_vtbl));
    }
    ui_logp("window version: %s", g_version.c_str());
    ui_logp("game: %s", g_game.empty() ? "not attached" : g_game.c_str());

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    int n = MultiByteToWideChar(CP_UTF8, 0, kMockupHtml, -1, nullptr, 0);
    g_html.resize(n > 0 ? n - 1 : 0);
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, kMockupHtml, -1, &g_html[0], n);
    {
        std::string theme_json;
        int got = ui_config_get_json("theme", theme_json, &g_config_status_flags);
        const char *seed_value = got >= 0 ? theme_json.c_str() : "\"light\"";
        if (got < 0)
            ui_log("config: theme unavailable; using light for this session");
        if (!sh_theme_seed_html(g_html, seed_value))
            ui_log("config: embedded HTML theme marker missing or duplicated");
    }
    g_html_utf8 = sh_webview_json::to_utf8(g_html);
    g_html.clear();
    g_html.shrink_to_fit();

    ui_create_window();
    ui_start_webview();
    ui_think_loop();
    return 0;
}
