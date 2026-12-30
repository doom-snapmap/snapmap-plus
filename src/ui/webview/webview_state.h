/* Shared internal state and subsystem contracts for the WebView2 UI host. */
#pragma once

#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "snapmap_plus_iface.h"
#include "webview_json.h"
#include "webview_queue.h"

struct ICoreWebView2;

/* Engine reads and edits run on DOOM's main thread while the UI thread waits. */
#define UI_MAIN_WAIT_MS      1000   /* a user action; allows for a slow frame */
#define UI_MAIN_CAM_WAIT_MS   100   /* a held camera writes again next pass */

/* Core host state owned by snapmap_plus_ui_webview.cpp. */
extern sh_iface        *g_iface;
extern HWND             g_hwnd;
extern ICoreWebView2   *g_webview;
extern bool             g_webview_ready;
extern const std::string g_version;
extern std::string      g_game;
extern bool             g_pair_mismatch;

extern bool             g_sync_on;
extern int              g_displayed_eid;
extern uint64_t         g_last_list_sig;
extern uint64_t         g_last_state_sig;
extern uint64_t         g_last_sel_sig;

extern volatile bool    g_cam_lock;
extern float            g_cam_xyz[3];

extern UiCommandQueue   g_cmd_queue;

/* Core utilities (snapmap_plus_ui_webview.cpp). */
void ui_free_text(void *text);
std::string ui_take(char *text);
std::vector<std::string> ui_take_packed(char *text);

void ui_log(const char *msg);
void ui_logp(const char *fmt, ...);
void ui_logf(const char *fmt, unsigned long a);

bool ui_valid_name(const std::string &n);
void ui_strip_trailing_sep(std::string &s);
std::wstring ui_widen(const char *utf8);
std::wstring ui_wpath(const char *utf8);
std::wstring ui_local_snapmap_dir();
std::wstring ui_data_dir();
FILE *ui_open(const char *utf8_path, const wchar_t *mode);
bool ui_exists(const char *utf8_path);
bool ui_move(const char *from, const char *to);
const wchar_t *ui_fs_reason();

bool ui_on_main(sh_main_call_fn fn, void *ctx, int timeout_ms);
void ui_post_json(const wchar_t *json);
bool ui_post_shared(const void *bytes, size_t count, const std::wstring &metadata);
bool ui_explorer_folder(std::string &path, std::string &error);
std::string ui_base64_encode(const unsigned char *data, size_t len);
void ui_post_window_state(HWND hwnd);
int  ui_config_get_json(const std::string &key, std::string &value, unsigned int *out_flags);

int   ui_get_selection(std::vector<int> &ids);
int   ui_hovered_id_seh();
char *ui_serialize_selection_raw();
int   ui_apply_edit_seh(const sh_apply_item *it, int count, const char *op);
int   ui_apply_sync_seh(const sh_apply_item *it, int count, const char *op);
int   ui_is_entity_mode_seh();

void ui_send_list(const char *reason);
void ui_send_state(int id, bool autoflag);
void ui_send_entity_peek(int id);
void ui_send_map_decl_snapshot();

/* Command dispatch table (webview_commands.cpp). */
void ui_dispatch_command(const std::wstring &cmd, const std::wstring &json);

