/* Recover a failed editor load by driving the normal exit to the map browser: the main-thread Frame hook
 * opens StartMenu, requests exit, and waits for teardown. It also runs the damaged-save guard. */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "engine_layout.h"
#include "../backend/engine_globals.h" /* locate DOOM's data globals by signing the code that computes them */
#include "../backend/apply_engine.h"
#include "../backend/engine_dialog.h"
#include "../backend/patch.h"
#include "../backend/commands.h"
#include "../backend/strids.h"
#include "fault_record.h"
#include "crash_report.h"
#include "../backend/hook.h"
#include "../backend/process_heap_scope.h"
#include "recovery.h"
#include "shield_sigs.h"

#include "fault_shield.h"

const char SHIELD_RECOVERED_TEXT[] =
    "Snapmap+ caught a problem in the game and returned you to the menu. "
    "Unsaved changes to this map were lost.";

typedef void    (*setstate_t)(void *editor, int state);   /* idSnapEditorLocal::SetState (synchronous) */
typedef int64_t (*frame_t)(void *self);                   /* idCommonLocal::Frame */
static frame_t orig_frame = NULL;
typedef void (*clear_dialog_t)(void *shell, void *params);
static clear_dialog_t g_clear_dialog;

/* Resolved global addresses cached before the frame hook runs; an unresolved one disables its operations. */
static uint8_t *g_editor_at      = NULL;   /* the inline idSnapEditorLocal object */
static uint8_t *g_load_state_at  = NULL;   /* load_state -- 3 == RUNNING */
static uint8_t *g_last_err_at    = NULL;   /* the engine's last formatted Error/FatalError text */
static uint8_t *g_shell_slot_at  = NULL;   /* .data slot holding idMenuShellLocal* */
static uint8_t *g_suppr_a_at     = NULL;   /* throw-gate suppressor A */

/* Frame's first 15 bytes on both executables (five pushes and MOV EAX,0x11DC0, position-independent),
 * compared before the detour so a changed function is never patched. */
#define FRAME_STOLEN 15
static const uint8_t k_frame_prologue[FRAME_STOLEN] = {
    0x40, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0xB8, 0xC0, 0x1D, 0x01, 0x00
};

