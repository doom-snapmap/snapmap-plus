/* Feedback submission relay (WinHTTP worker) and pending crash-record scanner. */
#include "webview_state.h"

#include <lmcons.h>
#include <winhttp.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "crash_pending.h"
#include "host_image.h"
#include "report_scrub.h"

/* Network boundary: Send starts one HTTPS POST (user text, version, renderer, optional scrubbed log tails) to the
 * feedback relay in feedback/, which owns the service contract. A short-lived worker runs it so WinHTTP cannot
 * block the STA UI; the worker owns g_report_* while in flight and the loop posts its result to the page. */
static const wchar_t *kReportHost = L"snapmap-plus-feedback.doom-snapmap.workers.dev";
static const wchar_t *kReportPath = L"/report";
#define REPORT_PAYLOAD_CAP (64 * 1024)

static volatile bool g_report_inflight = false;   /* one submit at a time (the page disables Send too) */
static volatile bool g_report_done     = false;   /* worker thread -> think loop handoff */
static volatile int  g_report_ok       = 0;
static int           g_report_number   = 0;       /* filed issue number (0 = unknown) */
static char          g_report_mode[16] = "";      /* "created" | "appended" (dedup comment) */
static std::string   g_report_payload;            /* owned by the worker thread while in flight */

static const char *kCrashDir  = "snapmap-plus\\crash";   /* CWD = the game dir (ui_log's convention) */
static const char *kCrashGlob = "snapmap-plus\\crash\\pending-*.json";
#define CRASH_RECORD_READ_CAP  16384                      /* a record is ~2 KB; cap the read anyway */
#define CRASH_LOG_TAIL_KEEP    (15 * 1024)                /* per-log tail budget (3 logs ~= 45 KB) */
#define CRASH_RECORDS_KEEP     8                          /* newest records kept; the rest are pruned */

static bool        g_report_is_crash = false;   /* the in-flight relay POST came from the crash dialog */
static std::string g_crash_last_sent;           /* terminal pending-*.json already raised as the dialog */
static sh_crash_pending::inventory  g_crash_last_seen;
static sh_crash_pending::scan_clock g_crash_clock;

/* find `"key":<int>` in the relay's small JSON response (same targeted-scan approach as sh_webview_json::get_int,
 * narrow-string flavor -- no JSON library) */
static int rp_scan_int(const char *s, const char *key)
{
    const char *p = strstr(s, key);
    if (!p) return 0;
    p += strlen(key);
    while (*p == ' ' || *p == ':') p++;
    return atoi(p);
}

static DWORD WINAPI report_thread(LPVOID)
{
    int ok = 0, number = 0; char mode[16] = "";
    HINTERNET ses = nullptr, con = nullptr, req = nullptr;
    DWORD status = 0;
    do {
        ses = WinHttpOpen(L"SnapmapPlus", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                          WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!ses) break;
        WinHttpSetTimeouts(ses, 10000, 10000, 10000, 15000);
        con = WinHttpConnect(ses, kReportHost, INTERNET_DEFAULT_HTTPS_PORT, 0);
        if (!con) break;
        req = WinHttpOpenRequest(con, L"POST", kReportPath, nullptr, WINHTTP_NO_REFERER,
                                 WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
        if (!req) break;
        if (!WinHttpSendRequest(req, L"Content-Type: application/json\r\n", (DWORD)-1,
                                (LPVOID)g_report_payload.data(), (DWORD)g_report_payload.size(),
                                (DWORD)g_report_payload.size(), 0)) break;
        if (!WinHttpReceiveResponse(req, nullptr)) break;
        DWORD sl = sizeof status;
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &sl, WINHTTP_NO_HEADER_INDEX);
        char resp[4096]; DWORD got = 0, total = 0;
        while (total < sizeof resp - 1 &&
               WinHttpReadData(req, resp + total, (DWORD)(sizeof resp - 1 - total), &got) && got)
            total += got;
        resp[total] = 0;
        if (status == 200 && strstr(resp, "\"ok\":true")) {
            ok = 1;
            number = rp_scan_int(resp, "\"number\"");
            strcpy_s(mode, sizeof mode, strstr(resp, "\"mode\":\"appended\"") ? "appended" : "created");
        }
    } while (0);
    if (req) WinHttpCloseHandle(req);
    if (con) WinHttpCloseHandle(con);
    if (ses) WinHttpCloseHandle(ses);
    ui_logf(ok ? "report: sent ok (http %lu)" : "report: send FAILED (http %lu)", (unsigned long)status);
    g_report_ok = ok; g_report_number = number;
    strcpy_s(g_report_mode, sizeof g_report_mode, mode[0] ? mode : "created");
    g_report_done = true;   /* the think loop posts reportResult to the page */
    return 0;
}