/* Prefabs, folders, module prefabs, budget and folder watcher (webview_prefabs.cpp). */
bool ui_prefab_dir(const std::string &folder, std::string &out);
bool ui_prefab_file_path(const std::string &folder, const std::string &name, std::string &out);
int  ui_prefab_watch(sh_prefab_watch *w, std::string *reason = nullptr);
/* One outstanding placement across the object, module, prefab and asset paths. UI thread only. */
bool ui_new_entity_pending();
void ui_cancel_asset_placement();
const char *ui_placement_blocked(sh_prefab_watch &watch);
int  ui_module_prefab_call(sh_module_prefab_call *call, std::string *out = nullptr);
void ui_send_prefabs();
void ui_send_prefab_detail(const std::string &name, const std::string &folder);
void ui_apply_save_prefab_meta(const std::string &name, const std::string &folder, const std::string &body);
void ui_post_editor_mode(bool force, const sh_prefab_watch &watch);
void ui_reset_editor_mode_cache();
void ui_send_budget_table();
void ui_send_budget_usage(const sh_prefab_watch &watch, bool requested);
void ui_budget_poll();
void ui_exec_create_prefab(const std::string &name);
void ui_exec_create_module_prefab(const std::string &name);
void ui_exec_delete_prefab(const std::string &name, const std::string &folder);
void ui_exec_delete_prefabs(const std::vector<std::string> &names, const std::vector<std::string> &folders);
void ui_exec_rename_prefab(const std::string &old_name, const std::string &new_name, const std::string &folder);
void ui_exec_load_prefab(const std::string &name, const std::string &folder, int context, int resume_seq);
void ui_exec_place_module_asset(const std::string &module_name, const std::string &label, int context, const std::string &revision);
void ui_exec_create_folder(const std::string &name);
void ui_exec_rename_folder(const std::string &old_name, const std::string &new_name);
void ui_exec_delete_folder(const std::string &name);
void ui_exec_move_prefab(const std::string &name, const std::string &from, const std::string &to);
void ui_exec_move_prefabs(const std::vector<std::string> &names, const std::vector<std::string> &from, const std::string &to);
void ui_poll_module_place();
void ui_poll_place_outcome();
void ui_poll_prefab_mods();
void ui_watch_tick();

/* File dialogs, rawmap I/O, navmesh status and asset export worker (webview_dialogs.cpp). */
void ui_send_navmesh_state();
void ui_send_rawmap_status(const wchar_t *note, const wchar_t *confirm_file = nullptr, bool error = false);
void ui_rawmap_configure(const char *load_path, const char *save_path, int arm, const wchar_t *ok_note);
void ui_begin_pick(int kind);
void ui_begin_export_prefab_pick(const std::wstring &name, const std::wstring &folder);
void ui_begin_workshop_images_pick(int max_count);
void ui_poll_pick();
void ui_begin_export(const std::wstring &json, bool folder);
void ui_poll_export();
bool ui_pick_mods(std::wstring &out);
bool ui_pick_key_file(bool save, std::wstring &out);

/* Mods tab worker, push polling and Explorer helpers (webview_mods.cpp). */
void ui_mods_set_watched(bool active);
bool ui_mods_begin(int action, bool pick, const std::string &arg);
void ui_mods_send_scripts(const std::string &salt);
void ui_mods_open_folder(const std::wstring &folder);
void ui_mods_open_file(const std::wstring &arg);
int  ui_mods_action_code(const std::wstring &name);
void ui_mods_post_result(const wchar_t *action, bool ok, const wchar_t *message, const wchar_t *data);
void ui_mods_poll();

/* Assets, Workbench, previews, audio preview and generated catalogs (webview_assets.cpp). */
void ui_deliver_preview();
extern HANDLE g_preview_completion, g_asset_completion;
void ui_request_preview(const char *name, int asset_kind);
void ui_cancel_preview();
void ui_send_asset_list(int kind);
void ui_asset_request(const std::wstring &json);
void ui_explorer_look(const std::wstring &json);
void ui_deliver_assets();
void ui_exec_sound_session(int on);
void ui_exec_sound_params(bool has_vol, float vol, bool has_spd, float spd);
void ui_exec_sound_preview(const std::string &name, int seq, bool has_vol, float vol, bool has_spd, float spd);
void ui_send_enum(int classes, const char *inherit);
void ui_send_arg_resclass(const char *resClass);
void ui_send_desc(const char *inherit, const char *classname);
void ui_send_events();
void ui_send_event_docs();
void ui_send_entity_assets();

/* Feedback relay and pending crash scanner (webview_reports.cpp). */
void ui_handle_report_submit(const std::wstring &json);
void ui_handle_crash_submit(const std::wstring &json);
void ui_handle_crash_dismiss();
void ui_poll_reports_and_crashes(unsigned frame);
