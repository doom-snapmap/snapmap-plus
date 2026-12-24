/* The engine's command lists: room reserved off the main thread, and the
 * backfill that never grows a list (cmd_lists.h says why). */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <string.h>
#include "cmd_lists.h"

#define COUNT_SANITY 100000u
#define GROW_ROUNDS  40          /* doubling from 1 passes any sane count long before this */

static int list_read(const uint8_t *list, void ***array, uint32_t *count, uint32_t *cap)
{
    __try {
        *array = *(void ***)list;
        *count = *(const uint32_t *)(list + 8);
        *cap   = *(const uint32_t *)(list + 12);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    return *count <= COUNT_SANITY && *cap <= COUNT_SANITY * 4u && *count <= *cap;
}

int sh_cmd_lists_room(const uint8_t *cmdsys, uint32_t extra)
{
    void **fa, **da;
    uint32_t fn, fc, dn, dc;
    if (!cmdsys) return 0;
    if (!list_read(cmdsys + SH_CMD_FULL_OFF, &fa, &fn, &fc)) return 0;
    if (!list_read(cmdsys + SH_CMD_DEV_OFF, &da, &dn, &dc)) return 0;
    /* The developer list ends up holding every command of the full list. */
    return fn + extra <= fc && fn + extra <= dc;
}

typedef struct reserve_job {
    uint8_t *cmdsys;
    sh_idlist_grow_fn grow;
    uint32_t extra;
} reserve_job;

static void grow_until(uint8_t *list, sh_idlist_grow_fn grow, uint32_t want)
{
    int round;
    for (round = 0; round < GROW_ROUNDS; round++) {
        void **a;
        uint32_t n, cap, before;
        if (!list_read(list, &a, &n, &cap) || cap >= want) return;
        before = cap;
        __try { grow(list); } __except (EXCEPTION_EXECUTE_HANDLER) { return; }
        if (!list_read(list, &a, &n, &cap) || cap <= before) return;
    }
}

static DWORD WINAPI reserve_thread(LPVOID arg)
{
    reserve_job *job = (reserve_job *)arg;
    void **a;
    uint32_t n, cap;
    if (!list_read(job->cmdsys + SH_CMD_FULL_OFF, &a, &n, &cap)) return 0;
    grow_until(job->cmdsys + SH_CMD_FULL_OFF, job->grow, n + job->extra);
    if (!list_read(job->cmdsys + SH_CMD_FULL_OFF, &a, &n, &cap)) return 0;
    /* The developer list gets as much room as the full list, so it never needs to grow before it does. */
    grow_until(job->cmdsys + SH_CMD_DEV_OFF, job->grow, cap > n + job->extra ? cap : n + job->extra);
    return 0;
}

int sh_cmd_lists_reserve(uint8_t *cmdsys, sh_idlist_grow_fn grow, uint32_t extra)
{
    reserve_job job;
    HANDLE thread;
    if (!cmdsys) return 0;
    if (sh_cmd_lists_room(cmdsys, extra)) {
        void **fa, **da;
        uint32_t fn, fc, dn, dc;
        if (list_read(cmdsys + SH_CMD_FULL_OFF, &fa, &fn, &fc) &&
            list_read(cmdsys + SH_CMD_DEV_OFF, &da, &dn, &dc) && dc >= fc) return 1;
    }
    if (!grow) return sh_cmd_lists_room(cmdsys, extra);
    job.cmdsys = cmdsys;
    job.grow = grow;
    job.extra = extra;
    thread = CreateThread(NULL, 0, reserve_thread, &job, 0, NULL);
    if (!thread) return sh_cmd_lists_room(cmdsys, extra);
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    return sh_cmd_lists_room(cmdsys, extra);
}

static int in_list(void **array, uint32_t count, const void *cmd)
{
    uint32_t i;
    __try {
        for (i = 0; i < count; i++)
            if (array[i] == cmd) return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 1; }   /* unreadable: never append a duplicate */
    return 0;
}

/* A copied name survives removal/re-registration of the engine command.
 * Only previously restricted commands need a record. Never drop a refusal. */
static char restricted[4096][128];
static size_t restricted_count;
static int restrictions_incomplete;
static SRWLOCK restrictions_lock = SRWLOCK_INIT;

void sh_cmd_note_flags(const char *name, uint32_t flags)
{
    if (!name || !*name || (flags & 2u)) return;
    AcquireSRWLockExclusive(&restrictions_lock);
    for (size_t i = 0; i < restricted_count; ++i)
        if (!_stricmp(name, restricted[i])) goto done;
    if (restricted_count == sizeof restricted / sizeof restricted[0] || strlen(name) >= sizeof restricted[0])
        restrictions_incomplete = 1;
    else
        strcpy_s(restricted[restricted_count++], sizeof restricted[0], name);
done:
    ReleaseSRWLockExclusive(&restrictions_lock);
}

int sh_cmd_online_allowed(const uint8_t *cmdsys, const char *name, int argc, int product)
{
    static const char *const setters[] = {
        "toggle", "toggleCvar", "reset", "resetCvar", "cvar_restart", "cvarRestart",
        "add", "addToCvar", "addClamp", "addWrap", "cvarAdd", "cvarMultiply", "cvarRandom",
        "inc", "dec", "cycle", "vstr", "exec", "verifiedExec"
    };
    void **full;
    uint32_t n, cap;
    int denied;
    if (!name || !*name || argc <= 0 || !cmdsys) return 0;
    if (product) return !_stricmp(name, "sh_help") || !_stricmp(name, "sh_listres") ||
                         !_stricmp(name, "sh_spawninfo") || !_stricmp(name, "sh_entlist");
    if (!_strnicmp(name, "set", 3)) return 0;
    for (size_t i = 0; i < sizeof setters / sizeof setters[0]; ++i)
        if (!_stricmp(name, setters[i])) return 0;
    AcquireSRWLockShared(&restrictions_lock);
    denied = restrictions_incomplete;
    for (size_t i = 0; !denied && i < restricted_count; ++i)
        denied = !_stricmp(name, restricted[i]);
    ReleaseSRWLockShared(&restrictions_lock);
    if (denied) return 0;
    if (argc == 1) return 1;   /* CVar query */
    if (!list_read(cmdsys + SH_CMD_FULL_OFF, &full, &n, &cap) || !full) return 0;
    __try {
        for (uint32_t i = 0; i < n; ++i) {
            const void *const *row = (const void *const *)full[i];
            if (row && row[0] && !_stricmp((const char *)row[0], name)) return row[1] != NULL;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    return 0;
}

uint32_t sh_cmd_lists_unlock(uint8_t *cmdsys, uint32_t *left_out)
{
    void **full, **dev;
    uint32_t n, fcap, dn, dcap, i, left = 0;
    if (left_out) *left_out = 0;
    if (!cmdsys || !list_read(cmdsys + SH_CMD_FULL_OFF, &full, &n, &fcap) || !full || !n) return 0;
    for (i = 0; i < n; i++) {
        void *cmd = NULL;
        __try { cmd = full[i]; } __except (EXCEPTION_EXECUTE_HANDLER) { break; }
        if (!cmd) continue;
        __try {
            uint32_t *flags = (uint32_t *)((uint8_t *)cmd + SH_CMD_FLAGS_OFF);
            sh_cmd_note_flags(*(const char **)cmd, *flags);
            *flags |= SH_CMD_BOTH_FLAGS;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { continue; }
        if (!list_read(cmdsys + SH_CMD_DEV_OFF, &dev, &dn, &dcap) || !dev) { left++; continue; }
        if (in_list(dev, dn, cmd)) continue;
        if (dn >= dcap) { left++; continue; }
        __try {
            dev[dn] = cmd;
            *(uint32_t *)(cmdsys + SH_CMD_DEV_OFF + 8) = dn + 1;
        } __except (EXCEPTION_EXECUTE_HANDLER) { left++; }
    }
    if (left_out) *left_out = left;
    return n;
}
