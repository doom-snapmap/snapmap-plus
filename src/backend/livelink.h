/* livelink.h -- local named-pipe EndFrame hot-reload server (\\.\pipe\snapmap-plus-livelink.<pid>).
 *
 * Accepts newline-delimited JSON requests from Doomforge or local authoring tools on a
 * non-blocking overlapped background pipe thread and drains reload batches strictly at the
 * main-thread EndFrame synchronization barrier (after JobsWaitAll, inside Process Heap 0),
 * preserving idResource + 0x28 lifetimes (never demoting staticResource == 4). */
#ifndef SH_LIVELINK_H
#define SH_LIVELINK_H

#include <stddef.h>
#include <stdint.h>
#include <wchar.h>
#include "signatures.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SH_LIVELINK_DOM_DECLS   (1u << 0)
#define SH_LIVELINK_DOM_VT      (1u << 1)
#define SH_LIVELINK_DOM_SOUND   (1u << 2)
#define SH_LIVELINK_DOM_SCRIPTS (1u << 3)
#define SH_LIVELINK_DOM_VIDEO   (1u << 4)
#define SH_LIVELINK_DOM_ALL     0x1Fu

typedef struct sh_livelink_request {
    char     mod_dir[1024];
    int      preserve_state;   /* 1 by default */
    unsigned domains;          /* SH_LIVELINK_DOM_* mask (SH_LIVELINK_DOM_ALL when omitted) */
} sh_livelink_request;

/* Custom EndFrame drain callback for deterministic offline unit tests.
 * Returns 1 on success, or 0 with a plain error message in err_out. */
typedef int (*sh_livelink_drain_fn)(const sh_livelink_request *req, void *ctx, char *err_out, size_t err_cap);

#ifndef SH_LIVELINK_PURE
/* Start \\.\pipe\snapmap-plus-livelink.<pid> for the live game process. Idempotent. */
int  sh_livelink_init(const sig_result *results, size_t count, const uint8_t *module_base);
#endif

/* Start the named-pipe server with an explicit pipe name, renderer tag ("vk" or "gl"),
 * wait timeout in milliseconds, and custom EndFrame drain callback (for offline tests). */
int  sh_livelink_start_custom(const wchar_t *pipe_name, const char *renderer, unsigned wait_ms,
                              sh_livelink_drain_fn drain_fn, void *drain_ctx);

/* Stop the background pipe thread and release its handles. Safe when not started. */
void sh_livelink_shutdown(void);

/* Drain a pending reload batch at the main-thread EndFrame barrier. Fast no-op when idle. */
void sh_livelink_end_frame(void);

/* Active pipe name (L"" when stopped) and running flag. */
const wchar_t *sh_livelink_pipe_name(void);
int            sh_livelink_running(void);

#ifdef __cplusplus
}
#endif

#endif /* SH_LIVELINK_H */
