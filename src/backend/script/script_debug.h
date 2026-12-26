/* script_debug.h -- Zero-overhead-when-detached Lua 5.4.9 Debug Adapter Protocol (DAP)
 * server over \\.\pipe\snapmap-plus-dap.<pid>, O(1) 8192-line breakpoint bitset,
 * watchdog clock compensation (R-010 5.1.3), and live 0x32 co-op wire telemetry.
 *
 * Strictly gated by sh_script_dev_locked(): refuses to arm breakpoints, attach,
 * evaluate watches, or pause whenever in client realm or any multi-peer session. */
#ifndef SH_SCRIPT_DEBUG_H
#define SH_SCRIPT_DEBUG_H

#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

#ifdef __cplusplus
extern "C" {
#endif

struct shs_mod;
struct lua_State;
struct lua_Debug;

#define SH_DAP_BITSET_LINES   8192
#define SH_DAP_BITSET_WORDS   (SH_DAP_BITSET_LINES / 64)

#define SH_DAP_STEP_NONE      0
#define SH_DAP_STEP_IN        1
#define SH_DAP_STEP_NEXT      2
#define SH_DAP_STEP_OUT       3
#define SH_DAP_STEP_PAUSE     4

typedef struct sh_dap_bp_spec {
    int         line;
    const char *condition; /* optional Lua expression; NULL or "" for unconditional */
} sh_dap_bp_spec;

/* Runtime-to-debugger callback seam (bound only when script_debug.c is initialized,
 * keeping standalone SH_SCRIPT_PURE unit tests link-free when they omit script_debug.c). */
typedef struct sh_script_debug_runtime_ops {
    void (*on_mod_open)(struct shs_mod *m);
    void (*on_mod_close)(struct shs_mod *m);
    void (*before_job)(struct shs_mod *m);
} sh_script_debug_runtime_ops;

/* Exported by script_runtime.c for script_debug.c. */
void shs_debug_bind_runtime(const sh_script_debug_runtime_ops *ops);
void shs_count_hook_step(struct lua_State *L, struct lua_Debug *ar);
void (*shs_default_hook(void))(struct lua_State *L, struct lua_Debug *ar);
void shs_for_each_mod(void (*fn)(struct shs_mod *m, void *ctx), void *ctx);

/* Initialize the debugger subsystem and bind its runtime callbacks (idempotent). */
void sh_script_debug_init(void);
/* Stop any active pipe listener, wake any paused VM, disarm all line hooks, and clear state. */
void sh_script_debug_shutdown(void);

/* Format the local named pipe path: "\\.\pipe\snapmap-plus-dap.<pid>". */
int  sh_script_debug_pipe_name(wchar_t *out, size_t cap);

/* Start (enable=1) or stop (enable=0) the local named-pipe DAP listener thread.
 * Refuses (returns 0) when enable != 0 and sh_script_dev_locked() != 0. */
int  sh_script_debug_listen(int enable);
int  sh_script_debug_is_listening(void);
int  sh_script_debug_is_attached(void);
int  sh_script_debug_is_paused(void);

/* Programmatic breakpoint configuration for `source_path` (e.g. "scripts\\main.lua" or "main.lua").
 * Pass count == 0 to clear breakpoints for `source_path`. Returns verified count, or -1 if locked. */
int  sh_script_debug_set_breakpoints(const char *source_path, const sh_dap_bp_spec *specs, int count);
void sh_script_debug_clear_all_breakpoints(void);
int  sh_script_debug_breakpoint_count(void);

/* Process one raw DAP JSON request string and return a malloc'd DAP JSON response (caller frees).
 * Out-of-band events (e.g. "initialized") are appended to *out_event_json when non-NULL. */
char *sh_script_debug_handle_dap_json(const char *req_json, size_t req_len, char **out_event_json);

/* Snapshot live 0x32 co-op wire backpressure, unacked bytes, batch coalescing, and replicated var
 * telemetry as a malloc'd JSON object string (caller frees). */
char *sh_script_debug_net_wire_stats_json(void);

/* Test & diagnostic introspection helpers. */
int  sh_script_debug_mod_hook_mask(const char *salt);
void sh_script_debug_test_simulate_pause_ms(unsigned extra_ms);
void sh_script_debug_get_stats(unsigned long *out_fast_skips,
                               unsigned long *out_getinfo_calls,
                               long long *out_last_compensated_ticks);

/* Console subcommand handler for 'sh_scripts debug [on|off|status|wire]'. */
typedef void (*sh_script_debug_line_fn)(void *context, const char *line);
void sh_script_debug_console(int argc, const char *const *argv,
                             sh_script_debug_line_fn line, void *context);

#ifdef __cplusplus
}
#endif

#endif /* SH_SCRIPT_DEBUG_H */