/* 1 when Frame's first FRAME_STOLEN bytes match; SEH-guarded, so unreadable counts as different. */
int recovery_frame_prologue_ok(const void *target)
{
    int intact = 0;
    if (!target) return 0;
    __try { intact = memcmp(target, k_frame_prologue, FRAME_STOLEN) == 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { intact = 0; }
    return intact;
}
#define RECOVER_BUDGET_FRAMES 600   /* ~10s @ 60fps backstop */

static volatile LONG g_armed = 0;
/* Odd while a hooked Frame call runs: incremented on entry and on return. */
static volatile LONG g_frame_seq = 0;
static volatile LONG g_redirect_seq = -1;

void recovery_note_redirect(void)
{
    LONG seq = InterlockedCompareExchange(&g_frame_seq, 0, 0);
    InterlockedExchange(&g_redirect_seq, (seq & 1) ? seq : -1);
}

int recovery_redirected_this_frame(void)
{
    LONG seq = InterlockedCompareExchange(&g_frame_seq, 0, 0);
    if (seq == 0) return -1;
    return ((seq & 1) && seq == InterlockedCompareExchange(&g_redirect_seq, 0, 0)) ? 1 : 0;
}
static int g_state  = 0;            /* 1 = recover, 2 = wait-exit */
static int g_frames = 0;
static sh_process_heap_api g_heap;
static int g_heap_bound  = 0;
static int g_heap_warned = 0;

/* Bind the process-heap API resolved during backend install so SetState never runs on the map heap. */
void sh_recovery_set_process_heap(const sh_process_heap_api *api)
{
    if (api && api->get && api->push && api->pop) {
        g_heap = *api;
        g_heap_bound = 1;
    } else {
        memset(&g_heap, 0, sizeof g_heap);
        g_heap_bound = 0;
    }
}

/* idSnapEditorLocal::IsActive() reads +0x9 (written by editor_set_active only after OnActivate succeeds). */
#ifndef ED_IS_ACTIVE
#define ED_IS_ACTIVE 0x09u
#endif

/* No resolved singleton means no editor operations. */
static uint8_t *editor(void) { return g_editor_at; }
static int ed_state(void)
{
    uint8_t *ed = editor();
    return ed ? *(volatile int32_t *)(ed + ED_STATE) : 0;
}

static int in_editor(void)
{
    uint8_t *ed = editor();
    if (!ed) return 0;
    return *(volatile uint8_t *)(ed + ED_IS_ACTIVE) != 0
        && *(void **)(ed + ED_MAP_PTR) != NULL
        && *(volatile int32_t *)(ed + ED_DEACT_REASON) == 0
        && *(volatile int32_t *)(ed + ED_STATE) != 0;
}

void recovery_map_cancelled(void)
{
    /* An inner parser may handle the error and continue loading. Only a completed
     * cancellation in the recorded frame can request a later editor exit. */
    if (recovery_redirected_this_frame() != 1) return;
    if (InterlockedExchange(&g_armed, 1) == 0) { g_state = 1; g_frames = 0; g_heap_warned = 0; }
}

/* Drive exit only with a live editor, RUNNING load state, and a menu screen, since StartMenu Begin
 * dereferences null once a play transition tears the screen down. Waits are bounded by
 * RECOVER_BUDGET_FRAMES, and the exit prompt is answered Yes because editor state is untrusted after a fault. */
static void recovery_tick(void)
{
    if (!g_armed) return;
    if (++g_frames > RECOVER_BUDGET_FRAMES) {
        shield_fault f = { "load", -1, "recovery timed out (no editor exit)", 0, 0 };
        shield_emit(&f);
        InterlockedExchange(&g_armed, 0);
        return;
    }
    uint8_t *ed = editor();
    setstate_t SetState = (setstate_t)g_eng.setstate;
    if (!ed || !SetState) {
        shield_fault f = { "load", -1,
            "recovery: the editor singleton or SetState is unresolved -- editor-exit drive declined", 0, 0 };
        shield_emit(&f);
        InterlockedExchange(&g_armed, 0);
        return;
    }

    switch (g_state) {
    case 1: /* open StartMenu (synchronous), then arm the EXIT (pending + GDM result = Yes) */
        if (!in_editor()) {
            /* Outside the editor, there is no editor-exit drive to run. */
            shield_fault f = { "load", -1,
                "recovery: no live editor context (play/boot transition) -- editor-exit drive not needed", 0, 0 };
            shield_emit(&f);
            InterlockedExchange(&g_armed, 0);
            break;
        }
        /* Wait if a play/boot load is active or its state is unknown. */
        if (!g_load_state_at || *(volatile int32_t *)g_load_state_at != 3)
            break;   /* a play/boot load is in flight (or unknowable) -- wait (budget-bounded) */
        {
            void *ms = *(void **)(ed + ED_MENU_SCREEN);
            if (ms == NULL)
                break;   /* the StartMenu Begin writes through this object -- wait until it exists */
            if (ed_state() != EDITOR_STATE_STARTMENU) {
                sh_process_heap_scope scope;
                int scoped = 0;
                if (g_heap_bound) {
                    if (!sh_process_heap_enter(&g_heap, &scope)) {
                        if (!g_heap_warned) {
                            shield_fault f = { "load", -1,
                                "recovery: process heap scope unavailable -- SetState deferred", 0, 0 };
                            shield_emit(&f);
                            g_heap_warned = 1;
                        }
                        break;
                    }
                    scoped = 1;
                }
                __try {
                    SetState(ed, EDITOR_STATE_STARTMENU);
                } __finally {
                    if (scoped && !sh_process_heap_leave(&scope)) {
                        shield_fault f = { "load", -1,
                            "recovery: process heap scope did not restore after SetState", 0, 0 };
                        shield_emit(&f);
                    }
                }
            }
            if (ed_state() == EDITOR_STATE_STARTMENU && *(volatile uint8_t *)(ed + ED_EXITING) == 0) {
                *(volatile int32_t *)(ed + ED_EXIT_PENDING) = 1;
                ms = *(void **)(ed + ED_MENU_SCREEN);   /* re-read: SetState can rebuild the screen */
                if (ms) {
                    void *gdm = *(void **)((uint8_t *)ms + MENUSCREEN_GDM);
                    if (gdm) *(volatile int32_t *)((uint8_t *)gdm + GDM_RESULT) = 0;
                }
                g_state = 2;
            }
        }
        break;
    case 2: /* the StartMenu Think calls ExitEditor in-frame; done once we're out of the editor */
        if (!in_editor()) {
            shield_fault f = { "load", -1, "recovered -> exited editor to browser", 0, 0 };
            shield_emit(&f);
            InterlockedExchange(&g_armed, 0);
        }
        break;
    }
}

/* Read the engine's last formatted error. Return 1 for a nonempty bounded
 * C string; unreadable or unavailable text returns 0. */
static int harvest_engine_msg(char *out, size_t n)
{
    if (!out || n == 0 || g_last_err_at == NULL) return 0;
    out[0] = '\0';
    __try {
        const char *p = (const char *)g_last_err_at;
        if (p[0] == '\0') return 0;
        lstrcpynA(out, p, (int)n);                  /* bounded copy; always NUL-terminates */
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = '\0';
        return 0;
    }
    return out[0] != '\0';
}

/* Public wrapper for the crash-record writer: same SEH-guarded read, callable from crash contexts. */
int shield_last_engine_msg(char *out, size_t n)
{
    return harvest_engine_msg(out, n);
}

/* Log engine error text. Called from the C++-throw path; reads are guarded
 * and logging is capped. */
static volatile LONG g_harvest_logged = 0;
void log_engine_error_text(void)
{
    char msgbuf[HARVEST_MSG_MAX];
    if (g_harvest_logged >= 16) return;
    if (harvest_engine_msg(msgbuf, sizeof msgbuf)) {
        InterlockedIncrement(&g_harvest_logged);
        shield_fault hf = { "load", -1, msgbuf, 0, 0 };
        shield_emit(&hf);
    }
}

/* Keep resolved throw suppressors clear so Error(6) can throw to Frame instead
 * of exiting. Read before writing; both are normally zero. */
static void keep_throw_gate_open(void)
{
    if (g_doom_base == NULL) return;
    __try {
        if (g_suppr_a_at && *(volatile int32_t *)g_suppr_a_at != 0)
            *(volatile int32_t *)g_suppr_a_at = 0;
        shield_clear_suppressor_b(g_doom_base);
    } __except (EXCEPTION_EXECUTE_HANDLER) { /* unreadable page -> skip */ }
}

/* The damaged-save guard. GDM 0x1D offers to delete a save the engine could not load; the guard dismisses
 * it through the shell's own ClearDialog (no button action runs) and says why the map did not open.
 * After a load Snapmap+ refused, the "damaged" notice (0x34) and the offer to replace the map with its
 * published version (0xB0) are dismissed the same way. */
/* A refusal covers the dialogs the same failed load raises within the next REFUSAL_FRAMES frames. */
#define REFUSAL_FRAMES 600
static volatile LONG g_refusal_frames;

void shield_note_refused_load(void)
{
    InterlockedExchange(&g_refusal_frames, REFUSAL_FRAMES);
}

static int is_guarded_gdm(int gdm, int refused)
{
    if (gdm == GDM_LOAD_DAMAGED_FILE) return 1;
    return refused && (gdm == GDM_CORRUPT_CONTINUE || gdm == GDM_SNAP_REVERT_TO_PREVIOUS);
}

const char SHIELD_DAMAGED_SAVE_TEXT[] =
    "This map could not be opened because DOOM could not read its save file; "
    "Snapmap+ did not let the game delete it.";

/* A sentence waits until the engine can show a dialog (the dismissed one has
 * left the queue and no widget is active). */
#define DAMAGED_NOTICE_WAIT_FRAMES 600
static char        g_tell_text[2048];
static const char *g_damaged_text;
static int         g_damaged_wait;
static int         g_damaged_ticket;

void shield_tell(const char *text)
{
    if (!text || !text[0]) return;
    strncpy_s(g_tell_text, sizeof g_tell_text, text, _TRUNCATE);
    g_damaged_text = g_tell_text;
    g_damaged_wait = DAMAGED_NOTICE_WAIT_FRAMES;
}

static void damaged_notice_tick(void)
{
    if (g_damaged_ticket) {
        if (sh_engine_dialog_poll(g_damaged_ticket) != SH_ENGINE_DIALOG_PENDING) {
            sh_engine_dialog_release(g_damaged_ticket);
            g_damaged_ticket = 0;
        }
        return;
    }
    if (!g_damaged_text) return;
    if (sh_engine_dialog_can_ask()) {
        g_damaged_ticket = sh_engine_dialog_ask(NOTICE_GDM_ID, NOTICE_BUTTONSET, g_damaged_text);
        if (g_damaged_ticket) { g_damaged_text = NULL; return; }
    }
    /* A sentence is never dropped: it waits for the queue, and the log says so once. */
    if (g_damaged_wait > 0 && --g_damaged_wait == 0) {
        shield_fault f = { "save", -1, "save-guard: the notice is waiting for the dialog queue", 0, 0 };
        shield_emit(&f);
    }
}

static void save_guard_tick(void)
{
    int refused = 0;
    if (InterlockedCompareExchange(&g_refusal_frames, 0, 0) > 0) {
        refused = 1;
        InterlockedDecrement(&g_refusal_frames);
    }
    /* An unresolved shell slot disables the guard. */
    if (g_doom_base == NULL || g_shell_slot_at == NULL || !g_clear_dialog) return;
    __try {
        uint8_t *S = *(uint8_t **)g_shell_slot_at;
        if (S == NULL) return;
        if (*(void **)(S + SHELL_SHELLMGR_OFF) == NULL) return;
        uint8_t *dlg = *(uint8_t **)(S + SHELL_DLGMGR_OFF);
        if (dlg == NULL) return;
        uint8_t *arr = *(uint8_t **)(dlg + DLGQ_ARR_OFF);
        if (arr == NULL) return;
        {
            int cnt = *(volatile int *)(dlg + DLGQ_COUNT_OFF);
            int i, offered_delete = 0;
            int pending_ids[4], pending_count = 0;
            if (cnt < 0 || cnt > 4) return;
            for (i = 0; i < cnt; i++) {
                uint8_t *d = arr + (size_t)i * DLG_DESC_STRIDE;
                int gdm;
                if (*(volatile uint8_t *)(d + DESC_CLEARFLAG_OFF) != 0) continue;   /* already cleared */
                gdm = *(volatile int *)(d + DESC_GDMID_OFF);
                if (is_guarded_gdm(gdm, refused)) pending_ids[pending_count++] = gdm;
            }
            /* Snapshot IDs before calling the engine; no descriptor pointer is
             * retained across native teardown or possible menu reentry. */
            for (i = 0; i < pending_count; i++) {
                uint32_t params[0x100 / sizeof(uint32_t)] = {0};
                const char *source = "snapmap-plus save guard";
                char msg[128];
                params[0] = (uint32_t)pending_ids[i];
                memcpy(&params[0x26], &source, sizeof source);
                params[0x28] = __LINE__;
                g_clear_dialog(S, params);
                if (pending_ids[i] == GDM_LOAD_DAMAGED_FILE) offered_delete = 1;
                _snprintf_s(msg, sizeof msg, _TRUNCATE, pending_ids[i] == GDM_LOAD_DAMAGED_FILE
                            ? "save-guard: dismissed the engine's delete offer (gdm=0x%x)"
                            : "save-guard: dismissed gdm=0x%x after a load Snapmap+ refused", pending_ids[i]);
                {
                    shield_fault f = { "save", -1, msg, 0, 0 };
                    shield_emit(&f);
                }
            }
            if (offered_delete && !g_damaged_ticket) shield_tell(SHIELD_DAMAGED_SAVE_TEXT);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { /* shell not mapped -> skip this frame */ }
}

static int64_t frame_detour(void *self)
{
    int64_t result;
    keep_throw_gate_open();      /* gate clear so engine Error(6)/downgraded-FatalError recovers */
    save_guard_tick();           /* dismiss the engine's offer to delete a damaged save */
    damaged_notice_tick();       /* then say why the map did not open */
    recovery_tick();             /* advance a pending editor-exit recovery */
    InterlockedIncrement(&g_frame_seq);
    __try { result = orig_frame(self); }
    __finally { InterlockedIncrement(&g_frame_seq); }
    if (!g_armed && g_load_state_at && *(volatile int32_t *)g_load_state_at == 3)
        crash_report_frame_returned();
    if (!InterlockedCompareExchange(&g_armed, 0, 0)) sh_apply_prefab_poll_play();
    (void)sh_strids_refresh_pending();  /* includes menus and Play after an off-thread index change */
    sh_commands_main_frame();    /* the first frame registers the console commands */
    sh_player_cheats_frame();    /* a cheat turned on survives the player's spawn */
    return result;
}

/* Change FatalError's level immediate (MOV ECX,7 at +0x27; the byte at +0x28) from 7 to 6, so its throw
 * takes the recoverable path that Frame's catch handles; code_patch checks the byte. Direct dispatcher
 * calls and failures outside Frame may still exit. */
#define FATALERROR_LEVEL_OFF 0x28
static sh_patch_handle g_fatal_patch;
static const uint8_t k_fatal_level_seven = 0x07, k_fatal_level_six = 0x06;

/* 1 when the level byte at FatalError +FATALERROR_LEVEL_OFF is the expected 7; SEH-guarded. */
int recovery_fatalerror_site_ok(const void *fatalerror)
{
    int ok = 0;
    if (!fatalerror) return 0;
    __try { ok = ((const uint8_t *)fatalerror)[FATALERROR_LEVEL_OFF] == k_fatal_level_seven; }
    __except (EXCEPTION_EXECUTE_HANDLER) { ok = 0; }
    return ok;
}

static void patch_fatalerror_downgrade(void)
{
    const uint8_t *seven = &k_fatal_level_seven, *six = &k_fatal_level_six;
    uint8_t *fe = (uint8_t *)g_eng.fatalerror7;
    sh_patch_status st;
    if (fe == NULL) {
        shield_fault f = { "sig", -1, "FatalError downgrade declined: the wrapper is unresolved", 0, 0 };
        shield_emit(&f);
        return;
    }
    if (g_fatal_patch.live) return;
    st = code_patch(fe + FATALERROR_LEVEL_OFF, seven, six, 1, &g_fatal_patch);
    {
        shield_fault f = { st == B2_PATCH_OK ? "action" : "sig", -1,
            st == B2_PATCH_OK ? "FatalError(7) downgraded to recoverable Error(6)"
                              : "FatalError downgrade declined: the level byte could not be patched", 0, 0 };
        shield_emit(&f);
    }
}

int recovery_install(void)
{
    if (orig_frame) {
        if (hook_is_installed((void *)orig_frame)) return 1;
        if (!hook_unpatch((void *)orig_frame)) return 0;
        orig_frame = NULL;
    }
    /* Cache globals before installing the frame hook. */
    g_clear_dialog = (clear_dialog_t)g_eng.clear_dialog;
    if (g_doom_base) {
        g_editor_at     = (uint8_t *)glb_resolve(g_doom_base, "editor_singleton", NULL);
        g_load_state_at = (uint8_t *)glb_resolve(g_doom_base, "load_state", NULL);
        g_last_err_at   = (uint8_t *)glb_resolve(g_doom_base, "last_error_msg", NULL);
        g_shell_slot_at = (uint8_t *)glb_resolve(g_doom_base, "shell_ptr_slot", NULL);
        g_suppr_a_at    = (uint8_t *)glb_resolve(g_doom_base, "throw_suppressor_a", NULL);
    }
    if (!g_clear_dialog) {
        shield_fault f = { "sig", -1, "save guard unavailable: ClearDialogWrapper is unresolved", 0, 0 };
        shield_emit(&f);
    }

    void *target = (void *)g_eng.frame;
    int intact = recovery_frame_prologue_ok(target);
    if (!intact) {
        shield_fault f = { "sig", -1, target
            ? "recovery not installed: idCommonLocal::Frame's first bytes are not the expected prologue"
            : "recovery not installed: idCommonLocal::Frame is unresolved", 0, 0 };
        shield_emit(&f);
        return 0;
    }
    orig_frame = (frame_t)hook_prepare(target, (void *)frame_detour, FRAME_STOLEN);
    if (orig_frame == NULL) return 0;
    if (hook_commit((void *)orig_frame) != B2_PATCH_OK) {
        if (hook_unpatch((void *)orig_frame)) orig_frame = NULL;
        return 0;
    }
    patch_fatalerror_downgrade();
    return 1;
}
