#include <stdint.h>
#include <string.h>
#include "cursor_pick.h"
#include "engine_globals.h"
#include "patch.h"

typedef void (*trace_fn)(unsigned char *cursor, void *world);
typedef void *(*render_world_fn)(void *common);

static void **g_common;
static trace_fn g_trace;
static sh_patch_handle g_eager_call;
static void *g_match_hook;

static unsigned char world_matches(unsigned char *cursor, const void *model)
{
    if (!model) return 0;
    /* Only a world-space movie asks for this match. The native trace clears the dirty bit. */
    if (cursor[0] && cursor[1] && *g_common) {
        void *common = *g_common;
        void **methods = *(void ***)common;
        void *world = ((render_world_fn)methods[0x280 / sizeof(void *)])(common);
        g_trace(cursor, world);
    }
    return *(void **)(cursor + 0x70) == model;
}

int sh_cursor_pick_install(const sig_result *results, size_t count, const uint8_t *base)
{
    static const uint8_t skip_call[5] = {0x90, 0x90, 0x90, 0x90, 0x90};
    const sig_result *call = sig_ok(results, count, "CursorWorldTraceCall");
    const sig_result *match = sig_ok(results, count, "CursorWorldMatch");
    const uint8_t *trace = sig_pointer(results, count, "CursorWorldTrace");
    uint8_t original[5];
    int32_t relative;
    if (g_eager_call.live) return 1;
    if (!call || !match || !trace) return 0;
    memcpy(original, (const void *)call->addr, sizeof original);
    memcpy(&relative, original + 1, sizeof relative);
    if (original[0] != 0xE8 || (uintptr_t)trace != call->addr + 5 + relative) return 0;
    g_common = (void **)glb_resolve(base, "validator_manager", NULL);
    if (!g_common) return 0;
    g_trace = (trace_fn)trace;
    g_match_hook = sh_prepare_detour_sig(match, world_matches, 16);
    if (!g_match_hook) return 0;
    if (sh_commit_detour(g_match_hook) == B2_PATCH_OK &&
        code_patch_sig(call, original, skip_call, sizeof skip_call, &g_eager_call) == B2_PATCH_OK) return 1;
    if (!g_eager_call.live && sh_uninstall_detour(g_match_hook)) g_match_hook = NULL;
    return 0;
}