/* Sort pending filenames newest-first without opening records on every poll. */
static int crash_scan(std::vector<std::string> &names)
{
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(kCrashGlob, &fd);
    names.clear();
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        names.push_back(fd.cFileName);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    std::sort(names.begin(), names.end(), sh_crash_pending::newest_first);

    /* Bound retained diagnostics even when notices need no dismissal or submission. */
    if ((int)names.size() > CRASH_RECORDS_KEEP) {
        for (size_t i = CRASH_RECORDS_KEEP; i < names.size(); i++)
            DeleteFileA((std::string(kCrashDir) + "\\" + names[i]).c_str());
        names.resize(CRASH_RECORDS_KEEP);
    }
    return (int)names.size();
}

/* classB/offthread records describe attempted recovery or declined redirection, not process death; other kinds,
 * and unknown or unreadable ones, prompt for a crash report. */
static bool crash_record_is_terminal(const std::string &rec)
{
    const char *p = strstr(rec.c_str(), "\"kind\"");
    if (!p) return true;
    p += 6;
    while (*p == ' ' || *p == ':') p++;
    if (*p != '"') return true;
    p++;
    return strncmp(p, "classB\"", 7) != 0 &&
           strncmp(p, "offthread\"", 10) != 0;
}

static std::string crash_read_record(const std::string &name)
{
    std::string path = std::string(kCrashDir) + "\\" + name, data;
    FILE *f = nullptr;
    if (fopen_s(&f, path.c_str(), "rb") != 0 || !f) return data;
    char buf[4096]; size_t r;
    while (data.size() < CRASH_RECORD_READ_CAP && (r = fread(buf, 1, sizeof buf, f)) > 0)
        data.append(buf, r);
    fclose(f);
    /* the record must be one bare JSON object -- it is spliced verbatim into a crashPending message. */
    if (data.empty() || data.front() != '{' || data.back() != '}') data.clear();
    return data;
}

static void crash_clear_pending()
{
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(kCrashGlob, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::string path = std::string(kCrashDir) + "\\" + fd.cFileName;
        DeleteFileA(path.c_str());
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

/* Read bounded log tails, then scrub account, profile-folder, and machine names
 * before attachment, in every encoding a log can carry them in (report_scrub.h).
 * This targets those identifiers, not arbitrary personal data. */
static std::string crash_collect_logs()
{
    static const char *files[] = { "shield_faults.log", "sh_backend.log", "snapmap-plus-ui.log" };
    static rs_forms names;
    memset(&names, 0, sizeof names);
    {
        wchar_t user[UNLEN + 1] = L"", comp[MAX_COMPUTERNAME_LENGTH + 1] = L"", prof[MAX_PATH] = L"", shortp[MAX_PATH] = L"";
        DWORD un = UNLEN + 1, cn = MAX_COMPUTERNAME_LENGTH + 1;
        if (GetUserNameW(user, &un)) rs_add_name(&names, user, "<user>");
        if (GetEnvironmentVariableW(L"USERPROFILE", prof, MAX_PATH)) {
            rs_add_path_leaf(&names, prof, "<user>");
            if (GetShortPathNameW(prof, shortp, MAX_PATH)) rs_add_path_leaf(&names, shortp, "<user>");
        }
        if (GetComputerNameW(comp, &cn)) rs_add_name(&names, comp, "<machine>");
    }
    std::string out;
    std::vector<char> raw(CRASH_LOG_TAIL_KEEP + 4096), scrub(4 * (CRASH_LOG_TAIL_KEEP + 4096));
    for (const char *fn : files) {
        std::string path = std::string("snapmap-plus\\logs\\") + fn;
        FILE *f = nullptr;
        if (fopen_s(&f, path.c_str(), "rb") != 0 || !f) continue;
        _fseeki64(f, 0, SEEK_END);
        long long size = _ftelli64(f);
        long long start = size > (long long)raw.size() ? size - (long long)raw.size() : 0;
        _fseeki64(f, start, SEEK_SET);
        size_t got = fread(raw.data(), 1, raw.size(), f);
        fclose(f);
        if (got == 0) continue;
        size_t off = rs_tail_offset(raw.data(), got, CRASH_LOG_TAIL_KEEP);
        std::string chunk(scrub.data(), rs_scrub_forms(scrub.data(), scrub.size(), raw.data() + off, got - off, &names));
        out += "==== ";
        out += fn;
        out += (start > 0) ? " (tail) ====\n" : " ====\n";
        out += chunk;
        if (out.empty() || out.back() != '\n') out += "\n";
        out += "\n";
    }
    return out;
}

void ui_handle_report_submit(const std::wstring &json)
{
    /* opaque transport: the page composed the full report JSON; this side only size-caps it
     * and ships it to the relay on a worker thread. */
    if (g_report_inflight) {
        ui_post_json(L"{\"kind\":\"reportResult\",\"ok\":false,\"isCrash\":false,\"reason\":\"busy\"}");
        return;
    }
    std::wstring payload;
    if (!sh_webview_json::get_string(json, L"payload", payload) || payload.empty()) {
        ui_post_json(L"{\"kind\":\"reportResult\",\"ok\":false,\"isCrash\":false}");
        return;
    }
    std::string p8 = sh_webview_json::to_utf8(payload);
    if (p8.size() <= REPORT_PAYLOAD_CAP) {
        g_report_payload.swap(p8);
        g_report_is_crash = false;
        g_report_inflight = true;
        HANDLE h = CreateThread(nullptr, 0, report_thread, nullptr, 0, nullptr);
        if (h) CloseHandle(h);
        else {
            g_report_inflight = false;
            ui_post_json(L"{\"kind\":\"reportResult\",\"ok\":false,\"isCrash\":false}");
        }
    } else ui_post_json(L"{\"kind\":\"reportResult\",\"ok\":false,\"isCrash\":false,\"reason\":\"tooLarge\"}");
}

void ui_handle_crash_submit(const std::wstring &json)
{
    /* Compose crash reports here to add optional local log tails, then use the
     * same worker and result message as ordinary feedback. */
    if (g_report_inflight) {
        ui_post_json(L"{\"kind\":\"reportResult\",\"ok\":false,\"isCrash\":true,\"reason\":\"busy\"}");
        return;
    }
    std::wstring title, bodyw, contact, hp, renderer, game;
    int attach = 0;
    sh_webview_json::get_string(json, L"title", title);
    sh_webview_json::get_string(json, L"body", bodyw);
    sh_webview_json::get_string(json, L"contact", contact);
    sh_webview_json::get_string(json, L"website", hp);
    /* Prefer the recorded renderer, since this session may differ from the one that faulted;
     * the live renderer is used only for records without the field. */
    sh_webview_json::get_string(json, L"renderer", renderer);
    /* Same for the game identity recorded at arm time. */
    sh_webview_json::get_string(json, L"game", game);
    sh_webview_json::get_int(json, L"attachLogs", &attach);
    if (title.empty() || bodyw.empty()) {
        ui_post_json(L"{\"kind\":\"reportResult\",\"ok\":false,\"isCrash\":true}");
        return;
    }
    std::string logs = attach ? crash_collect_logs() : std::string();
    std::string rend = renderer.empty() ? std::string(sh_host_renderer_name())
                                        : sh_webview_json::to_utf8(renderer);
    std::string p;
    p.reserve(logs.size() + 12288);
    p += "{\"category\":\"crash\",\"title\":\"";  p += sh_webview_json::escape_utf8(sh_webview_json::to_utf8(title));
    p += "\",\"body\":\"";                         p += sh_webview_json::escape_utf8(sh_webview_json::to_utf8(bodyw));
    p += "\",\"contact\":\"";                      p += sh_webview_json::escape_utf8(sh_webview_json::to_utf8(contact));
    p += "\",\"version\":\"";                      p += sh_webview_json::escape_utf8(g_version);
    p += "\",\"renderer\":\"";                     p += sh_webview_json::escape_utf8(rend);
    p += "\",\"game\":\"";                         p += sh_webview_json::escape_utf8(
        game.empty() ? g_game : sh_webview_json::to_utf8(game));
    p += "\",\"website\":\"";                      p += sh_webview_json::escape_utf8(sh_webview_json::to_utf8(hp));
    p += "\",\"logs\":\"";
    /* The logs give way first: their oldest lines go until the report fits the cap. */
    {
        size_t room = REPORT_PAYLOAD_CAP > p.size() + 2 ? REPORT_PAYLOAD_CAP - p.size() - 2 : 0;
        size_t cut = rs_fit_escaped_tail(logs.data(), logs.size(), room);
        if (cut) ui_logf("crash report: logs trimmed by %lu byte(s) to fit the report", (unsigned long)cut);
        p += sh_webview_json::escape_utf8(logs.substr(cut));
    }
    p += "\"}";
    if (p.size() <= REPORT_PAYLOAD_CAP) {
        g_report_payload.swap(p);
        g_report_is_crash = true;
        g_report_inflight = true;
        HANDLE h = CreateThread(nullptr, 0, report_thread, nullptr, 0, nullptr);
        if (h) CloseHandle(h);
        else {
            g_report_inflight = false; g_report_is_crash = false;
            ui_post_json(L"{\"kind\":\"reportResult\",\"ok\":false,\"isCrash\":true}");
        }
    } else ui_post_json(L"{\"kind\":\"reportResult\",\"ok\":false,\"isCrash\":true,\"reason\":\"tooLarge\"}");
}

void ui_handle_crash_dismiss()
{
    /* dismiss = handled: clear the pending records so the dialog never nags twice. The
     * full logs + any crash dump stay on disk untouched. */
    crash_clear_pending();
}

void ui_poll_reports_and_crashes(unsigned frame)
{
    if (g_report_done) {   /* feedback/crash POST finished on its worker thread -- relay the result */
        g_report_done = false;
        const bool is_crash = g_report_is_crash;
        std::wstring m = L"{\"kind\":\"reportResult\",\"ok\":"; m += g_report_ok ? L"true" : L"false";
        m += L",\"isCrash\":"; m += is_crash ? L"true" : L"false";
        m += L",\"mode\":\""; m += sh_webview_json::escape_wide(g_report_mode);
        m += L"\",\"number\":"; m += std::to_wstring(g_report_number); m += L"}";
        ui_post_json(m.c_str());
        if (is_crash) {
            /* a successfully-sent crash report is handled -- clear the pending records (same as
             * Dismiss); a failed send keeps them, so the dialog can retry / reappear next launch. */
            if (g_report_ok) { crash_clear_pending(); g_crash_last_sent.clear(); g_crash_last_seen.clear(); }
            g_report_is_crash = false;
        }
        g_report_inflight = false;
    }

    /* Reclassify changes anywhere in the retained inventory so a same-second arrival cannot hide a crash
     * prompt; nonterminal records show notices only after startup. */
    auto crash_scan_due = g_crash_clock.tick(g_webview_ready, frame);
    if (crash_scan_due != sh_crash_pending::scan::skip) {
        std::vector<std::string> names;
        int cnt = crash_scan(names);
        if (cnt == 0) {
            /* cleared (Dismiss, a sent report, or by hand): forget what was announced so new records count as new */
            g_crash_last_seen.clear();
            g_crash_last_sent.clear();
        } else if (g_crash_last_seen.changed(names)) {
            bool startup = crash_scan_due == sh_crash_pending::scan::startup;
            int terminal = 0, survived = 0;
            std::string termName, termRec;
            for (size_t i = 0; i < names.size(); i++) {
                std::string rec = crash_read_record(names[i]);
                if (rec.empty()) continue;   /* torn/unreadable -- skip it, never block the rest */
                if (crash_record_is_terminal(rec)) {
                    if (terminal == 0) { termName = names[i]; termRec = rec; }
                    terminal++;
                } else {
                    survived++;
                }
            }
            if (terminal > 0 && termName != g_crash_last_sent) {
                g_crash_last_sent = termName;
                std::string m = "{\"kind\":\"crashPending\",\"count\":" + std::to_string(terminal) +
                                ",\"record\":" + termRec + "}";
                int wl = MultiByteToWideChar(CP_UTF8, 0, m.c_str(), -1, nullptr, 0);
                if (wl > 0) {
                    std::wstring wm; wm.resize(wl - 1);
                    if (wl > 1) MultiByteToWideChar(CP_UTF8, 0, m.c_str(), -1, &wm[0], wl);
                    ui_post_json(wm.c_str());
                    ui_logp("crash: terminal record announced (terminal=%d, survived=%d)",
                                terminal, survived);
                }
            } else if (survived > 0 && terminal == 0 && !startup) {
                /* nonterminal record observed this session: notice only */
                std::wstring m = L"{\"kind\":\"faultRecovered\",\"count\":";
                m += std::to_wstring(survived); m += L"}";
                ui_post_json(m.c_str());
                ui_logf("crash: %lu recovered fault record(s) -- toast only, no dialog",
                         (unsigned long)survived);
            }
        }
    }
}
