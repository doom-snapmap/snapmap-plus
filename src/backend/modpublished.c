/* modpublished.c -- holds a published or local map load until the rows' content is fetched, then resumes it.
 * One hold at a time: BEGUN fetches the rows' units into the content cache under a progress line (stand-ins serve
 * what cannot be had), FETCHING builds the index on the worker, and the resume on a main tick re-checks every row and the owner, activates, and parses the retained text into a fresh map for the completion.
 * A refusal drops the hold with a notice and nothing launched; another load abandons it silently. A rawmap load has
 * no completion to skip and reopens the rawmap. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "modpublished.h"
#include "engine_dialog.h"
#include "modcache.h"
#include "modunit.h"     /* sh_unit_root_is_object: which of a row's roots the map places */
#include "modscope.h"
#include "plain_reason.h"
#include "modmanifest.h"
#include "modserve.h"
#include "modlobby.h"   /* the state codes a lobby joiner sends its host */
#include "../common/text.h"

/* The fetch is the content cache's (modcache.h sh_cache_prepare: a row's units into the cache, composed) and the
 * worker modnet.c's, one job at a time; both are adapted below, inside the engine section. */
#ifndef SH_MODPUBLISHED_PURE
#include "modnet.h"
#include "editor_toast.h"
#include "editor_frame.h"
#include "modpublish.h"
#endif

#define PUB_GDM_ID          0x29u   /* GDM_CONFIRM_VIDEO_CHANGES: a Yes/No body of our own text */
#define PUB_BUTTONS_YES_NO  6u
#define PUB_BUTTONS_ACCEPT  0u
#define PUB_NOTICE_JOIN_CAP 250     /* bytes: what one notice may hold when two are joined */
#define PUB_RAISE_TICKS     600     /* about ten seconds at 60 Hz */
#define PUB_WORKER_TICKS    600     /* wait for an active foreground worker job to finish (~10 s at 60 Hz) */
#define PUB_PROGRESS_MS     2000ull
#define PUB_TEXT_CAP        SH_DIALOG_TEXT_CAP

enum { PUB_DIALOG_PENDING = 0, PUB_DIALOG_ACCEPTED = 1 };
enum { HOLD_IDLE = 0, HOLD_BEGUN, HOLD_FETCHING };

static sh_modpub_ops g_ops;
static int g_ops_set;

/* ------------------------------------------------------------ logging */

static void pub_log(const char *line)
{
    if (g_ops.log) g_ops.log(g_ops.context, line);
}

static void pub_logf(const char *fmt, ...)
{
    char *line;
    va_list ap;
    va_start(ap, fmt);
    line = sh_vtextf(fmt, ap);
    va_end(ap);
    pub_log(line ? line : "MODS: (out of memory)");
    free(line);
}

/* The text, or "" for none. */
static const char *pub_s(const char *text) { return text ? text : ""; }

static void pub_print(const char *line);
static void pub_notice(const char *text);

static int pub_on_main(void)
{
    return g_ops_set && g_ops.on_main && g_ops.on_main(g_ops.context);
}

/* ------------------------------------------------------------ classification */

static const void *g_read_offline_return, *g_read_online_return;

int sh_modpublished_classify(const void *return_address)
{
    if (!return_address) return SH_MODPUB_PARSE_OTHER;
    if (g_read_offline_return && return_address == g_read_offline_return) return SH_MODPUB_PARSE_PUBLISHED_OFFLINE;
    if (g_read_online_return && return_address == g_read_online_return) return SH_MODPUB_PARSE_PUBLISHED_ONLINE;
    return SH_MODPUB_PARSE_OTHER;
}

/* ------------------------------------------------------------ the parse record */

typedef struct pub_record {
    int valid;
    int kind, parsed;
    void *map;
    sh_modmanifest_list rows;
    size_t missing;
    char *text;               /* only when missing > 0 */
    size_t length;
    unsigned long sequence;
    unsigned long frame;      /* g_frame at creation: a gate uses only a record of its own frame */
    int repeat;               /* the held map parsed again: this launch is held with the running hold */
} pub_record;

static pub_record g_record;
/* Advanced by the main-thread tick after every native frame; a parse and the launch it feeds run inside one frame,
 * so a record from an older frame belongs to another load. */
static unsigned long g_frame;
/* The parse whose cause sentences the manifest holds: a gate that
 * takes it drops them; a later frame's poll logs them, since no gate did. */
static int g_notes_held;
static unsigned long g_notes_frame;
/* A rawmap hold asked the store for its map's content and resumed: the reopen's editor parse does not ask again,
 * and its notice is said. */
static int g_reopen_asked;
/* An untaken parse's notice waits for the editor to show the map (pub_open_owed_poll): the idle polls and the time
 * since the game was first seen idle without it. */
static int g_open_owed;
static unsigned g_open_idle_polls;
static ULONGLONG g_open_idle_since;

/* The content notice the parse's stand-ins made (modcache.h), taken by the gate: said when the map goes through with
 * nothing to fetch, dropped when a hold fetches. malloc'd, or NULL. */
static char *g_pass_notice;
static char *g_editor_upgrade;

void sh_modpublished_editor_upgrade(char *notice)
{
    free(g_editor_upgrade);
    g_editor_upgrade = notice;
    if (notice) {
        g_notes_held = 1;
        g_notes_frame = g_frame;
    }
}

static void pub_notes_gated(void)
{
    sh_modpublished_editor_upgrade(NULL);
    free(g_pass_notice);
    g_pass_notice = NULL;
    g_open_owed = 0;   /* a gate took this load: no pending read waits for the editor */
    if (!g_notes_held) return;
    g_notes_held = 0;
    (void)sh_modmanifest_load_notes_flush(0);
    g_pass_notice = g_ops.content_notice ? g_ops.content_notice(g_ops.context) : NULL;
    if (g_ops.content_drop) g_ops.content_drop(g_ops.context);
}

/* The gate let the map through: its stand-ins' one sentence, when the parse made one. */
static void pub_pass_said(void)
{
    char *said = g_pass_notice;
    g_pass_notice = NULL;
    if (!said) return;
    pub_print(said);
    pub_notice(said);
    free(said);
}
static volatile LONG g_parse_sequence;
static volatile LONG g_resuming;       /* our own parse and original call are running */

/* The asset rule (modserve.h sh_modserve_row_served_for): a row is served
 * when the build the row resolver names for it provides every name it lists.
 * `subject` is the word the cause uses ("map", "prefab"). */
static int pub_row_state(const sh_modmanifest_row *row, const char *subject, char **cause)
{
    if (cause) *cause = NULL;
    /* A whole attachment published with no units has no actor or native file to register. */
    if (row && row->unavailable && !row->unit_count && !row->missing_count && !row->modules)
        return SH_MODPUB_ROW_SERVED;
    return g_ops.row_state ? g_ops.row_state(g_ops.context, row, subject, cause) : SH_MODPUB_ROW_MISSING;
}

static int pub_row_served(const sh_modmanifest_row *row)
{
    /* A pinned row whose composition stands in for objects is fetched again at a play (modcache.h). */
    if (row && row->unavailable && !row->unit_count && !row->missing_count && !row->modules) return 1;
    if (row && row->pinned && g_ops.content_complete && !g_ops.content_complete(g_ops.context, row)) return 0;
    return pub_row_state(row, NULL, NULL) == SH_MODPUB_ROW_SERVED;
}

static int pub_has_mods_segment(const char *r)
{
    const char *p;
    if (!r) return 0;
    if (!_strnicmp(r, "mods/", 5)) return 1;
    for (p = r; *p; p++)
        if (*p == '/' && !_strnicmp(p, "/mods/", 6)) return 1;
    return 0;
}

static int pub_mod_placed_name(const char *r)
{
    if (!sh_unit_root_is_object(r)) return 0;
    return pub_has_mods_segment(r) || !_strnicmp(r, "entities/", 9) || !_strnicmp(r, "map-modules/", 12);
}

static int pub_mod_object_root(const char *r)
{
    return pub_mod_placed_name(r) || (sh_unit_root_is_object(r) && !_strnicmp(r, "decls/snapeditorentitydef/", 26));
}

/* 1 when the map places something of the row: a local row's placed mod names, a pinned row's custom mod object roots
 * (with or without a unit) or a placed module's record. Stock DOOM paths in `missing` or `names` never count as
 * unplaceable custom mod objects. A row that places nothing is a mod used map-wide. */
static int pub_row_places(const sh_modmanifest_row *row)
{
    size_t k;
    if (!row || !strcmp(row->salt, SH_MODMANIFEST_STOCK_SALT)) return 0;
    if (!row->pinned) {
        for (k = 0; k < row->name_count; k++) if (row->names && pub_mod_placed_name(row->names[k])) return 1;
        return 0;
    }
    for (k = 0; k < row->missing_count; k++) if (row->missing && pub_mod_placed_name(row->missing[k])) return 1;
    if (row->modules && row->modules[0] && strcmp(row->modules, "[]")) return 1;
    for (k = 0; k < row->unit_count; k++) if (row->roots && pub_mod_object_root(row->roots[k])) return 1;
    return 0;
}

static size_t pub_count_missing(const sh_modmanifest_list *rows)
{
    size_t missing = 0;
    for (size_t i = 0; i < rows->count; i++)
        if (!pub_row_served(&rows->rows[i])) missing++;
    return missing;
}

static void pub_record_clear(pub_record *r)
{
    sh_modmanifest_list_free(&r->rows);
    free(r->text);
    memset(r, 0, sizeof(*r));
}

/* Completed selections are immutable by item and revision. A menu preview
 * is not a completion, and cannot evict a lobby's selection. */
#define PUB_SEEN_MAX 16
typedef struct pub_seen {
    char *id, *revision;
    sh_modmanifest_list rows;
} pub_seen;

static void pub_seen_clear(pub_seen *slot)
{
    sh_modmanifest_list_free(&slot->rows);
    free(slot->id);
    free(slot->revision);
    memset(slot, 0, sizeof(*slot));
}

static pub_seen g_seen[PUB_SEEN_MAX];
static unsigned g_next_seen;

static int pub_list_copy(sh_modmanifest_list *dst, const sh_modmanifest_list *src)
{
    memset(dst, 0, sizeof(*dst));
    dst->uses = src->uses;
    for (size_t i = 0; i < src->count; i++)
        if (!sh_modmanifest_list_add(dst, &src->rows[i])) { sh_modmanifest_list_free(dst); return 0; }
    return 1;
}

static pub_seen *pub_seen_find(const char *id, const char *revision)
{
    if (!id || !id[0] || !revision || !revision[0]) return NULL;
    for (unsigned i = 0; i < PUB_SEEN_MAX; i++) {
        pub_seen *s = &g_seen[i];
        if (s->id && !strcmp(s->id, id) && !strcmp(s->revision, revision)) return s;
    }
    return NULL;
}

static void pub_seen_note(const char *id, const char *revision, const sh_modmanifest_list *rows)
{
    pub_seen *slot = pub_seen_find(id, revision);
    if (!id || !*id || !revision || !*revision) return;
    if (!slot) {
        for (unsigned i = 0; i < PUB_SEEN_MAX; i++) {
            slot = &g_seen[g_next_seen++ % PUB_SEEN_MAX];
            if (!slot->id || !g_ops.lobby_state ||
                g_ops.lobby_state(g_ops.context, slot->id, slot->revision) != SH_MODPUB_LOBBY_SAME) break;
        }
    }
    pub_seen_clear(slot);
    slot->id = sh_text(id);
    slot->revision = sh_text(revision);
    if (!slot->id || !slot->revision || (rows && !pub_list_copy(&slot->rows, rows))) {
        pub_seen_clear(slot);
        return;
    }
}

/* ------------------------------------------------------------ the fetch job */

typedef struct pub_job {
    struct pub_job *next;
    size_t count;
    char (*hashes)[SH_MODMANIFEST_HASH_CAP];
    char (*salts)[SH_MODMANIFEST_SALT_CAP];
    char **names;                        /* the row's name, else its salt (malloc'd, count of them) */
    volatile int cancel;
    volatile LONG done;
    SRWLOCK progress_lock;               /* guards (current, progress_done, progress_total, ever_bytes) as one snapshot */
    volatile LONG current;               /* index being fetched */
    volatile LONG64 progress_done, progress_total, ever_bytes;
    int failed_index;                    /* -1 when every fetch returned 0 */
    int failed_code;
} pub_job;

static pub_job *volatile g_running_job;  /* the job the worker is in (progress target) */
static pub_job *g_orphans;               /* abandoned jobs the worker still owns */

static void pub_job_free(pub_job *job)
{
    if (!job) return;
    free(job->hashes);
    free(job->salts);
    if (job->names) for (size_t i = 0; i < job->count; i++) free(job->names[i]);
    free(job->names);
    free(job);
}

static void pub_job_progress_read(pub_job *job, LONG *current, LONG64 *done, LONG64 *total, LONG64 *ever_bytes)
{
    AcquireSRWLockShared(&job->progress_lock);
    if (current) *current = job->current;
    if (done) *done = job->progress_done;
    if (total) *total = job->progress_total;
    if (ever_bytes) *ever_bytes = job->ever_bytes;
    ReleaseSRWLockShared(&job->progress_lock);
}

static void pub_progress(void *ctx, unsigned long long done, unsigned long long total)
{
    pub_job *job = g_running_job;
    (void)ctx;
    if (!job) return;
    AcquireSRWLockExclusive(&job->progress_lock);
    if (total > 0 && done > total) done = total;
    if ((LONG64)total > job->progress_total) job->progress_total = (LONG64)total;
    if ((LONG64)done > job->progress_done) job->progress_done = (LONG64)done;
    if (job->progress_total > 0 && job->progress_done > job->progress_total)
        job->progress_done = job->progress_total;
    if (total > 0 || done > 0) job->ever_bytes = 1;
    ReleaseSRWLockExclusive(&job->progress_lock);
}

/* The worker prepares the bytes and index; the main thread applies the map scope on resume. */
static void pub_job_main(void *context)
{
    pub_job *job = context;
    job->failed_index = -1;
    g_running_job = job;
    if (job->count > 1 && g_ops.fetch_many) {
        int rc = g_ops.fetch_many(g_ops.context, job->hashes, job->count, pub_progress, &job->cancel);
        if (rc) { job->failed_index = 0; job->failed_code = rc; }
    } else for (size_t i = 0; i < job->count; i++) {
        sh_modmanifest_row row;
        int rc;
        if (job->cancel) { job->failed_index = (int)i; job->failed_code = -2; break; }
        AcquireSRWLockExclusive(&job->progress_lock);
        job->current = (LONG)i;
        job->progress_done = 0;
        job->progress_total = 0;
        ReleaseSRWLockExclusive(&job->progress_lock);
        memset(&row, 0, sizeof row);
        strcpy_s(row.salt, sizeof row.salt, job->salts[i]);
        strcpy_s(row.build, sizeof row.build, job->hashes[i]);
        row.name = job->names[i];   /* borrowed: the row is not freed */
        rc = g_ops.fetch_for ? g_ops.fetch_for(g_ops.context, &row, pub_progress, &job->cancel) : -1;
        if (rc != 0) { job->failed_index = (int)i; job->failed_code = rc; break; }
        AcquireSRWLockExclusive(&job->progress_lock);
        if (job->progress_total > 0 && job->progress_done < job->progress_total)
            job->progress_done = job->progress_total;
        ReleaseSRWLockExclusive(&job->progress_lock);
    }
    if (!job->cancel && job->failed_index < 0 && g_ops.rescan) (void)g_ops.rescan(g_ops.context);
    g_running_job = NULL;
    MemoryBarrier();
    InterlockedExchange(&job->done, 1);
}

static void pub_orphans_retire(void)
{
    pub_job **link = &g_orphans;
    while (*link) {
        pub_job *job = *link;
        if (!InterlockedCompareExchange(&job->done, 0, 0)) { link = &job->next; continue; }
        *link = job->next;
        pub_job_free(job);
    }
}

/* ------------------------------------------------------------ the hold */

typedef struct pub_hold {
    int state;
    int hook;
    void *owner, *extra;
    unsigned long long token;
    void *metadata;                      /* owned copy, completions only */
    char *id, *revision;                 /* malloc'd ("" for none) while a hold runs */
    char *text;                          /* owned, completions and local play */
    size_t length;
    sh_modmanifest_list rows;
    size_t missing_count;
    size_t *missing;                     /* indexes into rows */
    unsigned long long missing_bytes;    /* the rows' sizes */
    int waited;
    pub_job *job;
    ULONGLONG fetch_at, progress_at;     /* the fetch's start; the progress line's last update */
    int progress_shown;                  /* the progress line is up */
    int left_lobby;                      /* a joiner's hold: the joiner left the lobby (pub_leave_lobby) */
    int units;                           /* every missing row names units (a local row names none) */
    int in_lobby;                        /* a joiner's units download while it stays in the lobby */
    int start_held;                      /* the lobby started the load before its content was here */
    int reported;                        /* the last state code sent to the host (modlobby.h), 0 none */
    unsigned max_progress_code;          /* high-water mark for monotonic lobby progress codes */
    long long screen;                    /* the shell screen the play is held on (ops.screen, low half), 0 unknown */
} pub_hold;

static pub_hold g_hold;

typedef struct pub_cold_wait {
    int waiting;
    void *owner;
    char id[128], revision[128];
} pub_cold_wait;

static pub_cold_wait g_cold;
static volatile LONG g_migrated_due;

void sh_modpub_note_cold_read(void *owner, const char *id, const char *revision)
{
    g_cold.waiting = 1;
    g_cold.owner = owner;
    strcpy_s(g_cold.id, sizeof g_cold.id, pub_s(id));
    strcpy_s(g_cold.revision, sizeof g_cold.revision, pub_s(revision));
}

static void pub_cold_clear(int hide_ui)
{
    void *owner = g_cold.owner;
    int was_waiting = g_cold.waiting;
    memset(&g_cold, 0, sizeof g_cold);
    if (hide_ui && was_waiting && g_ops.progress)
        g_ops.progress(g_ops.context, SH_MODPUB_CACHE_READY, owner, NULL);
}

void sh_modpub_cold_read_failed(void *owner)
{
    void *mgr = owner ? owner : g_cold.owner;
    memset(&g_cold, 0, sizeof g_cold);
    if (g_ops.progress) g_ops.progress(g_ops.context, SH_MODPUB_CACHE_READY, mgr, NULL);
}

static int pub_joiner_place(const char *id, const char *revision)
{
    if (g_ops.joiner_lobby_state) return g_ops.joiner_lobby_state(g_ops.context, pub_s(id), pub_s(revision));
    if (g_ops.lobby_state) return g_ops.lobby_state(g_ops.context, pub_s(id), pub_s(revision));
    return SH_MODPUB_LOBBY_SAME;
}

/* The word the messages a hold shows use for what is held. */
static const char *pub_thing(int hook) { (void)hook; return "map"; }
static int pub_is_joiner(int hook);
/* The sentence that says nothing happened. A joiner's hold that is dropped leaves the lobby (pub_drop). */
static const char *pub_not_done(int hook)
{
    return hook == SH_MODPUB_EDITOR_OPEN ? "The map stays open without it."
         : pub_is_joiner(hook) ? "You left the lobby so the match is not held up; join it again later."
                               : "The map was not loaded.";
}
/* A hold the rawmap layer or an open editor map started: no engine completion behind it. */
static int pub_is_local(int hook)
{
    return hook == SH_MODPUB_RAWMAP_LOAD || hook == SH_MODPUB_EDITOR_OPEN;
}
/* A lobby joiner's read of the host's map (cold or warm). A joiner runs no mod
 * script (only the host does, script_hooks.c), so its own scripts setting
 * never refuses the map. */
static int pub_is_joiner(int hook) { return hook == SH_MODPUB_CACHE_READY || hook == SH_MODPUB_CACHE_LOBBY; }

/* A joiner whose map cannot be confirmed now (declined, refused, failed, or
 * downloading) leaves the lobby the engine's way, once: the host never
 * starts it on a map it does not hold. */
static void pub_leave_lobby(pub_hold *h, int hook, void *owner)
{
    if (!pub_is_joiner(hook) || (h && h->left_lobby)) return;
    if (h) h->left_lobby = 1;
    pub_log("MODS: the joiner leaves the lobby: its map's mods are not installed");
    if (g_ops.leave_lobby) g_ops.leave_lobby(g_ops.context, hook, owner);
}

/* The joiner's content state for the host (modlobby.h), each change once. */
static void pub_report(pub_hold *h, unsigned code)
{
    if (h && h->reported == (int)code) return;
    if (h) h->reported = (int)code;
    if (g_ops.lobby_report) g_ops.lobby_report(g_ops.context, code);
}

/* A refused launch leaves nothing declared. */
static void pub_launch_refused(int hook)
{
    if (!pub_is_local(hook) && g_ops.launch_refused) g_ops.launch_refused(g_ops.context, hook);
}

/* One pending notice (malloc'd, whole), raised with an Accept button when the surface is idle and no question is up.
 * A second notice before the first is raised joins it when the two fit the game's 250 bytes, else replaces it. */
static char *g_notice;
static int g_notice_ticket, g_notice_waited;
static long long g_notice_screen;   /* the screen the raised notice belongs to (ops.screen), 0 unknown */

static void pub_notice(const char *text)
{
    char *copy;
    if (!text || !text[0]) return;
    if (g_notice && strlen(g_notice) + 1 + strlen(text) <= PUB_NOTICE_JOIN_CAP) copy = sh_textf("%s %s", g_notice, text);
    else {
        if (g_notice) pub_print(g_notice);
        copy = sh_text(text);
    }
    if (!copy) return;
    free(g_notice);
    g_notice = copy;
    g_notice_waited = 0;
    pub_logf("MODS: notice: %s", text);
}

static void pub_notice_clear(void)
{
    free(g_notice);
    g_notice = NULL;
}

void sh_modpublished_notice(const char *text)
{
    pub_notice(text);
}

/* Stand-ins let the player keep editing. Keep their notice separate from shell errors and
 * bind it to this open, even when the editor reuses the map allocation on the next load. */
static int g_missing_context;
static char g_missing_text[PUB_TEXT_CAP];

static void pub_editor_missing(const char *text)
{
    int context;
    if (!text || !text[0]) return;
    context = g_ops.editor_context ? g_ops.editor_context() : 0;
    if (!context || !g_ops.editor_notice) {
        pub_notice(text);
        return;
    }
    if (strlen(text) >= sizeof g_missing_text) pub_print(text);
    sh_dialog_notice_text(g_missing_text, text);
    g_missing_context = context;
    pub_logf("MODS: notice: %s", text);
}

void sh_modpublished_editor_tick(void *editor, int map_context)
{
    int shown;
    if (!g_missing_context) return;
    if (map_context != g_missing_context) {
        g_missing_context = 0;
        return;
    }
    if (g_notice || g_notice_ticket || (g_ops.can_ask && !g_ops.can_ask(g_ops.context))) return;
    shown = g_ops.editor_notice(editor, g_missing_text);
    if (!shown) return;   /* another editor action owns the widget */
    g_missing_context = 0;
    if (shown < 0) pub_notice(g_missing_text);   /* preserve the warning if the editor binding failed */
}

static const char *pub_hook_name(int hook)
{
    switch (hook) {
    case SH_MODPUB_ON_SNAP_PLAY: return "published play";
    case SH_MODPUB_BROWSER_PLAY: return "browser published play";
    case SH_MODPUB_CACHE_READY: return "lobby join";
    case SH_MODPUB_CACHE_LOBBY: return "lobby join (cached map)";
    case SH_MODPUB_LOCAL_OFFLINE: return "My Maps play";
    case SH_MODPUB_RAWMAP_LOAD: return "rawmap load";
    case SH_MODPUB_FEED_PLAY: return "SnapMap feed play";
    case SH_MODPUB_LOBBY_LAUNCH: return "lobby launch";
    case SH_MODPUB_OFFLINE_LAUNCH: return "offline launch";
    case SH_MODPUB_EDITOR_OPEN: return "open map's content";
    default: return "?";
    }
}

/* Names of the missing bundles, "a, b and K more", fitting `cap`. */
static void pub_names_line(char *out, size_t cap, const char *const *names, size_t count)
{
    size_t listed = 0;
    out[0] = 0;
    for (size_t i = 0; i < count; i++) {
        char more[32] = "";
        size_t used = strlen(out), separator = listed ? 2 : 0;
        if (i + 1 < count) _snprintf_s(more, sizeof more, _TRUNCATE, " and %u more", (unsigned)(count - listed - 1));
        if (used + separator + strlen(names[i]) + strlen(more) >= cap) break;
        if (listed) strcat_s(out, cap, ", ");
        strcat_s(out, cap, names[i]);
        listed++;
    }
    if (listed < count) {
        char more[32];
        _snprintf_s(more, sizeof more, _TRUNCATE, listed ? " and %u more" : "%u mods", (unsigned)(count - listed));
        if (strlen(out) + strlen(more) < cap) strcat_s(out, cap, more);
    }
}

static const char *pub_title(const sh_modmanifest_row *row);

int sh_modpub_editor_substitute(const sh_modmanifest_row *row, char *hash_out, size_t hash_cap, int placed,
                                char **why)
{
    if (hash_out && hash_cap) hash_out[0] = 0;
    if (why) *why = NULL;
    if (!row || !g_ops_set) return 0;
    if (row->pinned) {
        /* Units nothing here holds and no stand-in could take: the map loads without them (modcache.h). */
        if (why) *why = sh_textf("This map is playing without %s, which is not on this computer. Connect to the internet and open the map again to get it.", pub_title(row));
        return 0;
    }
    /* The editor opens the author's own map: its rows follow the root
     * folders (sh_modserve_row_build), so a row nothing serves names a salt
     * no root folder holds. Nothing substitutes for it. */
    if (why) {
        const char *title = pub_title(row);
        /* A local save can name a room without the bounds and portals needed to rebuild it. */
        if (placed && (!row->modules || !strcmp(row->modules, "[]"))) {
            char prefix[SH_MODMANIFEST_SALT_CAP + 32];
            _snprintf_s(prefix, sizeof prefix, _TRUNCATE, "maps/modules/mods/%s/", row->salt);
            for (size_t i = 0; i < row->name_count; ++i) {
                if (_strnicmp(row->names[i], prefix, strlen(prefix))) continue;
                *why = sh_textf("This map needs a room from %s. Install or enable the mod, then open the map again.", title);
                return 0;
            }
        }
        /* The store was not asked, so the note says only what this computer knows; the gate's cause words are said at
         * Play. A map whose placed entities use the mod is refused by the engine's validator, so that sentence is also
         * the notice. */
        /* Stand-ins serve the row whenever they could be written, so this is reached only without them: a row that
         * places nothing opens without the mod, and one that places entities cannot be opened. */
        if (placed)
            *why = sh_textf("This map was not opened: Snapmap+ could not write the stand-ins for %s, which is not on "
                            "this computer. Free some disk space, then open it again.", title);
        else
            *why = sh_textf("This map is playing without %s, which is not on this computer.", title);
    }
    return 0;
}

/* The mod as the player knows it: the row's name (the author's, as the map
 * recorded it), else "a mod". Borrowed from the row. */
static const char *pub_title(const sh_modmanifest_row *row)
{
    const char *name = sh_modmanifest_row_name(row);
    return name[0] ? name : "a mod";   /* never the salt */
}

static void pub_hold_free(void)
{
    pub_hold *h = &g_hold;
    if (h->job) {
        h->job->cancel = 1;
        if (InterlockedCompareExchange(&h->job->done, 0, 0)) pub_job_free(h->job);
        else { h->job->next = g_orphans; g_orphans = h->job; }
    }
    if (h->metadata && g_ops.metadata_free) g_ops.metadata_free(g_ops.context, h->metadata);
    free(h->text);
    free(h->missing);
    free(h->id);
    free(h->revision);
    sh_modmanifest_list_free(&h->rows);
    memset(h, 0, sizeof(*h));
}

/* The progress line goes when the download ends, is cancelled or is dropped.
 * An abandoned hold leaves it: another load owns the screen and its line. */
static void pub_progress_hide(pub_hold *h)
{
    if (!h->progress_shown) return;
    h->progress_shown = 0;
    if (g_ops.progress) g_ops.progress(g_ops.context, h->hook, h->owner, NULL);
}

/* Silent: another load owns the screen now. */
static void pub_abandon(const char *why)
{
    if (g_hold.state == HOLD_IDLE) return;
    pub_logf("MODS: the held %s of '%s' was abandoned: %s", pub_hook_name(g_hold.hook),
             g_hold.id && g_hold.id[0] ? g_hold.id : "local map", why);
    pub_hold_free();
}

/* A browser, feed or My Maps play whose player left its screen while its mods downloaded (Esc to the hub): the
 * download is cancelled, its line taken down and the browser taken out of its loading state. */
static int pub_left_screen(pub_hold *h)
{
    long long now;
    if ((h->hook != SH_MODPUB_BROWSER_PLAY && h->hook != SH_MODPUB_FEED_PLAY && h->hook != SH_MODPUB_LOCAL_OFFLINE) ||
        !h->screen || !g_ops.screen)
        return 0;
    now = g_ops.screen(g_ops.context);
    if (now <= 0 || (now & 0xFFFFFFFFll) == h->screen) return 0;   /* unknown, moving, or still there */
    pub_progress_hide(h);
    if (g_ops.drop_ui) g_ops.drop_ui(g_ops.context, h->hook, h->owner);
    pub_launch_refused(h->hook);
    pub_abandon("the player left the screen while its mods downloaded; the download is cancelled");
    return 1;
}

/* Visible: the player's load is refused and told why. */
static void pub_drop(const char *notice, const char *why)
{
    int hook;
    if (g_hold.state == HOLD_IDLE) return;
    pub_logf("MODS: the held %s of '%s' was dropped: %s", pub_hook_name(g_hold.hook),
             g_hold.id && g_hold.id[0] ? g_hold.id : "local map", why);
    pub_progress_hide(&g_hold);
    if (g_ops.drop_ui) g_ops.drop_ui(g_ops.context, g_hold.hook, g_hold.owner);
    pub_leave_lobby(&g_hold, g_hold.hook, g_hold.owner);
    hook = g_hold.hook;
    pub_hold_free();
    pub_launch_refused(hook);
    pub_notice(notice);
}

int sh_modpublished_holding(void)
{
    return g_hold.state != HOLD_IDLE;
}

void sh_modpublished_parse_seen(int kind, const char *text, void *out_map, int parsed)
{
    sh_modmanifest_list rows;
    unsigned long sequence = (unsigned long)InterlockedIncrement(&g_parse_sequence);
    if (InterlockedCompareExchange(&g_resuming, 0, 0)) { (void)sh_modmanifest_load_notes_flush(0); return; }
    if (!pub_on_main()) { g_record.valid = 0; return; }
    pub_record_clear(&g_record);
    sh_modpublished_editor_upgrade(NULL);
    g_missing_context = 0;
    g_open_owed = 0;   /* another load: a read waiting for the editor is over (this load's notices replace it) */
    g_notes_held = sh_modmanifest_load_notes_pending() > 0 || (g_ops.content_pending && g_ops.content_pending(g_ops.context));
    g_notes_frame = g_frame;
    /* Equal bytes are only a possible repeat. The completion supplies the item
     * and revision, which can change even when the map text did not. */
    if (g_hold.state != HOLD_IDLE && !g_hold.left_lobby && parsed && text && g_hold.text && !pub_is_local(g_hold.hook) &&
        g_hold.length == strlen(text) && !memcmp(g_hold.text, text, g_hold.length))
        g_record.repeat = 1;
    else if (g_hold.state != HOLD_IDLE) pub_abandon("another map load started");
    memset(&rows, 0, sizeof rows);
    g_record.kind = kind;
    g_record.parsed = parsed;
    g_record.map = out_map;
    g_record.sequence = sequence;
    g_record.frame = g_frame;
    g_record.valid = 1;
    if (!parsed || !sh_modmanifest_current(&rows)) { sh_modmanifest_list_free(&rows); return; }
    g_record.rows = rows;
    g_record.missing = pub_count_missing(&g_record.rows);
    /* The text is kept for every map with rows: the gate that takes the
     * parse counts again, and a hold resumes with it. */
    if (text) {
        size_t length = strlen(text);
        g_record.text = malloc(length + 1);
        if (g_record.text) { memcpy(g_record.text, text, length + 1); g_record.length = length; }
        else pub_log("MODS: no memory to retain a map that needs mods; it cannot be resumed");
    }
}

int sh_modpublished_last_parse(sh_modpublished_parse_info *out)
{
    if (out) memset(out, 0, sizeof(*out));
    if (!g_record.valid) return -1;
    if (out) {
        out->kind = g_record.kind; out->parsed = g_record.parsed; out->map = g_record.map;
        out->rows = g_record.rows.count; out->missing = g_record.missing; out->sequence = g_record.sequence;
    }
    return g_record.kind;
}

int sh_modpublished_last_parse_published(void)
{
    return g_record.valid && (g_record.kind == SH_MODPUB_PARSE_PUBLISHED_OFFLINE ||
                              g_record.kind == SH_MODPUB_PARSE_PUBLISHED_ONLINE);
}

int sh_modpub_browser_refusal(void *browser, int status)
{
    if (!pub_on_main() || !g_record.valid || g_record.parsed || g_record.frame != g_frame)
        return 0;
    if (!((g_record.kind == SH_MODPUB_PARSE_PUBLISHED_OFFLINE && status == -1) ||
          (g_record.kind == SH_MODPUB_PARSE_PUBLISHED_ONLINE && status == 403)))
        return 0;
    if (!browser || !g_ops.drop_ui || !g_ops.owner_current ||
        !g_ops.owner_current(g_ops.context, SH_MODPUB_BROWSER_PLAY, browser, NULL, 0) ||
        !sh_modmanifest_load_refusal(NULL)) return 0;
    g_record.valid = 0;
    g_ops.drop_ui(g_ops.context, SH_MODPUB_BROWSER_PLAY, browser);
    pub_log("MODS: refused published map; returned to the browser");
    return 1;
}

static int pub_is_completion(int hook)
{
    return hook == SH_MODPUB_ON_SNAP_PLAY || hook == SH_MODPUB_BROWSER_PLAY || hook == SH_MODPUB_CACHE_READY ||
           hook == SH_MODPUB_FEED_PLAY;
}

/* The launch boundary's hooks: they are asked through sh_modpub_launch_gate. */
static int pub_is_launch(int hook)
{
    return hook == SH_MODPUB_LOBBY_LAUNCH || hook == SH_MODPUB_OFFLINE_LAUNCH;
}

/* Build the hold from rows (copied) and, when given, the record's text
 * (moved). */
static int pub_hold_begin(int hook, void *owner, const void *metadata, void *extra, const char *id,
                          const char *revision, const sh_modmanifest_list *rows, pub_record *record)
{
    pub_hold *h = &g_hold;
    if (h->state != HOLD_IDLE) pub_abandon("a newer map launch replaced it");
    memset(h, 0, sizeof(*h));
    if (g_ops.screen) {
        long long screen = g_ops.screen(g_ops.context);
        h->screen = screen > 0 ? (screen & 0xFFFFFFFFll) : 0;
    }
    if (!pub_list_copy(&h->rows, rows)) goto nomem;
    h->missing = calloc(rows->count ? rows->count : 1, sizeof(*h->missing));
    if (!h->missing) goto nomem;
    for (size_t i = 0; i < h->rows.count; i++) {
        if (!(record && record->kind == SH_MODPUB_PARSE_OTHER && pub_is_completion(hook) &&
              h->rows.rows[i].unavailable) && pub_row_served(&h->rows.rows[i])) continue;
        h->missing[h->missing_count++] = i;
        h->missing_bytes += h->rows.rows[i].size;
    }
    if (!h->missing_count) { pub_hold_free(); return 0; }
    /* Rows that name units are fetched at once, with no question; whatever cannot be had stands in (modcache.h). */
    h->units = 1;
    for (size_t i = 0; i < h->missing_count; i++) if (!h->rows.rows[h->missing[i]].pinned) h->units = 0;
    h->hook = hook; h->owner = owner; h->extra = extra;
    h->in_lobby = pub_is_joiner(hook) && h->units;
    if (!(h->id = sh_text(pub_s(id))) || !(h->revision = sh_text(pub_s(revision)))) goto nomem;
    h->token = g_ops.hold_token ? g_ops.hold_token(g_ops.context, hook, owner, extra) : 0;
    if (record) {
        if (!record->text) goto nomem;
        h->text = record->text; h->length = record->length;
        record->text = NULL;
    }
    if (pub_is_completion(hook)) {
        h->metadata = g_ops.metadata_copy ? g_ops.metadata_copy(g_ops.context, metadata) : NULL;
        if (!h->metadata) {
            pub_log("MODS: the published map's metadata could not be retained");
            goto nomem;
        }
    }
    h->state = HOLD_BEGUN;
    /* Each row the hold asks for, as the asset rule names it. */
    for (size_t i = 0; i < h->missing_count; i++) {
        char *cause = NULL;
        (void)pub_row_state(&h->rows.rows[h->missing[i]], pub_thing(hook), &cause);
        if (cause && cause[0]) { pub_print(cause); pub_logf("MODS: %s", cause); }
        free(cause);
    }
    return 1;
nomem:
    pub_hold_free();
    return -1;
}

/* 1 when a row names units (a pinned row): content that came from elsewhere, a publish, an export, a prefab. */
static int pub_rows_pinned(const sh_modmanifest_list *rows)
{
    for (size_t i = 0; rows && i < rows->count; i++) if (rows->rows[i].pinned) return 1;
    return 0;
}

/* The player turned off "Play maps whose mods include scripts": a map whose pinned rows (content from elsewhere;
 * local rows never count) carry scripts is not loaded. Returns 1 when the launch is refused. */
static int pub_scripts_off(int hook, const sh_modmanifest_list *rows)
{
    return !pub_is_joiner(hook) && pub_rows_pinned(rows) && g_ops.scripted_maps_allowed &&
           !g_ops.scripted_maps_allowed(g_ops.context) && g_ops.served_scripts &&
           g_ops.served_scripts(g_ops.context, rows);
}

static int pub_refuse_scripts(int hook, void *owner, const sh_modmanifest_list *rows)
{
    if (!pub_scripts_off(hook, rows)) return 0;
    pub_logf("MODS: %s: the map's mods include scripts and the player turned scripts off; it is not loaded",
             pub_hook_name(hook));
    if (owner && g_ops.hold_ui) g_ops.hold_ui(g_ops.context, hook, owner);
    if (owner && g_ops.drop_ui) g_ops.drop_ui(g_ops.context, hook, owner);
    pub_launch_refused(hook);
    pub_print(SH_MODSCOPE_SCRIPTS_OFF);
    pub_notice(SH_MODSCOPE_SCRIPTS_OFF);
    return 1;
}

/* 1 when the current manifest's rows are `rows` (same salts and builds, in order). */
static int pub_current_is(const sh_modmanifest_list *rows)
{
    sh_modmanifest_list now;
    int same;
    memset(&now, 0, sizeof now);
    (void)sh_modmanifest_current(&now);
    same = now.count == rows->count && now.uses == rows->uses;
    for (size_t i = 0; same && i < rows->count; i++) {
        /* A composition hash identifies unit bytes, not their roots or rules. */
        char *a = sh_modmanifest_format_value(&now.rows[i], NULL);
        char *b = sh_modmanifest_format_value(&rows->rows[i], NULL);
        same = a && b && !strcmp(a, b) && !_stricmp(now.rows[i].build, rows->rows[i].build);
        free(a);
        free(b);
    }
    sh_modmanifest_list_free(&now);
    return same;
}

/* A joiner's map passed its gate for the lobby it is in: the joiner serves
 * in the Play scope from here, as the host's launch does. */
static void pub_joiner_ready(int hook, const char *item, const char *revision, int modded)
{
    if (!pub_is_joiner(hook)) return;
    if (hook == SH_MODPUB_CACHE_READY &&
        (!g_ops.host_matches || !g_ops.host_matches(g_ops.context, pub_s(item), pub_s(revision))))
        return;
    /* A modded map's host shows this member as holding its content (modlobby.h); its answer to the map check
     * follows. A vanilla map's lobby is told nothing. */
    if (modded) pub_report(NULL, SH_MODLOBBY_CODE_HOLDS);
    if (g_ops.scope_play) g_ops.scope_play(g_ops.context, "lobby join");
}

static int pub_freeze_unclassified(pub_record *record, int hook, void *owner)
{
    int changed;
    char *text, *copy = NULL;
    if (record->kind != SH_MODPUB_PARSE_OTHER) return 1;
    if (record->rows.count && !record->text) goto refuse;
    /* An unclassified parse can have prepared editor rows. Freeze the rows in the published bytes:
     * an inferred stock composition must never acquire a pin just because the public gate saw it. */
    if (record->text) {
        sh_modmanifest_list declared = {0};
        unsigned rejected = 0;
        sh_modmanifest_read(record->text, record->length, &declared, &rejected);
        if (rejected) {
            sh_modmanifest_list_free(&declared);
            goto refuse;
        }
        if (declared.count != record->rows.count) {
            sh_modmanifest_prepare_load_from(record->text, record->length, 0);
        }
        sh_modmanifest_list_free(&record->rows);
        record->rows = declared;
    }
    changed = sh_modmanifest_freeze_local_rows(&record->rows, record->text, record->length);
    if (!changed) return 1;
    if (changed > 0 && record->text) {
        text = sh_modmanifest_write(record->text, record->length, &record->rows, NULL, NULL, 0);
        if (text) {
            copy = sh_text(text);
            HeapFree(GetProcessHeap(), 0, text);
        }
    }
    if (copy) {
        free(record->text);
        record->text = copy;
        record->length = strlen(copy);
        sh_modmanifest_prepare_load_from(copy, record->length, 0);
        /* The native map object was parsed in the old local scope. Only a fresh parse can launch it. */
        if (pub_is_completion(hook)) return 2;
    }
refuse:
    if (pub_is_completion(hook) && owner) {
        if (g_ops.hold_ui) g_ops.hold_ui(g_ops.context, hook, owner);
        if (g_ops.drop_ui) g_ops.drop_ui(g_ops.context, hook, owner);
    }
    pub_launch_refused(hook);
    pub_leave_lobby(NULL, hook, owner);
    pub_notice("This published map could not be read safely. Open it again from the map browser.");
    return 0;
}

int sh_modpub_decide(int hook, void *owner, const void *metadata, void *map, void *extra,
                     const char *id, const char *revision)
{
    char *item = NULL, *rev = NULL;
    pub_record *record = &g_record;
    int begun, passed, fresh = 1;
    if (!g_ops_set || hook < 0 || hook >= SH_MODPUB_HOOKS || pub_is_local(hook) || pub_is_launch(hook)) return 1;
    if (InterlockedCompareExchange(&g_resuming, 0, 0)) return 1;
    if (!pub_on_main()) return 1;

    if (hook == SH_MODPUB_CACHE_LOBBY) {
        if (pub_joiner_place(id, revision) != SH_MODPUB_LOBBY_SAME) return 1;
        pub_seen *seen = pub_seen_find(id, revision);
        /* A warm answer no gate of this process saw, or a seen map whose rows are not the ones last listed and
         * activated (including switching from a modded map back to a cached vanilla map): the cold read runs
         * instead, and its CacheReady gate checks and activates the mods. */
        if (!seen || g_hold.state != HOLD_IDLE || !pub_current_is(&seen->rows)) {
            if (g_ops.cold_read && g_ops.cold_read(g_ops.context, owner, pub_s(id), pub_s(revision))) {
                sh_modpub_note_cold_read(owner, id, revision);
                pub_logf("MODS: lobby map '%s' revision '%s' is cached; %s, so it is read again and gated", pub_s(id),
                         pub_s(revision), seen ? "the mods last activated are another map's" : "this session never saw its manifest");
            } else {
                pub_cold_clear(1);
                pub_launch_refused(hook);
                pub_leave_lobby(NULL, hook, owner);
                pub_notice("This cached map could not be read to check its mods. Join the lobby again.");
            }
            return 0;
        }
        if (pub_refuse_scripts(hook, owner, &seen->rows)) { pub_cold_clear(1); return 0; }
        if (!seen->rows.count || !pub_count_missing(&seen->rows)) {
            pub_cold_clear(1);
            pub_joiner_ready(hook, id, revision, seen->rows.count > 0);
            return 1;
        }
        /* Warm-cache lobby join with missing/incomplete content (including shared stand-ins): delegate directly to
         * cold_read so CacheReady fetches once, reports once, and resumes without double-fetching or flapping codes. */
        if (g_ops.cold_read && g_ops.cold_read(g_ops.context, owner, pub_s(id), pub_s(revision))) {
            sh_modpub_note_cold_read(owner, id, revision);
            pub_logf("MODS: lobby map '%s' revision '%s' (cached) needs missing mod content; reading again for CacheReady",
                     pub_s(id), pub_s(revision));
        } else {
            pub_cold_clear(1);
            pub_launch_refused(hook);
            pub_leave_lobby(NULL, hook, owner);
            pub_notice("This cached map could not be read to check its mods. Join the lobby again.");
        }
        return 0;
    }

    /* The record must be this call's parse: valid, the same map object and the same frame; anything else is a launch
     * this gate did not see parse. The return-address classification is not required, since another detour on the
     * parser can change it. */
    if (!record->valid || record->map != map || record->frame != g_frame) {
        if (record->valid && record->rows.count && record->map != map)
            pub_logf("MODS: %s received map %p, not the last parsed %p; not gated", pub_hook_name(hook),
                     map, record->map);
        else if (record->valid && record->rows.count)
            pub_logf("MODS: %s received map %p, last parsed in an earlier frame; not gated", pub_hook_name(hook), map);
        return 1;
    }
    /* This gate decides on the parse: the cause sentences the editor's
     * substitution held for it are not said (the gate says its own). */
    pub_notes_gated();
    if (pub_is_completion(hook) && record->kind == SH_MODPUB_PARSE_OTHER && record->rows.count)
        pub_logf("MODS: %s: the parse that filled its map was not recognized as a published read (another detour "
                 "on the parser changed its return address); the gate identifies it by its map object",
                 pub_hook_name(hook));
    if (!record->parsed) {
        pub_record_clear(record);
        return 1;   /* the engine handles parse failure, never remember it as vanilla */
    }
    if (pub_is_completion(hook) && g_ops.metadata_ids &&
        !g_ops.metadata_ids(g_ops.context, metadata, &item, &rev)) {
        free(item); free(rev);
        item = rev = NULL;
    }
    if (hook == SH_MODPUB_CACHE_READY &&
        (!g_ops.host_matches || !g_ops.host_matches(g_ops.context, pub_s(item), pub_s(rev)))) {
        /* Native CacheReady ignores an obsolete response. It cannot qualify a warm hit. */
        pub_record_clear(record);
        passed = 1;
        goto out;
    }
    if (hook == SH_MODPUB_CACHE_READY) pub_cold_clear(0);
    if (record->repeat && g_hold.state != HOLD_IDLE) {
        if (g_hold.hook == hook && g_hold.owner == owner && item && *item && rev && *rev &&
            !strcmp(g_hold.id, item) && !strcmp(g_hold.revision, rev)) {
            if (!g_hold.progress_shown && g_ops.hold_ui) g_ops.hold_ui(g_ops.context, hook, owner);
            pub_record_clear(record);
            passed = 0;
            goto out;
        }
        pub_abandon("another published revision replaced the held map");
    }
    if (pub_is_completion(hook) && !(fresh = pub_freeze_unclassified(record, hook, owner))) {
        pub_record_clear(record);
        passed = 0;
        goto out;
    }
    /* A published item serves the units it was published with (its pinned rows) for every player, the author included;
     * the author's edits reach it only by publishing again. The parse resolved the rows already; this counts them in
     * the gate's frame. */
    record->missing = pub_count_missing(&record->rows);
    passed = -1;
    if (pub_refuse_scripts(hook, owner, &record->rows)) { pub_record_clear(record); passed = 0; goto out; }
    if (!record->rows.count || (!record->missing && fresh != 2)) {
        int rows = record->rows.count > 0;
        if (pub_is_completion(hook)) pub_seen_note(item, rev, &record->rows);
        pub_record_clear(record);   /* consumed */
        pub_joiner_ready(hook, item, rev, rows);
        pub_pass_said();
        passed = 1;
        goto out;
    }
    begun = pub_hold_begin(hook, owner, metadata, extra, pub_s(item), pub_s(rev), &record->rows, record);
    if (!begun && pub_is_completion(hook)) pub_seen_note(item, rev, &record->rows);
    pub_record_clear(record);
    if (begun < 0) {
        /* Never hand the engine a map whose mods are absent: it ends in the
         * palette miss that is fatal at START. Refuse instead. */
        if (g_ops.hold_ui) g_ops.hold_ui(g_ops.context, hook, owner);
        if (g_ops.drop_ui) g_ops.drop_ui(g_ops.context, hook, owner);
        pub_launch_refused(hook);
        pub_leave_lobby(NULL, hook, owner);
        pub_notice("This map was not loaded: Snapmap+ ran out of memory preparing its mods. Restart DOOM and open it again.");
        passed = 0;
        goto out;
    }
    if (!begun) { pub_joiner_ready(hook, item, rev, 1); pub_pass_said(); passed = 1; goto out; }
    pub_logf("MODS: %s of '%s' needs %u missing mod(s) (%llu bytes); held for the player's answer",
             pub_hook_name(hook), item && item[0] ? item : "local map", (unsigned)g_hold.missing_count,
             g_hold.missing_bytes);
    if (g_ops.hold_ui) g_ops.hold_ui(g_ops.context, hook, owner);
    passed = 0;
out:
    free(item);
    free(rev);
    return passed;
}

int sh_modpub_launch_gate(int hook, void *manager, void *map, void *extra)
{
    pub_record *record = &g_record;
    size_t missing;
    int begun = -1, passed;
    sh_modmanifest_list rows_copy;
    memset(&rows_copy, 0, sizeof rows_copy);
    if (!g_ops_set || !pub_is_launch(hook)) return 1;
    if (InterlockedCompareExchange(&g_resuming, 0, 0)) return 1;
    if (!pub_on_main()) return 1;
    /* Only a parse of this frame that no gate decided: every gate consumes the
     * record it decides on, and a launch without a parse (the lobby's own
     * relaunch from the map cache) has none. */
    if (!record->valid || record->repeat || record->frame != g_frame || !record->rows.count) return 1;
    if (map && record->map != map) return 1;
    pub_notes_gated();
    if (!pub_freeze_unclassified(record, hook, manager)) {
        pub_record_clear(record);
        return 0;
    }
    /* A published read serves its published units: its rows are pinned, and a pinned row resolves to its composition
     * only, never the author's root at another build. */
    if (pub_refuse_scripts(hook, NULL, &record->rows)) { pub_record_clear(record); passed = 0; goto out; }
    missing = pub_count_missing(&record->rows);
    if (!missing) {
        pub_record_clear(record);
        pub_pass_said();
        passed = 1;
        goto out;
    }
    pub_logf("MODS: %s of a map no gate saw (parse %lu, map %p) names %u missing mod(s)", pub_hook_name(hook),
             record->sequence, record->map, (unsigned)missing);
    if (!pub_list_copy(&rows_copy, &record->rows)) begun = -2;
    else if (hook == SH_MODPUB_LOBBY_LAUNCH)
        begun = pub_hold_begin(hook, manager, NULL, extra, "", "", &record->rows, record);
    pub_record_clear(record);
    if (begun > 0) {
        pub_logf("MODS: %s needs %u missing mod(s) (%llu bytes); held for the player's answer", pub_hook_name(hook),
                 (unsigned)g_hold.missing_count, g_hold.missing_bytes);
        if (g_ops.hold_ui) g_ops.hold_ui(g_ops.context, hook, manager);
        passed = 0;
        goto out;
    }
    if (begun == 0) { pub_pass_said(); passed = 1; goto out; }
    {
        /* An offline launch has no map object left to resume with, so nothing is fetched now. A row whose content is
         * not here stands in (the cache composed its stand-ins), and a row that places nothing plays without its
         * content, with one sentence. Only a row that places objects and has no stand-in is refused, since the
         * engine's palette miss is fatal at START. */
        int unplaceable = 0;
        char *without = NULL;
        size_t nwithout = 0, pinned_without = 0;
        for (size_t i = 0; i < rows_copy.count; i++) {
            const sh_modmanifest_row *row = &rows_copy.rows[i];
            if (pub_row_served(row)) continue;
            if (row->pinned && g_ops.row_state && g_ops.row_state(g_ops.context, row, "map", NULL) == SH_MODPUB_ROW_SERVED)
                continue;   /* composed, standing in for what is not here */
            if (pub_row_places(row)) { unplaceable++; continue; }
            (void)sh_text_set(&without, "%s%s%s", without ? without : "", without ? " and " : "", pub_title(row));
            nwithout++;
            if (row->pinned) pinned_without++;
        }
        if (!unplaceable && begun >= -1) {
            pub_logf("MODS: the %s plays with stand-ins for the content that is not on this computer%s", pub_hook_name(hook),
                     nwithout ? ", and without the mods it uses map-wide that are not here" : "");
            pub_pass_said();
            if (nwithout) {
                char *line = sh_textf("This map is playing without %s, which %s not on this computer.%s",
                                      without ? without : "a mod", nwithout > 1 ? "are" : "is",
                                      pinned_without ? " Connect to the internet and open the map again to get it." : "");
                if (line) { pub_print(line); pub_notice(line); }
                free(line);
            }
            free(without);
            passed = 1;
            goto out;
        }
        free(without);
        pub_logf("MODS: the %s was refused: %d row(s) place objects and have no stand-ins here", pub_hook_name(hook),
                 unplaceable);
        if (g_ops.drop_ui) g_ops.drop_ui(g_ops.context, hook, manager);
        pub_launch_refused(hook);
        pub_notice(begun < -1 ? "This map was not loaded: Snapmap+ ran out of memory preparing its mods. Restart DOOM and open it again."
                              : "This map was not loaded: Snapmap+ could not write the stand-ins for its mod content that "
                                "is not on this computer. Free some disk space, then open it again.");
        passed = 0;
    }
out:
    sh_modmanifest_list_free(&rows_copy);
    return passed;
}

/* ------------------------------------------------------------ the tick */

static void pub_poll_notice(void)
{
    int answer;
    long long screen = g_ops.screen ? g_ops.screen(g_ops.context) : 0;
    if (g_notice_ticket) {
        answer = g_ops.poll ? g_ops.poll(g_ops.context, g_notice_ticket) : -1;
        if (answer == PUB_DIALOG_PENDING) {
            /* The game changed screen under it (a published play's end showing RECOMMEND MAP): the notice is withdrawn,
             * so nothing of it draws through the game's own screens. */
            if (!g_notice_screen || !screen || screen == g_notice_screen) return;
            pub_log("MODS: the notice was withdrawn: the game changed screen under it");
        }
        if (g_ops.release) g_ops.release(g_ops.context, g_notice_ticket);
        g_notice_ticket = 0;
        g_notice_screen = 0;
        return;
    }
    if (!g_notice) return;
    if (!g_ops.can_ask || !g_ops.can_ask(g_ops.context) || screen < 0) {   /* busy, or between screens */
        if (++g_notice_waited == PUB_RAISE_TICKS)
            pub_log("MODS: the notice is waiting: the dialog surface stayed busy; it is raised when the game can ask");
        if (g_notice_waited > PUB_RAISE_TICKS) g_notice_waited = PUB_RAISE_TICKS + 1;
        return;
    }
    char shown[PUB_TEXT_CAP];
    if (strlen(g_notice) >= sizeof shown) pub_print(g_notice);
    sh_dialog_notice_text(shown, g_notice);
    g_notice_ticket = g_ops.ask ? g_ops.ask(g_ops.context, PUB_GDM_ID, PUB_BUTTONS_ACCEPT, shown) : 0;
    if (!g_notice_ticket) pub_log("MODS: the notice dialog would not raise");
    g_notice_screen = g_notice_ticket ? screen : 0;
    pub_notice_clear();
}

/* The job's per-build arrays from the hold's missing rows. 1, or 0 out of
 * memory. */
static int pub_job_rows(pub_job *job, const pub_hold *h)
{
    job->count = h->missing_count;
    job->hashes = calloc(job->count ? job->count : 1, sizeof(*job->hashes));
    job->salts = calloc(job->count ? job->count : 1, sizeof(*job->salts));
    job->names = calloc(job->count ? job->count : 1, sizeof(*job->names));
    if (!job->hashes || !job->salts || !job->names) return 0;
    for (size_t i = 0; i < job->count; i++) {
        const sh_modmanifest_row *row = &h->rows.rows[h->missing[i]];
        strcpy_s(job->hashes[i], sizeof job->hashes[i], row->build);
        strcpy_s(job->salts[i], sizeof job->salts[i], row->salt);
        if (!(job->names[i] = sh_text(pub_title(row)))) return 0;
    }
    return 1;
}

/* Keep small transfers legible. Only share the unit when both quantities use it. */
static const char *pub_quantity(char *out, size_t cap, unsigned long long bytes)
{
    static const char *units[] = { "B", "KB", "MB", "GB", "TB", "PB", "EB" };
    size_t i = 0;
    double value = (double)bytes;
    while (value >= 1024.0 && i + 1 < sizeof units / sizeof units[0]) { value /= 1024.0; i++; }
    _snprintf_s(out, cap, _TRUNCATE, value < 10 && value != (int)value ? "%.1f" : "%.0f", value);
    return units[i];
}

static void pub_progress_amount(char *out, size_t cap, long long done, long long total)
{
    char a[24], b[24];
    const char *from = pub_quantity(a, sizeof a, done);
    const char *to = pub_quantity(b, sizeof b, total);
    if (!strcmp(from, to)) _snprintf_s(out, cap, _TRUNCATE, "%s of %s %s", a, b, to);
    else _snprintf_s(out, cap, _TRUNCATE, "%s %s of %s %s", a, from, b, to);
}

/* Leave enough room for the entire amount on the game's single line. */
#define PUB_PROGRESS_LINE_CAP 38
#define PUB_PROGRESS_GRACE_MS 400ull
static char *pub_progress_short(const char *name, size_t count, const char *bytes)
{
    char amount[48], label[PUB_PROGRESS_LINE_CAP + 1];
    size_t room;
    _snprintf_s(amount, sizeof amount, _TRUNCATE, ": %s.", bytes);
    if (count != 1 || !name || !name[0]) name = "Mod content";
    room = strlen(amount) < PUB_PROGRESS_LINE_CAP - 4 ? PUB_PROGRESS_LINE_CAP - strlen(amount) : 4;
    if (strlen(name) <= room) strcpy_s(label, sizeof label, name);
    else {
        size_t keep = room - 3;
        while (keep > 1 && name[keep - 1] == ' ') keep--;   /* "Named..." rather than "Named ..." */
        memcpy(label, name, keep);
        strcpy_s(label + keep, sizeof label - keep, "...");
    }
    return sh_textf("%s%s", label, amount);
}

/* While a download runs the game's own progress line shows where it is: its text is replaced in place every
 * PUB_PROGRESS_MS and the console gets the whole sentence. During the first PUB_PROGRESS_GRACE_MS (~400 ms) while
 * total_missing_bytes is still 0/unknown, suppress both the UI widget and SH_MODLOBBY_CODE_PROGRESS so Tier 0B / Tier 1
 * 0-byte prepares resume silently without flashing "Mod content: 0 MB." */
static void pub_progress_step(pub_hold *h, pub_job *job)
{
    char *line, *shown;
    ULONGLONG now = GetTickCount64();
    if (!h->progress_shown || now - h->progress_at >= PUB_PROGRESS_MS) {
        LONG current = 0;
        long long done = 0, total = 0, ever_bytes = 0;
        pub_job_progress_read(job, &current, &done, &total, &ever_bytes);
        if (!h->progress_shown && done <= 0 && total <= 0 && ever_bytes <= 0 &&
            now >= h->fetch_at && now - h->fetch_at < PUB_PROGRESS_GRACE_MS)
            return;
        h->progress_at = now;
        int batch = job->count > 1 && g_ops.fetch_many;
        if (!batch && !strcmp(job->salts[current], SH_MODMANIFEST_STOCK_SALT)) {
            line = sh_text("Preparing campaign content from your DOOM files.");
            shown = sh_text("Preparing DOOM campaign content...");
        } else {
            if (done <= 0 || total <= 0) {
                const char *phase = !done && !total ? "Checking map content..." : "Preparing download...";
                line = sh_text(phase);
                shown = sh_text(phase);
            } else {
                char bytes[48];
                pub_progress_amount(bytes, sizeof bytes, done, total);
                if (batch) {
                    line = sh_textf("Getting this %s's mod content (%zu mods), %s.", pub_thing(h->hook), job->count, bytes);
                    shown = sh_textf("Getting mod content, %s.", bytes);
                } else {
                    line = sh_textf("Getting this %s's mod content: %s (%ld of %zu), %s.", pub_thing(h->hook),
                                    job->names[current], current + 1, job->count, bytes);
                    shown = pub_progress_short(job->names[current], job->count, bytes);
                }
            }
        }
        if (line && shown) {
            if (h->progress_shown && (total > 0 || done > 0)) pub_print(line);
            if (g_ops.progress && h->hook != SH_MODPUB_EDITOR_OPEN) g_ops.progress(g_ops.context, h->hook, h->owner, shown);
            h->progress_shown = 1;
        }
        free(line);
        free(shown);
        /* A joiner downloading in the lobby tells its host how far it is, over every row of the download. */
        if (h->in_lobby && job->count) {
            unsigned long long udone = done > 0 ? (unsigned long long)done : 0;
            unsigned long long utotal = total > 0 ? (unsigned long long)total : 0;
            unsigned long long part = 0;
            unsigned code;
            if (!h->reported) pub_report(h, SH_MODLOBBY_CODE_PROGRESS);
            if (utotal > 0 || udone > 0) {
                if (utotal > 0) {
                    if (udone >= utotal) part = 1000ull;
                    else if (udone <= (~0ull / 1000ull)) part = (udone * 1000ull) / utotal;
                    else part = (unsigned long long)((double)udone * 1000.0 / (double)utotal);
                }
                code = sh_modlobby_progress_code((unsigned long long)current * 1000ull + (part > 1000ull ? 1000ull : part),
                                                 (unsigned long long)(batch ? 1 : job->count) * 1000ull);
                if (h->max_progress_code && code < h->max_progress_code) code = h->max_progress_code;
                h->max_progress_code = code;
                pub_report(h, code);
            }
        }
    }
}

static void pub_start_fetch(void)
{
    pub_hold *h = &g_hold;
    pub_job *job;
    if (!g_ops.worker_run) {
        char line[PUB_TEXT_CAP];
        if (h->in_lobby) pub_report(h, SH_MODLOBBY_CODE_FAILED);
        _snprintf_s(line, sizeof line, _TRUNCATE, "Snapmap+ is busy with another upload or download. %s Try again in a moment.", pub_not_done(h->hook));
        pub_drop(line, "the worker is unavailable");
        return;
    }
    job = calloc(1, sizeof(*job));
    if (!job || !pub_job_rows(job, h)) {
        char line[PUB_TEXT_CAP];
        if (h->in_lobby) pub_report(h, SH_MODLOBBY_CODE_FAILED);
        _snprintf_s(line, sizeof line, _TRUNCATE, "This %s's mods could not be downloaded: Snapmap+ ran out of memory. %s Restart DOOM and try again.",
                    pub_thing(h->hook), pub_not_done(h->hook));
        pub_job_free(job);
        pub_drop(line, "no memory for the fetch job");
        return;
    }
    h->job = job;
    h->state = HOLD_FETCHING;
    h->fetch_at = GetTickCount64();
    h->progress_shown = 0;
    if (!g_ops.worker_run(g_ops.context, pub_job_main, job)) {
        h->job = NULL;
        h->state = HOLD_BEGUN;
        pub_job_free(job);
        if (++h->waited > PUB_WORKER_TICKS) {
            char line[PUB_TEXT_CAP];
            if (h->in_lobby) pub_report(h, SH_MODLOBBY_CODE_FAILED);
            _snprintf_s(line, sizeof line, _TRUNCATE, "Snapmap+ is busy with another upload or download. %s Try again in a moment.", pub_not_done(h->hook));
            pub_drop(line, "the worker stayed busy");
        }
        return;
    }
    h->waited = 0;
    pub_logf("MODS: preparing %u content row(s) for '%s'", (unsigned)job->count, h->id && h->id[0] ? h->id : "local map");
}


static void pub_resume(size_t installed);
static char *pub_content_said(void);

/* 1 when every row of `rows` is still a row of the open map (same salt and build). */
static int pub_current_has(const sh_modmanifest_list *rows)
{
    sh_modmanifest_list now;
    int all = 1;
    memset(&now, 0, sizeof now);
    (void)sh_modmanifest_current(&now);
    for (size_t i = 0; all && i < rows->count; i++) {
        int found = 0;
        for (size_t k = 0; k < now.count && !found; k++)
            found = !strcmp(now.rows[k].salt, rows->rows[i].salt) && !_stricmp(now.rows[k].build, rows->rows[i].build);
        all = found;
    }
    sh_modmanifest_list_free(&now);
    return all;
}

/* The open map's content arrived (SH_MODPUB_EDITOR_OPEN): the open map serves it, and the open's one notice is what
 * is still absent, or, when the editor shows the new objects only at the next open, that they are here. */
static void pub_editor_fetched(size_t rows)
{
    pub_hold *h = &g_hold;
    char *said;
    int shown;
    if (!pub_current_has(&h->rows)) {
        pub_log("MODS: the open map's content arrived after the editor left the map; it stays in the content cache");
        pub_hold_free();
        return;
    }
    shown = g_ops.content_refresh ? g_ops.content_refresh(g_ops.context) : -1;
    pub_logf("MODS: the open map's content: %u row(s) asked of the mod store; the open map %s", (unsigned)rows,
             shown == 1 ? "serves what arrived" : shown == 2 ? "shows what arrived when it is opened again"
                        : shown == 0 ? "already served it" : "could not be refreshed");
    pub_hold_free();
    said = pub_content_said();
    if (said) pub_editor_missing(said);
    else if (shown == 2 || shown < 0)
        pub_notice("This map's mod content is here now. It shows when you open the map again.");
    free(said);
}

/* An editor open whose pinned rows stand in for objects (modcache.h) asks the store for them with no question, as the
 * map is open already; its notice waits for the answer (pub_editor_fetched). Returns 1 when the fetch started. */
static int pub_editor_fetch(void)
{
    sh_modmanifest_list now, want;
    int begun = 0;
    if (g_hold.state != HOLD_IDLE || !g_ops.content_complete || !g_ops.worker_run) return 0;
    memset(&now, 0, sizeof now);
    memset(&want, 0, sizeof want);
    (void)sh_modmanifest_current(&now);
    for (size_t i = 0; i < now.count; i++) {
        unsigned mask = 0;
        if (!now.rows[i].pinned || g_ops.content_complete(g_ops.context, &now.rows[i])) continue;
        if (now.rows[i].unavailable && !now.rows[i].unit_count) continue;
        /* what moderation removed or the author published without units is not asked for again */
        if (g_ops.content_causes && g_ops.content_causes(g_ops.context, &now.rows[i], &mask) &&
            mask && !(mask & ~((1u << SH_CACHE_ABSENT_REMOVED) | (1u << SH_CACHE_ABSENT_UNPUBLISHED))))
            continue;
        if (!sh_modmanifest_list_add(&want, &now.rows[i])) break;
    }
    if (want.count) begun = pub_hold_begin(SH_MODPUB_EDITOR_OPEN, NULL, NULL, NULL, "", "", &want, NULL) == 1;
    if (begun) pub_logf("MODS: the open map stands in for objects of %u row(s); asking the mod store for them",
                        (unsigned)g_hold.missing_count);
    sh_modmanifest_list_free(&now);
    sh_modmanifest_list_free(&want);
    return begun;
}

static char *pub_content_said(void);

/* 1 when a pinned row's composition stands in only for content no player can get: every player composes the same
 * stand-ins, the host included (sh_modpub_lobby_host_content), so the joiner plays them. */
static int pub_row_standin_shared(const sh_modmanifest_row *row)
{
    unsigned mask = 0;
    int c;
    if (!g_ops.content_causes || !g_ops.content_causes(g_ops.context, row, &mask) || !mask) return 0;
    for (c = 0; c < 32; c++) if ((mask & (1u << c)) && !sh_modpub_standin_shared(c)) return 0;
    return 1;
}

/* A joiner downloading in the lobby enters the match only with every unit its map names, since stand-ins would differ
 * from the host's served bytes (a fatal mismatch). Returns 1 when the content is whole and the host is told so; else
 * the joiner tells the host it failed and leaves the lobby with one sentence. */
static int pub_joiner_content_whole(pub_hold *h)
{
    char *said;
    int stands_in = 0;
    for (size_t i = 0; i < h->missing_count; i++) {
        const sh_modmanifest_row *row = &h->rows.rows[h->missing[i]];
        if (!row->pinned || !g_ops.content_complete || g_ops.content_complete(g_ops.context, row)) continue;
        if (pub_row_standin_shared(row)) { stands_in = 1; continue; }
        pub_report(h, SH_MODLOBBY_CODE_FAILED);
        /* The composition's own sentence says what is absent and why: "This map is playing without the Tyrant from
         * Eternal Demons, which was removed from the mod store." A joiner does not play it: it leaves. */
        said = pub_content_said();
        {
            static const char lead[] = "This map is playing without ";
            char *line = said && !strncmp(said, lead, sizeof lead - 1)
                       ? sh_textf("You left the lobby: this map cannot be played without %s", said + sizeof lead - 1) : NULL;
            if (!line) {
                free(line);
                line = sh_text("Some of this map's required content could not be prepared, and the match cannot be played "
                               "without it. You left the lobby so the match is not held up; join it again later.");
            }
            if (said) pub_logf("MODS: lobby join: %s", said);
            pub_drop(line ? line : "This map's mod content could not be downloaded. You left the lobby.",
                     "a joiner's units are not all here");
            free(line);
        }
        free(said);
        return 0;
    }
    if (stands_in) {
        /* What no player can get stands in for every player alike: the joiner plays the map, and says so once. */
        said = pub_content_said();
        pub_logf("MODS: lobby join: the map plays with stand-ins every player has: %s",
                 said ? said : "some of its mod content no player can get");
        if (said) pub_notice(said);
        free(said);
        pub_report(h, SH_MODLOBBY_CODE_STANDS_IN);
        return 1;
    }
    pub_report(h, SH_MODLOBBY_CODE_HOLDS);
    return 1;
}

static void pub_finish(void)
{
    pub_hold *h = &g_hold;
    pub_job *job = h->job;
    char *line, *cause = NULL;

    /* A joiner whose download failed tells its host before it leaves the lobby (pub_drop). */
    if (job->failed_index >= 0 && h->in_lobby) pub_report(h, SH_MODLOBBY_CODE_FAILED);
    else if (h->in_lobby && !h->reported) {
        LONG64 ever_bytes = 0;
        pub_job_progress_read(job, NULL, NULL, NULL, &ever_bytes);
        if (ever_bytes > 0) pub_report(h, SH_MODLOBBY_CODE_PROGRESS);
    }
    if (job->failed_index >= 0) {
        /* What cannot be had stands in, so a fetch fails only when it was stopped or memory ran out. */
        char why[96];
        char *reason = sh_reason(SH_REASON_STORE, job->failed_code, NULL, 0);
        _snprintf_s(why, sizeof why, _TRUNCATE, "the fetch of %s returned %d", job->hashes[job->failed_index],
                    job->failed_code);
        line = sh_textf("The mod content of %s could not be prepared: %s. %s", job->names[job->failed_index],
                        reason && reason[0] ? reason : "try again", pub_not_done(h->hook));
        free(reason);
        pub_drop(line ? line : "The map's mod content could not be prepared.", why);
        free(line);
        return;
    }
    if (h->in_lobby && !pub_joiner_content_whole(h)) return;
    for (size_t i = 0; i < h->missing_count; i++) {
        const sh_modmanifest_row *row = &h->rows.rows[h->missing[i]];
        unsigned mask = 0;
        int has_causes, downloaded;
        const char *title;
        free(cause);
        cause = NULL;
        if (pub_row_state(row, pub_thing(h->hook), &cause) == SH_MODPUB_ROW_SERVED) continue;
        has_causes = row->pinned && g_ops.content_causes && g_ops.content_causes(g_ops.context, row, &mask);
        downloaded = !row->pinned ? 1 :
                     g_ops.content_complete ? g_ops.content_complete(g_ops.context, row) :
                     !(row->unavailable || (has_causes && mask != 0));
        title = sh_modmanifest_row_name(row)[0] ? row->name : "The mod";
        if (sh_modmanifest_row_is_stock(row)) {
            const char *detail = has_causes && (mask & (1u << SH_CACHE_ABSENT_GAME)) ?
                "Your DOOM files differ from those required by this map." :
                has_causes && (mask & (1u << SH_CACHE_ABSENT_NOT_IN_STORE)) ?
                "A campaign content manifest is missing from this computer and the mod store." :
                has_causes && (mask & ((1u << SH_CACHE_ABSENT_OFFLINE) | (1u << SH_CACHE_ABSENT_UNREACHABLE))) ?
                "Your DOOM files could not reproduce this map's campaign content, and its original manifest is unavailable offline." : cause;
            line = sh_textf("%s %s", pub_not_done(h->hook), detail && detail[0] ? detail :
                            "The required campaign content could not be prepared from your DOOM files.");
            pub_drop(line ? line : "The campaign content could not be prepared.", "campaign content unavailable");
        } else if (downloaded) {
            line = sh_textf("%s could not be used.%s%s %s",
                            title, cause && cause[0] ? " " : "", pub_s(cause), pub_not_done(h->hook));
            pub_drop(line ? line : "A mod could not be used.", "a fetched row is not served");
        } else {
            if (row->unavailable ||
                (has_causes && (mask & ((1u << SH_CACHE_ABSENT_UNPUBLISHED) | (1u << SH_CACHE_ABSENT_NOT_IN_STORE)))))
                line = sh_textf("%s is not on this computer or in the mod store. %s", title, pub_not_done(h->hook));
            else if (has_causes && (mask & (1u << SH_CACHE_ABSENT_REMOVED)))
                line = sh_textf("%s was removed from the mod store. %s", title, pub_not_done(h->hook));
            else if (cause && cause[0])
                line = sh_textf("%s %s", cause, pub_not_done(h->hook));
            else
                line = sh_textf("%s is not on this computer and could not be downloaded. %s", title,
                                pub_not_done(h->hook));
            pub_drop(line ? line : "A mod is not on this computer and could not be downloaded.",
                     "a row whose content was not downloaded is not served");
        }
        free(line);
        free(cause);
        return;
    }
    free(cause);
    /* The player turned off "Play maps whose mods include scripts": content that arrived with scripts is not played. */
    if (pub_scripts_off(h->hook, &h->rows)) {
        pub_print(SH_MODSCOPE_SCRIPTS_OFF);
        pub_drop(SH_MODSCOPE_SCRIPTS_OFF, "the map's mods include scripts and the player turned scripts off");
        return;
    }
    pub_resume(h->missing_count);
}

/* What the resumed load plays without, in one sentence, said once the load has run: the fetch recorded the store's
 * answer beside the composition and the resumed parse's content step names it, so the hold and the load never say it
 * twice. NULL when nothing is absent; malloc'd. */
static char *pub_content_said(void)
{
    char *said = g_ops.content_notice ? g_ops.content_notice(g_ops.context) : NULL;
    if (said) pub_print(said);
    return said;
}

/* The hold's content is here (fetched into the content cache): the load goes
 * on. `installed` is the number of mods the fetch installed, for the log
 * line. */
static void pub_resume(size_t installed)
{
    pub_hold *h = &g_hold;
    sh_modpub_resume r;
    int ok;
    /* A joiner left the lobby to download (pub_leave_lobby): it joins again,
     * and that join finds the content in the cache; its one notice says
     * so, and what the map will play without. */
    if (h->left_lobby) {
        pub_logf("MODS: the held %s of '%s' installed %u mod(s); the joiner left the lobby to download them",
                 pub_hook_name(h->hook), pub_s(h->id), (unsigned)installed);
        {
            int units = h->units;
            char *said = pub_content_said(), *line;
            pub_hold_free();
            line = said ? sh_textf("%s Join the lobby again to play it.", said) : NULL;
            pub_notice(line ? line : units ? "The map's mod content is here. Join the lobby again to play it."
                                           : "The map's mods are installed. Join the lobby again to play it.");
            free(line);
            free(said);
        }
        return;
    }
    if (h->hook == SH_MODPUB_EDITOR_OPEN) {
        pub_editor_fetched(installed);
        return;
    }
    /* A rawmap hold has no screen of its own; the reopen asks the editor itself. */
    if (h->hook != SH_MODPUB_RAWMAP_LOAD && g_ops.owner_current &&
        !g_ops.owner_current(g_ops.context, h->hook, h->owner, h->extra, h->token)) {
        pub_abandon("the screen that asked for it is gone");
        return;
    }
    if ((h->hook == SH_MODPUB_CACHE_READY || h->hook == SH_MODPUB_CACHE_LOBBY) &&
        (!g_ops.host_matches || !g_ops.host_matches(g_ops.context, h->id, h->revision))) {
        pub_drop("The mods are installed, but the host changed maps while they downloaded. Join the lobby again.",
                 "the lobby host's item differs from the held map");
        return;
    }
    /* A rawmap is activated by its own parse when it opens again; activating
     * now would change what the map that is open serves. */
    if (h->hook != SH_MODPUB_RAWMAP_LOAD) {
        /* Each row through the build that serves it now (the asset rule). */
        if (g_ops.activate) (void)g_ops.activate(g_ops.context, &h->rows);
    }

    memset(&r, 0, sizeof r);
    r.hook = h->hook; r.owner = h->owner; r.extra = h->extra; r.metadata = h->metadata;
    r.text = h->text; r.length = h->length; r.id = h->id; r.revision = h->revision;
    InterlockedExchange(&g_resuming, 1);
    ok = g_ops.resume ? g_ops.resume(g_ops.context, &r) : 0;
    InterlockedExchange(&g_resuming, 0);
    if (!ok) {
        pub_drop("The mods are installed, but the map could not be opened. Open it again.",
                 "the resume did not reach the original");
        return;
    }
    if (pub_is_completion(h->hook)) pub_seen_note(h->id, h->revision, &h->rows);
    if (h->hook == SH_MODPUB_CACHE_READY && g_ops.scope_play)
        g_ops.scope_play(g_ops.context, "lobby join");
    pub_logf("MODS: the held %s of '%s' resumed with %u mod(s) installed", pub_hook_name(h->hook),
             h->id && h->id[0] ? h->id : "local map", (unsigned)installed);
    {
        /* A rawmap opens again on a later editor frame, whose load says its notice (sh_modpublished_poll).
         * A joiner that already reported STANDS_IN said its stand-in notice in pub_joiner_content_whole; drop the
         * duplicate notice the resumed parse queued. */
        int skip_notice = h->hook == SH_MODPUB_RAWMAP_LOAD || h->reported == SH_MODLOBBY_CODE_STANDS_IN;
        char *said = !skip_notice ? pub_content_said() : NULL;
        if (h->reported == SH_MODLOBBY_CODE_STANDS_IN && g_ops.content_drop) g_ops.content_drop(g_ops.context);
        if (h->hook == SH_MODPUB_RAWMAP_LOAD) g_reopen_asked = 1;
        pub_hold_free();
        if (said) pub_notice(said);
        free(said);
    }
}

/* ------------------------------------------------------------ rawmap loads */

static void pub_print(const char *line)
{
    if (g_ops.print) g_ops.print(g_ops.context, line);
}

/* A row's name, the way the refusal names a mod (the salt when the row has
 * no name). Borrowed from the row. */
static const char *pub_row_label(const sh_modmanifest_row *row)
{
    return pub_title(row);
}

/* mode 0: the store lacks them; 1: the store could not be reached. */
static void pub_compose_refusal(char *out, size_t cap, const char *const *mods, size_t count, int mode)
{
    static const char gone[] = ": ";
    static const char lacks[] = " and the mod store does not hold: ";
    const char *head = "This map was not loaded. It needs mods you do not have";
    const char *mid = mode == 0 ? lacks : gone;
    const char *tail = mode == 1 ? ". The mod store could not be reached. Try again, or ask the map's author for its .zip export."
                                 : ". Ask the map's author for its .zip export.";
    char list[PUB_TEXT_CAP];
    size_t room, fixed = strlen(head) + strlen(mid) + strlen(tail);
    if (!out || !cap) return;
    if (cap > PUB_TEXT_CAP) cap = PUB_TEXT_CAP;
    room = cap - 1 > fixed + 1 ? cap - 1 - fixed : 1;
    if (room > sizeof list) room = sizeof list;
    pub_names_line(list, room, mods, count);
    _snprintf_s(out, cap, _TRUNCATE, "%s%s%s%s", head, mid, list, tail);
}

void sh_modpublished_compose_refusal(char *out, size_t cap, const char *const *mods, size_t count, int unreachable)
{
    pub_compose_refusal(out, cap, mods, count, unreachable ? 1 : 0);
}

/* "<head><mods joined by ", "><tail>", every name whole (malloc'd). */
static char *pub_join(const char *head, const char *const *mods, size_t count, const char *tail)
{
    size_t i, n = strlen(head) + strlen(tail) + 1;
    char *out;
    for (i = 0; i < count; i++) n += strlen(mods[i]) + 2;
    if (!(out = (char *)malloc(n))) return NULL;
    strcpy_s(out, n, head);
    for (i = 0; i < count; i++) {
        if (i) strcat_s(out, n, ", ");
        strcat_s(out, n, mods[i]);
    }
    strcat_s(out, n, tail);
    return out;
}

size_t sh_modpub_rawmap_missing(const char *text, size_t length, sh_modmanifest_list *rows)
{
    unsigned rejected = 0;
    size_t missing;
    if (!rows) return 0;
    memset(rows, 0, sizeof(*rows));
    if (!g_ops_set || !text || !length) return 0;
    sh_modmanifest_read(text, length, rows, &rejected);
    /* A pinned row's units are fetched into the content cache only when the cache knows the row, so a rawmap's rows
     * are noted here, before its hold, as a load notes them before they resolve. */
    sh_modmanifest_restore_editor_pins(rows);
    sh_modmanifest_content_for(text, length, rows);
    missing = 0;
    for (size_t i = 0; i < rows->count; i++)
        if (!pub_row_served(&rows->rows[i])) missing++;
    return missing;
}

int sh_modpub_rawmap_scripts_off(const sh_modmanifest_list *rows)
{
    if (!g_ops_set || !pub_scripts_off(SH_MODPUB_RAWMAP_LOAD, rows)) return 0;
    pub_logf("MODS: rawmap load: the map's mods include scripts and the player turned scripts off; it is not opened");
    return 1;
}

/* One row's refusal notice: the asset rule's sentence, what did not happen,
 * and where the mod can come from. It replaces the composed notice only when
 * it fits the game's dialog (the composed one always does). */
static void pub_single_notice(char *notice, size_t cap, const char *cause, int hook, int unreachable)
{
    char *text = sh_textf("%s %s %s", cause, pub_not_done(hook),
                          unreachable ? "The mod store could not be reached; try again, or ask its author for the .zip export."
                                      : "Ask its author for the .zip export.");
    if (text && strlen(text) < cap && strlen(text) < PUB_TEXT_CAP) strcpy_s(notice, cap, text);
    free(text);
}

/* The refusal: the notice, and one console line naming every mod. */
static void pub_rawmap_refuse(int hook, const char *source, const sh_modmanifest_row *const *rows,
                              size_t count, int unreachable, const char *why)
{
    char notice[PUB_TEXT_CAP], *line, *head;
    const char **labels = calloc(count ? count : 1, sizeof(*labels));
    const char *bare = "This map was not loaded: it needs mods you do not have, and Snapmap+ ran out of memory naming them. "
                       "Restart DOOM and open it again.";
    char *single = NULL;
    /* The asset rule's sentence for each row first; one row's sentence is
     * also the notice. */
    for (size_t i = 0; i < count; i++) {
        char *cause = NULL;
        (void)pub_row_state(rows[i], pub_thing(hook), &cause);
        if (cause && cause[0]) {
            pub_print(cause);
            if (count == 1 && !single) { single = cause; cause = NULL; }
        }
        free(cause);
    }
    if (!labels) {
        free(single);
        if (g_hold.state != HOLD_IDLE) pub_drop(bare, why);
        else pub_notice(bare);
        return;
    }
    for (size_t i = 0; i < count; i++) labels[i] = pub_row_label(rows[i]);
    {
        head = sh_textf("Rawmap %s was not loaded: it needs ", source && source[0] ? source : "map");
        line = head ? pub_join(head, labels, count, unreachable
            ? ", which you do not have, and the mod store could not be reached. Try again, or ask the map's author "
              "for its .zip export, which carries the mods."
            : ", which you do not have and the mod store does not hold. Ask the map's author for its .zip export, "
              "which carries the mods.") : NULL;
        free(head);
        sh_modpublished_compose_refusal(notice, sizeof notice, labels, count, unreachable);
    }
    if (single) pub_single_notice(notice, sizeof notice, single, hook, unreachable);
    free((void *)labels);
    free(single);
    if (line) {
        pub_print(line);
        pub_logf("MODS: %s", line);
        free(line);
    }
    if (g_hold.state != HOLD_IDLE) pub_drop(notice, why);
    else pub_notice(notice);
}

int sh_modpub_rawmap_hold(const sh_modmanifest_list *rows, const char *source)
{
    const char *name = pub_s(source);
    int begun;
    if (!rows || !rows->count) return 0;
    if (!g_ops_set || !pub_on_main()) {
        const sh_modmanifest_row **missing = calloc(rows->count, sizeof(*missing));
        size_t n = 0;
        if (missing) {
            for (size_t i = 0; i < rows->count; i++)
                if (!pub_row_served(&rows->rows[i])) missing[n++] = &rows->rows[i];
            if (n) pub_rawmap_refuse(SH_MODPUB_RAWMAP_LOAD, name, missing, n, 0, "the rawmap gate is unavailable here");
            free((void *)missing);
        }
        return -1;
    }
    begun = pub_hold_begin(SH_MODPUB_RAWMAP_LOAD, NULL, NULL, NULL, name, "", rows, NULL);
    if (begun == 0) return 0;
    if (begun < 0) {
        pub_notice("This map was not loaded: Snapmap+ ran out of memory preparing its mods. Restart DOOM and open it again.");
        return -1;
    }
    pub_logf("MODS: rawmap '%s' needs %u missing mod(s) (%llu bytes)", name, (unsigned)g_hold.missing_count,
             g_hold.missing_bytes);
    return 1;
}

/* ------------------------------------------------------------ local rows */

/* Rows that name no unit and that nothing here serves: a local row follows its author's folder, so no store has its
 * content. A row whose content is missing stands in, so one reaches this hold only when it places nothing (a mod used
 * map-wide) or when its stand-ins could not be written: the first goes on without the mod with one sentence, and the
 * second (placed objects the engine's palette would miss fatally) is refused with what to do. */
static void pub_hold_local(void)
{
    pub_hold *h = &g_hold;
    char *without = NULL, *line;
    size_t i, n = 0, places = 0;
    for (i = 0; i < h->missing_count; i++) {
        const sh_modmanifest_row *row = &h->rows.rows[h->missing[i]];
        if (row->pinned) continue;
        if (pub_row_places(row)) { places++; continue; }
        (void)sh_text_set(&without, "%s%s%s", without ? without : "", without ? " and " : "", pub_title(row));
        n++;
    }
    if (!places) {
        line = n ? sh_textf(strcmp(pub_thing(h->hook), "prefab") ? "This map is playing without %s, which %s not on this "
                                                                    "computer."
                                                                  : "This prefab is placed without %s, which %s not on "
                                                                    "this computer.",
                            without ? without : "a mod", n > 1 ? "are" : "is")
                   : NULL;
        pub_logf("MODS: the held %s goes on without %u mod(s) it uses map-wide that are not on this computer",
                 pub_hook_name(h->hook), (unsigned)n);
        free(without);
        pub_resume(0);
        if (line) { pub_print(line); pub_notice(line); }
        free(line);
        return;
    }
    free(without);
    pub_drop("This map was not loaded: Snapmap+ could not write the stand-ins for its mod content that is not on this "
             "computer. Free some disk space, then open it again.",
             "a local row places objects and its stand-ins could not be made");
}

/* A joiner downloading in the lobby follows its lobby. Asked to load before its content is here
 * (sh_modpub_joiner_start_held), it leaves, keeps downloading and is told to join again; out of the lobby, or in a
 * lobby on another map, the download stops and what it fetched stays in the cache's partial files. Returns 1 when
 * the hold ended or changed. */
static int pub_lobby_check(pub_hold *h)
{
    int where = pub_joiner_place(h->id, h->revision);
    /* The start byte and the disband can arrive between two main-thread polls. Only the
     * lobby that still owns this hold can ask the player to leave and keep downloading. */
    if (where != SH_MODPUB_LOBBY_SAME) {
        int hook = h->hook;
        pub_progress_hide(h);
        if (where == SH_MODPUB_LOBBY_GONE) {
            if (g_ops.drop_ui) g_ops.drop_ui(g_ops.context, hook, h->owner);
            pub_abandon("the party left the lobby");
            pub_launch_refused(hook);
            pub_notice("You are no longer in the lobby, so this map's mod content stopped downloading. It continues from "
                       "where it stopped the next time you join.");
        } else {
            pub_abandon("the lobby selected another map");
        }
        return 1;
    }
    if (h->start_held) {
        unsigned long long rem = h->missing_bytes;
        if (h->job) {
            LONG64 done = 0, total = 0;
            pub_job_progress_read(h->job, NULL, &done, &total, NULL);
            if (total > 0) rem = total > done ? (unsigned long long)(total - done) : 0;
        }
        char amount[24], suffix[40] = "";
        if (rem) {
            const char *unit = pub_quantity(amount, sizeof amount, rem);
            _snprintf_s(suffix, sizeof suffix, _TRUNCATE, " (%s %s)", amount, unit);
        }
        char *said = sh_textf("The host started the match before this map's mod content was here, so you left the lobby. "
                              "It keeps downloading%s; join the lobby again when it is done.", suffix);
        h->in_lobby = 0;
        h->start_held = 0;
        pub_leave_lobby(h, h->hook, h->owner);
        if (said) pub_notice(said);
        free(said);
        return 1;
    }
    return 0;
}

int sh_modpub_joiner_start_held(void)
{
    pub_hold *h = &g_hold;
    if (!g_ops_set || h->state == HOLD_IDLE || !h->in_lobby) return 0;
    if (!h->start_held) pub_log("MODS: the lobby asked this joiner to load before its map's content was here; it leaves");
    h->start_held = 1;
    return 1;
}

int sh_modpub_lobby_map_modded(const char *item, const char *revision)
{
    pub_seen *seen;
    if (!item || !item[0] || !revision) return 0;
    seen = pub_seen_find(item, revision);
    return seen && seen->rows.count > 0;
}

int sh_modpub_lobby_replay(void)
{
    if (!g_ops.lobby_state) return 0;
    for (unsigned i = 0; i < PUB_SEEN_MAX; i++) {
        pub_seen *s = &g_seen[i];
        if (s->id && s->rows.count &&
            g_ops.lobby_state(g_ops.context, s->id, s->revision) == SH_MODPUB_LOBBY_SAME &&
            pub_current_is(&s->rows)) return 1;
    }
    return 0;
}

int sh_modpub_standin_shared(int cause)
{
    return cause == SH_CACHE_ABSENT_REMOVED || cause == SH_CACHE_ABSENT_NOT_IN_STORE ||
           cause == SH_CACHE_ABSENT_GAME || cause == SH_CACHE_ABSENT_UNPUBLISHED;
}

/* The causes a start waits for, most actionable first, and what the host is told for each (%s: the mods). A cause
 * not listed (none recorded, a local row's) has the last sentence. */
static const struct { int cause; const char *text; } PUB_HOST_HOLDS[] = {
    { SH_CACHE_ABSENT_UNREACHABLE, "This map cannot be hosted yet: the mod store could not be reached for %s. Try again "
                                   "when it can be reached." },
    { SH_CACHE_ABSENT_OFFLINE,     "This map cannot be hosted yet: %s is not on this computer. Connect to the internet "
                                   "and open the map once to get it, then host it." },
    { SH_CACHE_ABSENT_DISK,        "This map cannot be hosted yet: there is not enough free disk space for %s. Free some "
                                   "space, then host it." },
    { SH_CACHE_ABSENT_NEWER,       "This map cannot be hosted: %s needs a newer Snapmap+. Run the Snapmap+ installer to "
                                   "update, then host it." },
    { 0,                           "This map cannot be hosted yet: some of its mod content (%s) is not on this computer. "
                                   "Open the map once online to get it, then host it." },
};

int sh_modpub_lobby_host_content(const char *item, const char *revision, char *out, size_t cap)
{
    pub_seen *seen;
    char names[160] = "";
    size_t i, n = 0, worst = sizeof PUB_HOST_HOLDS / sizeof PUB_HOST_HOLDS[0];
    int shared = 0;
    if (out && cap) out[0] = 0;
    if (!item || !item[0] || !revision || !(seen = pub_seen_find(item, revision))) return SH_MODPUB_HOST_WHOLE;
    for (i = 0; i < seen->rows.count; i++) {
        const sh_modmanifest_row *row = &seen->rows.rows[i];
        unsigned mask = 0;
        size_t k;
        int c, held = 0;
        if (!row->pinned || !g_ops.content_complete || g_ops.content_complete(g_ops.context, row)) continue;
        /* A row standing in: which causes. One that no player can get is shared; any other holds the start. */
        if (!g_ops.content_causes || !g_ops.content_causes(g_ops.context, row, &mask) || !mask) mask = 1u;   /* not known */
        for (c = 0; c < 32; c++) {
            if (!(mask & (1u << c)) || sh_modpub_standin_shared(c)) continue;
            held = 1;
            for (k = 0; k + 1 < sizeof PUB_HOST_HOLDS / sizeof PUB_HOST_HOLDS[0] && PUB_HOST_HOLDS[k].cause != c; k++) {}
            if (k < worst) worst = k;
        }
        if (!held) { shared = 1; continue; }
        if (n++ < 3) {
            const char *label = pub_row_label(row);
            strncat_s(names, sizeof names, n > 1 ? (n == 3 ? " and " : ", ") : "", _TRUNCATE);
            strncat_s(names, sizeof names, label && label[0] ? label : "a mod", _TRUNCATE);
        }
    }
    if (!n) return shared ? SH_MODPUB_HOST_SHARED : SH_MODPUB_HOST_WHOLE;
    if (n > 3) strncat_s(names, sizeof names, " and more", _TRUNCATE);
    if (out && cap) _snprintf_s(out, cap, _TRUNCATE, PUB_HOST_HOLDS[worst].text, names);
    return SH_MODPUB_HOST_REFUSED;
}

/* An untaken parse waits for the editor to show its map (idle time and polls both counted): an editor open's screen
 * comes up after its parse, while the hub's read of a map after its play is never shown in the editor. */
#define PUB_OPEN_IDLE_MS    4000u
#define PUB_OPEN_IDLE_POLLS 120u

static void pub_open_owed_poll(void)
{
    int shows = g_ops.editor_open ? g_ops.editor_open(g_ops.context) : -1;
    ULONGLONG now;
    if (shows != 0) {
        /* The editor shows the map (or that cannot be told: it is taken as the editor's). */
        g_open_owed = 0;
#ifndef SH_MODPUBLISHED_PURE
        if (shows > 0 && g_editor_upgrade) sh_editor_toast("Snapmap+", g_editor_upgrade);
#endif
        sh_modpublished_editor_upgrade(NULL);
        if (!g_reopen_asked && pub_editor_fetch()) {
            /* The open's notice is the store's answer (pub_editor_fetched). */
        } else if (g_ops.content_notice) {
            /* An editor open composed stand-ins (modcache.h) and nothing could be asked: its one notice. */
            char *said = g_ops.content_notice(g_ops.context);
            if (said) pub_editor_missing(said);
            free(said);
        }
        g_reopen_asked = 0;
        return;
    }
    if (g_ops.busy && g_ops.busy(g_ops.context) == 1) {   /* a load or Play: the wait starts again after it */
        g_open_idle_polls = 0;
        g_open_idle_since = 0;
        return;
    }
    now = GetTickCount64();
    if (!g_open_idle_since) g_open_idle_since = now;
    g_open_idle_polls++;
    if (g_open_idle_polls < PUB_OPEN_IDLE_POLLS || now - g_open_idle_since < PUB_OPEN_IDLE_MS) return;
    sh_modpublished_editor_upgrade(NULL);
    /* Not the editor's: the hub read a map after its play (the lobby, RECOMMEND MAP); it says nothing there. */
    g_open_owed = 0;
    g_reopen_asked = 0;
    if (g_ops.content_drop) g_ops.content_drop(g_ops.context);
    pub_log("MODS: a map read outside the editor (the hub after a play) says nothing and asks nothing");
}

static void pub_cold_poll(void)
{
    int where;
    if (!g_cold.waiting) return;
    where = pub_joiner_place(g_cold.id, g_cold.revision);
    if (where == SH_MODPUB_LOBBY_SAME) return;
    pub_logf("MODS: lobby map '%s' read wait cleared: %s", g_cold.id[0] ? g_cold.id : "?",
             where == SH_MODPUB_LOBBY_GONE ? "no longer a peer in the lobby" : "the lobby selected another map");
    pub_cold_clear(1);
    /* A read owns its spinner only. Promotion can already have opened a host scope. */
}

static void pub_apply_lobby_migrated(void)
{
    pub_hold *h = &g_hold;
    /* Native SetupMapInfo cancels screen+0x1E8 on BecomeHost and returns without hide_progress when the map's
     * history record is already cached (e.g. second load). Clear any pre-migration joiner wait spinner first. */
    if (g_cold.waiting) {
        pub_cold_clear(1);
        pub_launch_refused(SH_MODPUB_CACHE_LOBBY);
    } else if ((h->state == HOLD_IDLE || pub_is_joiner(h->hook)) && g_ops.progress) {
        g_ops.progress(g_ops.context, SH_MODPUB_CACHE_READY, NULL, NULL);
    }
    if (h->state != HOLD_IDLE && !h->left_lobby && pub_is_joiner(h->hook))
        (void)pub_lobby_check(h);
}

void sh_modpub_lobby_migrated(void)
{
    if (!g_ops_set) return;
    if (pub_on_main()) {
        InterlockedExchange(&g_migrated_due, 0);
        pub_apply_lobby_migrated();
        return;
    }
    InterlockedExchange(&g_migrated_due, 1);
}

void sh_modpublished_poll(void)
{
    pub_hold *h = &g_hold;
    g_frame++;
    if (!g_ops_set) return;
    /* A parse no gate took in its frame was the editor's: its held cause
     * sentences are said now, once. */
    if (g_notes_held && g_notes_frame != g_frame && pub_on_main()) {
        char *refusal = NULL;
        int refused = sh_modmanifest_load_refusal(&refusal);
        g_notes_held = 0;
        (void)sh_modmanifest_load_notes_flush(1);
        /* The editor cannot open the map: the player is told why, in words,
         * and the engine's own "damaged" notice for the same failed load is
         * dismissed: the map is sound. */
        if (refused && refusal) {
            if (g_ops.refused_load) g_ops.refused_load(g_ops.context);
            pub_notice(refusal);
            g_open_owed = 0;
            g_reopen_asked = 0;
        } else {
            /* The editor's open, once the editor shows the map (pub_open_owed_poll): a read it never shows is the
             * hub's (a map read after its play) and says nothing. */
            g_open_owed = 1;
            g_open_idle_polls = 0;
            g_open_idle_since = 0;
        }
        free(refusal);
    }
    if (g_open_owed && pub_on_main()) pub_open_owed_poll();
    if (h->state == HOLD_IDLE && !g_cold.waiting && !InterlockedCompareExchange(&g_migrated_due, 0, 0) &&
        !g_notice && !g_notice_ticket && !g_orphans) return;
    if (!pub_on_main()) return;
    if (InterlockedExchange(&g_migrated_due, 0)) pub_apply_lobby_migrated();
    pub_cold_poll();
    pub_orphans_retire();

    switch (h->state) {
    case HOLD_BEGUN:
        if (!h->left_lobby && pub_is_joiner(h->hook) && pub_lobby_check(h)) break;
        if (!h->units) { pub_hold_local(); break; }
        /* A joiner downloads in the lobby: it does not answer the host's map check until the content is here, so
         * the host's start waits for it (modlobby.h); CODE_PROGRESS is sent once the fetch starts. */
        if (pub_left_screen(h)) break;
        if (!h->job) pub_start_fetch();
        break;
    case HOLD_FETCHING: {
        pub_job *job = h->job;
        if (h->in_lobby && pub_lobby_check(h)) break;
        if (pub_left_screen(h)) break;
        if (!InterlockedCompareExchange(&job->done, 0, 0)) {
            pub_progress_step(h, job);
            break;
        }
        pub_progress_hide(h);
        pub_finish();
        break;
    }
    default:
        break;
    }
    pub_poll_notice();
}

/* ------------------------------------------------------------ tests */
#ifdef SH_MODPUBLISHED_TESTING
void sh_modpub_test_set_ops(const sh_modpub_ops *ops)
{
    if (ops) { g_ops = *ops; g_ops_set = 1; sh_modmanifest_set_substitute(sh_modpub_editor_substitute); }
    else { memset(&g_ops, 0, sizeof g_ops); g_ops_set = 0; }
}
void sh_modpub_test_set_read_sites(const void *offline_return, const void *online_return)
{
    g_read_offline_return = offline_return;
    g_read_online_return = online_return;
}
void sh_modpub_test_reset(void)
{
    pub_hold_free();
    while (g_orphans) {
        pub_job *job = g_orphans;
        while (!InterlockedCompareExchange(&job->done, 0, 0)) Sleep(1);
        g_orphans = job->next;
        pub_job_free(job);
    }
    pub_record_clear(&g_record);
    for (unsigned i = 0; i < PUB_SEEN_MAX; i++) pub_seen_clear(&g_seen[i]);
    g_next_seen = 0;
    memset(&g_cold, 0, sizeof g_cold);
    InterlockedExchange(&g_migrated_due, 0);
    pub_notice_clear(); g_notice_ticket = 0; g_notice_waited = 0;
    g_missing_context = 0;
    sh_modpublished_editor_upgrade(NULL);
    free(g_pass_notice); g_pass_notice = NULL;
    InterlockedExchange(&g_resuming, 0);
    g_reopen_asked = 0;
    g_open_owed = 0; g_open_idle_polls = 0; g_open_idle_since = 0;
}
int sh_modpub_test_state(void) { return g_hold.state; }
const char *sh_modpub_test_notice(void) { return g_notice ? g_notice : ""; }
#endif

/* Engine binding: everything below binds the seam to DOOM build 13954591 (offsets equal on both renderers, addresses
 * not). Every engine read and call is SEH-guarded and a failed bind installs nothing; the byte checks are in
 * modpub_sites.c (sh_modpub_check_sites). */
#ifndef SH_MODPUBLISHED_PURE
#include "signatures.h"
#include "hook.h"
#include "backend_log.h"
#include "engine_globals.h"
#include "engine_dialog.h"
#include "../fault_shield/load_screen_stop.h"
#include "../fault_shield/recovery.h"   /* shield_note_refused_load: a map the editor cannot open is sound */
#include "modserve.h"
#include "modlibrary.h"
#include "modscope.h"      /* sh_modscope_launch: a hub launch's listing */
#include "process_heap_scope.h"
#include "rawmap.h"     /* sh_rawmap_reopen_after_mods: a rawmap hold's resume */
#include "commands.h"   /* sh_printf: the rawmap refusal's console line */
#include "script/script_store.h"   /* sh_script_store_note_launch: the launched map's store.map identity */

#define ENG_METADATA_SIZE  0x588   /* idPublishedMapModel; the selection record allocates 0x590 with its prefix */
#define ENG_MAP_SIZE       0x800   /* idSnapMap: 0x770 on every native caller's stack */
#define ENG_STRING_SIZE    0x40    /* idStr is 0x30; native frames reserve 0x30 */
#define ENG_DIALOG_PARAMS  0xB0    /* OnSnapPlay's ClearDialog block, rsp+0x20 .. rsp+0xD0 */
#define ENG_MGR_PROGRESS   0xA38   /* manager: the progress widget */
#define ENG_LOBBY_ITEM     0x550   /* lobby launch parameters: item id idStr */
#define ENG_LOBBY_REVISION 0x600   /* lobby launch parameters: revision idStr */
#define ENG_SHELL_MANAGER  0x18    /* shell: the menu manager */
#define ENG_MODEL_KEY      0x10    /* localSavedModel: the field LaunchLocal's caller reads the map by */

typedef void (*eng_completion_fn)(void *, void *, const void *, void *);
typedef unsigned char (*eng_cache_lobby_fn)(void *, const void *, const void *);
typedef void (*eng_local_fn)(void *, void *, void *);
typedef void *(*eng_read_fn)(void *, const char *, const char *, void *, void *);
typedef void *(*eng_copy_fn)(void *, const void *);
typedef void (*eng_destroy_fn)(void *);
typedef void *(*eng_ctor_fn)(void *);
typedef int (*eng_parse_fn)(const char *, void *);
typedef void *(*eng_get_fn)(void);
typedef void *(*eng_new_fn)(size_t);
typedef void *(*eng_idstr_ctor_fn)(void *, const char *);
typedef void (*eng_object_fn)(void *);
typedef void (*eng_show_fn)(void *, void *);
typedef void (*eng_clear_fn)(void *, void *);
typedef void (*eng_fail_fn)(void *, void *, int);
typedef unsigned long long (*eng_lobby_launch_fn)(void *, unsigned char);
typedef void (*eng_offline_launch_fn)(void *, const void *, void *);

#define ENG_FEED_PLAY_ACTION 3     /* the feed completion's action int: 1 details, 2 author, 3 play */

enum { ENG_ON_SNAP, ENG_BROWSER, ENG_READY, ENG_LOBBY, ENG_LOCAL, ENG_FEED, ENG_LOBBY_LAUNCH, ENG_OFFLINE_LAUNCH,
       ENG_BROWSER_ERROR, ENG_HOOKS };
static const char *const ENG_HOOK_NAMES[ENG_HOOKS] = {
    "PublishedOnSnapPlayDone", "PublishedBrowserPlayDone", "PublishedMapCacheReady",
    "CacheMapForLobby", "LaunchLocalSnapMapForOfflinePlay", "PublishedFeedPlayDone",
    "PublishedMapLobbyLaunch", "PublishedMapOfflineLaunch", "SnapBrowserActionError" };

static struct {
    const uint8_t *site[ENG_HOOKS];
    void *original[ENG_HOOKS];
    sh_process_heap_api heap;
    eng_copy_fn metadata_copy;
    eng_destroy_fn metadata_destroy;
    eng_ctor_fn map_ctor;
    eng_destroy_fn map_dtor;
    eng_parse_fn parse;                  /* the DeserializeFromJson entry: our detour runs */
    DWORD *main_thread;
    void **shell_slot, **session_slot;
    size_t slot_lobby, slot_parameters;
    const uint8_t *snap_params;          /* the 16-byte head of OnSnapPlay's dialog block */
    const char *snap_source;
    eng_clear_fn clear_dialog;
    eng_object_fn browser_flag, hide_progress;
    eng_get_fn system;
    eng_idstr_ctor_fn idstr_ctor;
    eng_object_fn idstr_dtor;
    eng_show_fn show_wait;
    const char *wait_text;
    eng_new_fn op_new;
    void *vft_ok, *vft_fail, *ready_fn, *fail_fn;
    size_t slot_leave;                   /* the session's leave-lobby slot, as fail_fn calls it; 0 when unproven */
    eng_read_fn read;
    volatile LONG ready;
} g_eng;

static const uint8_t *eng_site(const sig_result *results, size_t count, const uint8_t *base, const char *name)
{
    const uint8_t *site = NULL;
    for (size_t i = 0; i < count; i++) if (results[i].name && !strcmp(results[i].name, name)) {
        if (site || results[i].status != SIG_OK || !results[i].addr ||
            results[i].addr != (uintptr_t)base + results[i].rva) return NULL;
        site = (const uint8_t *)results[i].addr;
    }
    return site;
}

static void *eng_vslot(void *object, size_t offset)
{
    return (*(void ***)object)[offset / sizeof(void *)];
}

/* A native idStr's text, whole (malloc'd): length at +8, data at +0x10.
 * NULL when it does not read. */
static char *eng_string(const void *s)
{
    char *out = NULL;
    if (!s) return NULL;
    __try {
        int length = *(const int *)((const uint8_t *)s + 8);
        const char *data = *(const char *const *)((const uint8_t *)s + 0x10);
        if (length < 0 || (length && !data)) return NULL;
        if ((out = (char *)malloc((size_t)length + 1)) == NULL) return NULL;
        if (length) memcpy(out, data, (size_t)length);
        out[length] = 0;
        return out;
    } __except (EXCEPTION_EXECUTE_HANDLER) { free(out); return NULL; }
}

/* The shell's menu manager, the one every published-map screen belongs to. */
static void *eng_shell_manager(void)
{
    __try {
        void *shell = g_eng.shell_slot ? *g_eng.shell_slot : NULL;
        return shell ? *(void **)((uint8_t *)shell + ENG_SHELL_MANAGER) : NULL;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return NULL; }
}

/* The manager's current screen id plus one (0: unknown). */
static unsigned long long eng_screen_token(void)
{
    void *manager = eng_shell_manager();
    if (!manager) return 0;
    __try { return (unsigned long long)(unsigned)*(const int *)((const uint8_t *)manager + 0x08) + 1; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

static void *eng_manager_of(int hook, void *owner)
{
    if (!owner) return NULL;
    /* The feed widget reaches its manager through its screen; the shell's
     * manager is that manager. */
    if (hook == SH_MODPUB_FEED_PLAY) return eng_shell_manager();
    if (hook != SH_MODPUB_BROWSER_PLAY) return owner;
    __try { return *(void **)((uint8_t *)owner + 0x10); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return NULL; }
}

/* ------------------------------------------------------------ ops */

static void eng_log(void *c, const char *line) { (void)c; backend_log(line); }

static int eng_on_main(void *c)
{
    (void)c;
    __try { return g_eng.main_thread && *g_eng.main_thread && *g_eng.main_thread == GetCurrentThreadId(); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

static int eng_row_state(void *c, const sh_modmanifest_row *row, const char *subject, char **cause)
{ (void)c; return sh_modserve_row_served_for(row, subject, cause); }
static int eng_rescan(void *c) { (void)c; return sh_modserve_index_rescan(); }
static int eng_activate(void *c, const sh_modmanifest_list *rows) { (void)c; return sh_modmanifest_activate(rows); }
static int eng_can_ask(void *c) { (void)c; return sh_engine_dialog_can_ask(); }

/* 1 while the editor shows a map, as the Mods tab's tick reads it (its screen over its edit: modui.h map_info), 0 not,
 * -1 unknown. The edit and the session byte alone are not enough: both outlive the editor. */
static int eng_editor_open(void *c) { (void)c; return sh_modscope_editor_shows_map(); }
static int eng_busy(void *c) { (void)c; return sh_modscope_game_busy(); }

/* idMenuManager_Shell: the current screen +0x8, the next +0xC, the shell state +0x910 (SHELL_SCREEN, SHELL_STATE;
 * the same on both renderers). One token for a settled screen, -1 while it moves, 0 unknown. */
static long long eng_screen(void *c)
{
    void *manager = eng_shell_manager();
    (void)c;
    if (!manager) return 0;
    __try {
        int current = *(const volatile int *)((const uint8_t *)manager + 0x08);
        int next = *(const volatile int *)((const uint8_t *)manager + 0x0C);
        int state = *(const volatile int *)((const uint8_t *)manager + 0x910);
        if (next != current) return -1;
        return ((long long)(unsigned)(state + 1) << 32) | (unsigned)(current + 1);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
static int eng_ask(void *c, unsigned gdm, unsigned set, const char *text) { (void)c; return sh_engine_dialog_ask(gdm, set, text); }
static int eng_poll(void *c, int ticket) { (void)c; return sh_engine_dialog_poll(ticket); }
static void eng_release(void *c, int ticket) { (void)c; sh_engine_dialog_release(ticket); }
/* One job at a time: modnet_job_start refuses a second while one runs, which
 * is the contract the hold expects (a newer hold cancels the older job first). */
static struct { void (*job)(void *); void *ctx; } g_eng_shim;
static int eng_shim_run(void *context, const modnet_io *io)
{
    (void)context; (void)io;
    if (g_eng_shim.job) g_eng_shim.job(g_eng_shim.ctx);
    return 0;
}
static int eng_worker_run(void *c, void (*job)(void *), void *ctx)
{
    (void)c;
    if (modnet_job_busy(NULL, 0)) return 0;
    g_eng_shim.job = job; g_eng_shim.ctx = ctx;
    return modnet_job_start("published-map fetch", eng_shim_run, NULL, NULL, NULL, NULL) == 1;
}

static int eng_fetch_many(void *c, const char (*hashes)[65], size_t count,
                          sh_modpub_progress_fn progress, volatile int *cancel)
{
    modnet_io io = {(volatile long *)cancel, (modnet_progress_fn)progress};
    (void)c;
    return sh_cache_prepare_rows(hashes, count, &io);
}

/* A row's units into the content cache, composed (modcache.h): what cannot be had stands in. Worker thread. */
static int eng_fetch_for(void *c, const sh_modmanifest_row *row, sh_modpub_progress_fn progress, volatile int *cancel)
{
    modnet_io io;
    int rc;
    (void)c;
    memset(&io, 0, sizeof io);
    io.cancel = (volatile long *)cancel;
    io.progress = (modnet_progress_fn)progress;
    if (!sh_cache_row_known(row->build)) {
        pub_logf("MODS: the content of %s is not known to the content cache", pub_title(row));
        return 0;   /* nothing to fetch: the load stands in for it */
    }
    rc = sh_cache_prepare(row->build, &io);
    if (rc) pub_logf("MODS: the content of %s could not be prepared (%d)", pub_title(row), rc);
    return rc == MODNET_E_CANCELLED || rc == MODNET_E_NOMEM ? rc : 0;
}

/* A deep copy through the copy constructor the selection record uses, inside
 * process heap 0 so its strings and lists outlive the read that made it. */
static void *eng_metadata_copy(void *c, const void *metadata)
{
    sh_process_heap_scope scope;
    uint8_t *copy = NULL;
    int constructed = 0;
    (void)c;
    if (!metadata || !sh_process_heap_enter(&g_eng.heap, &scope)) return NULL;
    __try {
        copy = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, ENG_METADATA_SIZE);
        if (copy) { g_eng.metadata_copy(copy, metadata); constructed = 1; }
    } __except (EXCEPTION_EXECUTE_HANDLER) { constructed = 0; }
    if (!sh_process_heap_leave(&scope)) {
        /* Never run another native destructor on an unknown heap stack. */
        backend_log("MODS: the heap scope could not be restored after a metadata copy");
        return NULL;
    }
    if (!constructed) { if (copy) HeapFree(GetProcessHeap(), 0, copy); return NULL; }
    return copy;
}

static void eng_metadata_free(void *c, void *copy)
{
    sh_process_heap_scope scope;
    (void)c;
    if (!copy) return;
    if (!sh_process_heap_enter(&g_eng.heap, &scope)) {
        backend_log("MODS: a retained published-map metadata copy was leaked (heap scope unavailable)");
        return;
    }
    __try { g_eng.metadata_destroy(copy); }
    __except (EXCEPTION_EXECUTE_HANDLER) { backend_log("MODS: a retained metadata destructor faulted"); }
    HeapFree(GetProcessHeap(), 0, copy);
    (void)sh_process_heap_leave(&scope);
}

static int eng_metadata_ids(void *c, const void *metadata, char **id, char **rev)
{
    (void)c;
    *id = metadata ? eng_string(metadata) : NULL;
    *rev = metadata ? eng_string((const uint8_t *)metadata + 0x30) : NULL;
    return *id && *rev;
}

static unsigned long long eng_hold_token(void *c, int hook, void *owner, const void *extra)
{
    (void)c; (void)owner;
    /* A feed widget or a launch boundary resumes into the screen it was held
     * on: the widget lives in that screen, the lobby launch reads the
     * history record the completion pushed from it. */
    if (hook == SH_MODPUB_FEED_PLAY || hook == SH_MODPUB_LOBBY_LAUNCH || hook == SH_MODPUB_BROWSER_PLAY)
        return eng_screen_token();   /* a browser play resumes only into the browser it was held on */
    if (hook != SH_MODPUB_LOCAL_OFFLINE || !extra) return 0;
    __try { return *(const unsigned long long *)((const uint8_t *)extra + ENG_MODEL_KEY); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

static int eng_owner_current(void *c, int hook, void *owner, const void *extra, unsigned long long token)
{
    void *manager = eng_manager_of(hook, owner);
    if (!eng_on_main(c) || !manager) return 0;
    __try {
        void *shell = g_eng.shell_slot ? *g_eng.shell_slot : NULL;
        if (!shell || *(void **)((uint8_t *)shell + ENG_SHELL_MANAGER) != manager) return 0;
        if (hook == SH_MODPUB_LOCAL_OFFLINE &&
            (!extra || *(const unsigned long long *)((const uint8_t *)extra + ENG_MODEL_KEY) != token)) return 0;
        if ((hook == SH_MODPUB_FEED_PLAY || hook == SH_MODPUB_LOBBY_LAUNCH || hook == SH_MODPUB_BROWSER_PLAY) && token &&
            eng_screen_token() != token) return 0;
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

/* The session lobby's launch parameters, as PublishedMapCacheReady reads
 * them: session -> lobby (+0x348) -> parameters (+0x2B8). */
#define ENG_LOBBY_TYPE 0x1E80   /* 0 party, 1 game, 2 dedicated */
static int eng_lobby_place(const char *id, const char *revision, int peer_only)
{
    const uint8_t *parameters = NULL;
    char *item, *rev;
    int same;
    __try {
        void *session = g_eng.session_slot ? *g_eng.session_slot : NULL, *lobby;
        int state, type, is_host, is_peer;
        if (!session) return SH_MODPUB_LOBBY_GONE;
        state = ((int (*)(void *))eng_vslot(session, 0x58))(session);
        lobby = ((void *(*)(void *))(*(void ***)session)[g_eng.slot_lobby])(session);
        if (!lobby) return SH_MODPUB_LOBBY_GONE;
        type = *(const int *)((const uint8_t *)lobby + ENG_LOBBY_TYPE);
        is_host = ((unsigned char (*)(void *))eng_vslot(lobby, 0x08))(lobby) != 0;
        is_peer = ((unsigned char (*)(void *))eng_vslot(lobby, 0x10))(lobby) != 0;
        if (!sh_modlobby_active_place(state, type, is_host, is_peer, peer_only))
            return SH_MODPUB_LOBBY_GONE;
        parameters = ((const uint8_t *(*)(void *))(*(void ***)lobby)[g_eng.slot_parameters])(lobby);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return SH_MODPUB_LOBBY_GONE; }
    if (!parameters || !id || !id[0] || !revision) return SH_MODPUB_LOBBY_OTHER_MAP;
    item = eng_string(parameters + ENG_LOBBY_ITEM);
    rev = eng_string(parameters + ENG_LOBBY_REVISION);
    same = item && rev && !strcmp(item, id) && !strcmp(rev, revision);
    free(item);
    free(rev);
    return same ? SH_MODPUB_LOBBY_SAME : SH_MODPUB_LOBBY_OTHER_MAP;
}

static int eng_lobby_state(void *c, const char *id, const char *revision)
{
    (void)c;
    return eng_lobby_place(id, revision, 0);
}

static int eng_joiner_lobby_state(void *c, const char *id, const char *revision)
{
    (void)c;
    return eng_lobby_place(id, revision, 1);
}

static int eng_host_matches(void *c, const char *id, const char *revision)
{
    (void)c;
    return eng_lobby_place(id, revision, 1) == SH_MODPUB_LOBBY_SAME;
}

/* OnSnapPlay's own first steps: clear the read's wait dialog (GDM 0x63) through the shell's ClearDialog slot with the
 * block it builds, then hide the progress widget. Without this the wait dialog stays queued and the question could
 * never be raised over it. */
static void eng_snap_clear_wait(void)
{
    uint8_t params[ENG_DIALOG_PARAMS];
    void *shell;
    memset(params, 0, sizeof params);
    memcpy(params, g_eng.snap_params, 16);
    *(const char **)(params + 0x98) = g_eng.snap_source;
    *(int *)(params + 0xA0) = 0x1919;
    params[0xA4] = 0;
    *(int *)(params + 0xA8) = -1;
    shell = g_eng.shell_slot ? *g_eng.shell_slot : NULL;
    if (!shell || eng_vslot(shell, 0x220) != (void *)g_eng.clear_dialog) {
        backend_log("MODS: the shell's ClearDialog slot is not the bound wrapper; the wait dialog stays");
        return;
    }
    g_eng.clear_dialog(shell, params);
}

static void eng_hold_ui(void *c, int hook, void *owner)
{
    void *manager = eng_manager_of(hook, owner);
    (void)c;
    if (!manager) return;
    __try {
        switch (hook) {
        case SH_MODPUB_ON_SNAP_PLAY:
            eng_snap_clear_wait();
            g_eng.hide_progress(manager);
            break;
        case SH_MODPUB_CACHE_READY:
            g_eng.hide_progress(manager);
            break;
        case SH_MODPUB_BROWSER_PLAY:
            /* The browser stays in its loading state, dimmed with its progress widget up, as the game keeps it while
             * it loads a map: the download's line takes the widget's text. The completion's own first steps run when
             * it resumes, or eng_drop_ui runs them when the hold is dropped. */
            break;
        default:
            break;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { backend_log("MODS: the hold's screen update faulted"); }
}

static void eng_drop_ui(void *c, int hook, void *owner)
{
    void *manager = eng_manager_of(hook, owner);
    (void)c;
    if (!manager || hook == SH_MODPUB_LOCAL_OFFLINE || hook == SH_MODPUB_CACHE_LOBBY) return;
    if (hook == SH_MODPUB_BROWSER_PLAY) {
        /* The browser completion's own first steps, which the hold left for its end: clear the manager's pending flag
         * (+0x348), the browser's state (+0x20), set its widget to 0xF (out of its loading state). Done even when the
         * player has left the browser: the browser is the shell's own screen, kept, and must not stay loading. */
        __try {
            void *widget = *(void **)((uint8_t *)owner + 0x30);
            g_eng.browser_flag(manager);
            *(int *)((uint8_t *)owner + 0x20) = 0;
            if (widget) ((void (*)(void *, int))eng_vslot(widget, 8))(widget, 0xF);
        } __except (EXCEPTION_EXECUTE_HANDLER) { backend_log("MODS: the browser's loading state could not be cleared"); }
    }
    if (!eng_owner_current(c, hook, owner, NULL, 0)) return;
    __try { g_eng.hide_progress(manager); }
    __except (EXCEPTION_EXECUTE_HANDLER) { }
}

/* The download's progress in the manager's progress line, the widget CacheMapForLobby fills with its wait text
 * (show_wait replaces the text in place; hide_progress takes it down). A rawmap hold has no owner: the shell's
 * manager. The widget keeps its own copy of the text, made in process heap 0 as the engine's own call makes it. */
static void eng_progress(void *c, int hook, void *owner, const char *text)
{
    void *manager = owner ? eng_manager_of(hook, owner) : eng_shell_manager();
    sh_process_heap_scope scope;
    (void)c;
    if (pub_is_joiner(hook) && manager != eng_shell_manager()) return;
    if (!manager || !g_eng.show_wait || !g_eng.hide_progress || !sh_process_heap_enter(&g_eng.heap, &scope)) return;
    __try {
        if (text) {
            uint8_t line[ENG_STRING_SIZE];
            g_eng.idstr_ctor(line, text);
            g_eng.show_wait(manager, line);
            g_eng.idstr_dtor(line);
        } else {
            g_eng.hide_progress(manager);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { backend_log("MODS: the download's progress line faulted"); }
    (void)sh_process_heap_leave(&scope);
}

/* Native OnCacheMapForLobbyError (VK 0x140FA1E80 / GL 0x140FA13B0) never calls hide_progress(manager) on any error
 * code (404 or non-404), leaving the lobby's "LOADING..." spinner stuck and swallowing all HandleAction input. */
static void eng_cold_read_fail(void *manager, void *request, int error_code)
{
    if (InterlockedCompareExchange(&g_eng.ready, 0, 0)) {
        __try { sh_modpub_cold_read_failed(manager); }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    if (manager && g_eng.hide_progress) {
        __try { g_eng.hide_progress(manager); }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    if (g_eng.fail_fn) ((eng_fail_fn)g_eng.fail_fn)(manager, request, error_code);
}

/* The joiner's cold branch of CacheMapForLobby, replayed: the wait text, the
 * two bound callbacks (CacheReady and our progress-clearing error wrapper), and the read. */
static int eng_cold_read(void *manager, const char *id, const char *revision)
{
    uint8_t wait[ENG_STRING_SIZE];
    void **ok = NULL, **fail = NULL;
    g_eng.idstr_ctor(wait, g_eng.wait_text);
    g_eng.show_wait(manager, wait);
    g_eng.idstr_dtor(wait);
    ok = g_eng.op_new(0x18);
    if (ok) { ok[0] = g_eng.vft_ok; ok[1] = manager; ok[2] = g_eng.ready_fn; }
    fail = g_eng.op_new(0x18);
    if (fail) { fail[0] = g_eng.vft_fail; fail[1] = manager; fail[2] = (void *)eng_cold_read_fail; }
    g_eng.read(NULL, id, revision, ok, fail);
    return 1;
}

/* A hub launch (a published map, a My Maps play) runs in the serving layer's Play mode from the launch on, declaring
 * exactly the launched map's rows, which its parse made the current manifest (modui.h sh_modui_scope_launch), never
 * the last editor map's. The tick (modui.c) clears that listing once the Play is over. The launch also names the map
 * whose store.map its mods' scripts get: `store` is SH_STORE_LAUNCH_LOCAL with the My Maps model (its save id idStr
 * at +0), or SH_STORE_LAUNCH_PUBLISHED with the published metadata (its item id idStr at +0) or NULL for the game
 * lobby's item. Main thread. */
static void eng_scope_play(const char *why, int store, const void *named)
{
    char *id = named ? eng_string(named) : NULL;
    sh_script_store_note_launch(store, id);
    free(id);
    __try {
        (void)sh_modscope_launch(why);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        backend_log("MODS: the launch's serving mode change faulted; the launch continues");
    }
}

static int eng_resume(void *c, const sh_modpub_resume *r)
{
    sh_process_heap_scope scope;
    uint8_t *map = NULL;
    int constructed = 0, ran = 0;
    (void)c;
    if (r && r->hook == SH_MODPUB_RAWMAP_LOAD) {
        /* Nothing was launched, so there is nothing to call: the rawmap opens
         * again, now or at the next map open. */
        char *note = NULL;
        ran = sh_rawmap_reopen_after_mods(&note);
        if (note && note[0]) pub_notice(note);
        free(note);
        return ran;
    }
    if (r && r->hook == SH_MODPUB_LOBBY_LAUNCH && r->text) {
        /* The launch boundary held a map whose parse already ran: its map is
         * in the cache. Bring the manifest's scope and activation up as that
         * parse would have with the mods installed, then launch. */
        __try { sh_modmanifest_prepare_load_from(r->text, r->length, 0); }
        __except (EXCEPTION_EXECUTE_HANDLER) { backend_log("MODS: the held launch's manifest step faulted"); }
    }
    if (r && r->hook == SH_MODPUB_LOBBY_LAUNCH)
        eng_scope_play("published launch", SH_STORE_LAUNCH_PUBLISHED, NULL);
    if (!r || !sh_process_heap_enter(&g_eng.heap, &scope)) return 0;
    __try {
        if (r->hook == SH_MODPUB_CACHE_LOBBY) {
            ran = eng_cold_read(r->owner, r->id, r->revision);
        } else if (r->hook == SH_MODPUB_LOBBY_LAUNCH) {
            ((eng_lobby_launch_fn)g_eng.original[ENG_LOBBY_LAUNCH])(r->owner, (unsigned char)(uintptr_t)r->extra);
            ran = 1;
        } else if (r->text && (map = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, ENG_MAP_SIZE)) != NULL) {
            g_eng.map_ctor(map); constructed = 1;
            if (g_eng.parse(r->text, map)) {
                ran = 1;
                if (r->hook == SH_MODPUB_LOCAL_OFFLINE) {
                    /* Call eng_scope_play after g_eng.parse so AT_LOAD does not clear the Play views. */
                    eng_scope_play("My Maps play", SH_STORE_LAUNCH_LOCAL, r->extra);
                    ((eng_local_fn)g_eng.original[ENG_LOCAL])(r->owner, r->extra, map);
                } else if (r->hook == SH_MODPUB_FEED_PLAY) {
                    /* The feed completion reads only the action int at
                     * request+8 and frees it with the engine's sized delete,
                     * so it gets a new one from the engine's operator new. */
                    uint8_t request[0x10];
                    int *action = g_eng.op_new(sizeof(int));
                    memset(request, 0, sizeof request);
                    if (action) {
                        *action = ENG_FEED_PLAY_ACTION;
                        *(int **)(request + 8) = action;
                        ((eng_completion_fn)g_eng.original[ENG_FEED])(r->owner, request, r->metadata, map);
                    } else ran = 0;
                } else
                    ((eng_completion_fn)g_eng.original[r->hook == SH_MODPUB_ON_SNAP_PLAY ? ENG_ON_SNAP :
                        r->hook == SH_MODPUB_BROWSER_PLAY ? ENG_BROWSER : ENG_READY])(
                        r->owner, NULL, r->metadata, map);
            } else backend_log("MODS: the retained map text did not parse on resume");
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        char line[160];
        _snprintf_s(line, sizeof line, _TRUNCATE, "MODS: the resume raised exception %08lx", GetExceptionCode());
        backend_log(line);
    }
    if (constructed) {
        __try { g_eng.map_dtor(map); }
        __except (EXCEPTION_EXECUTE_HANDLER) { backend_log("MODS: the resume's map destructor faulted"); }
    }
    if (map) HeapFree(GetProcessHeap(), 0, map);
    if (!sh_process_heap_leave(&scope)) backend_log("MODS: the heap scope could not be restored after a resume");
    return ran;
}

static void eng_print(void *c, const char *line) { (void)c; if (line) sh_printf("%s\n", line); }

static int eng_scripted_maps_allowed(void *c) { (void)c; return sh_modscope_scripted_maps_allowed(); }

/* Count the scripts in the pinned compositions when scripts are turned off. */
static unsigned eng_served_scripts(void *c, const sh_modmanifest_list *rows)
{
    char *root = sh_cache_root();
    unsigned n = 0;
    (void)c;
    if (!root) return 0;
    for (size_t i = 0; i < rows->count; i++) {
        sh_modserve_bundle_ref ref;
        sh_mb_bundle b;
        char *folder;
        memset(&ref, 0, sizeof ref);
        if (!rows->rows[i].pinned) continue;   /* the player's own local mod */
        if (!sh_modserve_row_build(&rows->rows[i], &ref) || !ref.folder || !ref.folder[0] ||
            !(folder = sh_textf("%s\\%s", root, ref.folder))) {
            sh_modserve_bundle_ref_free(&ref);
            continue;
        }
        sh_modserve_bundle_ref_free(&ref);
        memset(&b, 0, sizeof b);
        if (sh_mb_load_folder(folder, &b)) n += b.script_files;
        sh_mb_free(&b);
        free(folder);
    }
    free(root);
    return n;
}
/* The gate refused a launch: the map scope declares nothing of it. */
static void eng_launch_refused(void *c, int hook)
{
    (void)c;
    __try {
        (void)sh_modscope_launch_refused(pub_hook_name(hook));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        backend_log("MODS: the refused launch's scope clear faulted");
    }
}

static void eng_refused_load(void *c) { (void)c; shield_note_refused_load(); }

/* The joiner leaves the lobby through the session's own leave call, the one
 * the read-error handler makes after its dialog (eng_bind checks it). */
static void eng_leave_lobby(void *c, int hook, void *owner)
{
    (void)c; (void)hook; (void)owner;
    if (!g_eng.slot_leave || !g_eng.session_slot) return;
    __try {
        void *session = *g_eng.session_slot;
        if (session) ((void (*)(void *))(*(void ***)session)[g_eng.slot_leave])(session);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        backend_log("MODS: leaving the lobby faulted");
    }
}

static int eng_cold_read(void *manager, const char *id, const char *revision);
static void eng_scope_play(const char *why, int store, const void *named);

static int eng_cold_read_op(void *c, void *owner, const char *id, const char *revision)
{
    sh_process_heap_scope scope;
    int ran = 0;
    (void)c;
    if (!owner || !sh_process_heap_enter(&g_eng.heap, &scope)) return 0;
    __try { ran = eng_cold_read(owner, id, revision); }
    __except (EXCEPTION_EXECUTE_HANDLER) { backend_log("MODS: the lobby map's fresh read faulted"); ran = 0; }
    (void)sh_process_heap_leave(&scope);
    return ran;
}

static void eng_scope_play_op(void *c, const char *why) { (void)c; eng_scope_play(why, SH_STORE_LAUNCH_PUBLISHED, NULL); }

static int eng_content_complete(void *c, const sh_modmanifest_row *row)
{
    int complete = 0;
    (void)c;
    return row && sh_cache_composed(row->build, &complete) && complete;
}
static int eng_content_causes(void *c, const sh_modmanifest_row *row, unsigned *mask)
{
    (void)c;
    return row && sh_cache_absent_causes(row->build, mask);
}
static char *eng_content_notice(void *c) { (void)c; return sh_cache_take_notice(); }
static int eng_content_pending(void *c) { (void)c; return sh_cache_notice_pending(); }
static void eng_content_drop(void *c) { (void)c; sh_cache_notice_drop(); }
/* The open map serves the units that arrived: the decls they change are parsed again in place (modserve.h). */
static int eng_content_refresh(void *c)
{
    sh_modserve_refresh rf;
    int state;
    (void)c;
    memset(&rf, 0, sizeof rf);
    state = sh_modserve_refresh_after_rescan(&rf);
    if (state < 0) return -1;
    if (!state) return 0;
    return rf.needs_map_reload > 0 || rf.needs_restart > 0 || rf.pending > 0 ? 2 : 1;
}

static void eng_lobby_report(void *c, unsigned code) { (void)c; sh_modlobby_send(code); }

void sh_modpublished_lobby_line(const char *text)
{
    if (!InterlockedCompareExchange(&g_eng.ready, 0, 0)) return;
    eng_progress(NULL, 0, NULL, text);
}

static const sh_modpub_ops ENG_OPS = {
    .on_main = eng_on_main, .row_state = eng_row_state, .rescan = eng_rescan, .activate = eng_activate,
    .can_ask = eng_can_ask, .ask = eng_ask, .poll = eng_poll, .release = eng_release, .screen = eng_screen, .editor_open = eng_editor_open,
    .editor_context = sh_editor_frame_map_context, .editor_notice = sh_modpublish_editor_notice,
    .busy = eng_busy, .worker_run = eng_worker_run,
    .fetch_many = eng_fetch_many, .fetch_for = eng_fetch_for, .metadata_copy = eng_metadata_copy, .metadata_free = eng_metadata_free,
    .metadata_ids = eng_metadata_ids, .hold_token = eng_hold_token, .owner_current = eng_owner_current,
    .host_matches = eng_host_matches, .hold_ui = eng_hold_ui, .drop_ui = eng_drop_ui, .resume = eng_resume,
    .log = eng_log, .print = eng_print, .launch_refused = eng_launch_refused,
    .scripted_maps_allowed = eng_scripted_maps_allowed, .served_scripts = eng_served_scripts, .progress = eng_progress,
    .refused_load = eng_refused_load, .leave_lobby = eng_leave_lobby,
    .cold_read = eng_cold_read_op, .scope_play = eng_scope_play_op, .content_complete = eng_content_complete, .content_causes = eng_content_causes,
    .content_notice = eng_content_notice, .content_pending = eng_content_pending, .content_drop = eng_content_drop,
    .content_refresh = eng_content_refresh, .lobby_report = eng_lobby_report, .lobby_state = eng_lobby_state,
    .joiner_lobby_state = eng_joiner_lobby_state
};

static void eng_map_cancel(int aborting)
{
    if (!InterlockedCompareExchange(&g_eng.ready, 0, 0) || !eng_on_main(NULL)) return;
    __try { pub_cold_clear(aborting != 0); }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}

/* ------------------------------------------------------------ detours */

static int eng_decide(int hook, void *owner, const void *metadata, void *map, void *extra,
                      const char *id, const char *revision)
{
    if (!InterlockedCompareExchange(&g_eng.ready, 0, 0)) return 1;
    __try { return sh_modpub_decide(hook, owner, metadata, map, extra, id, revision); }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        backend_log("MODS: the published-map gate faulted; the launch continues natively");
        return 1;
    }
}

static void eng_on_snap_detour(void *manager, void *request, const void *metadata, void *map)
{
    if (eng_decide(SH_MODPUB_ON_SNAP_PLAY, manager, metadata, map, NULL, NULL, NULL))
        ((eng_completion_fn)g_eng.original[ENG_ON_SNAP])(manager, request, metadata, map);
}

static void eng_browser_detour(void *browser, void *request, const void *metadata, void *map)
{
    if (eng_decide(SH_MODPUB_BROWSER_PLAY, browser, metadata, map, NULL, NULL, NULL))
        ((eng_completion_fn)g_eng.original[ENG_BROWSER])(browser, request, metadata, map);
}

/* Use the browser's cancelled-Play transition for a product refusal. Its
 * compatibility notice is already queued. All other errors go to DOOM. */
static void eng_browser_error_detour(void *browser, void *request, int error)
{
    if (InterlockedCompareExchange(&g_eng.ready, 0, 0) && sh_modpub_browser_refusal(browser, error)) return;
    ((eng_fail_fn)g_eng.original[ENG_BROWSER_ERROR])(browser, request, error);
}

static void eng_ready_detour(void *manager, void *request, const void *metadata, void *map)
{
    if (eng_decide(SH_MODPUB_CACHE_READY, manager, metadata, map, NULL, NULL, NULL))
        ((eng_completion_fn)g_eng.original[ENG_READY])(manager, request, metadata, map);
}

/* 1 when the map cache already holds (id, revision): the branch that returns
 * without a read. -1 when it cannot be asked. */
static int eng_cache_warm(const void *id, const void *revision)
{
    __try {
        void *system = g_eng.system(), *cache;
        if (!system) return -1;
        cache = ((void *(*)(void *))eng_vslot(system, 0x38))(system);
        if (!cache) return -1;
        return ((unsigned char (*)(void *, const void *, const void *))eng_vslot(cache, 0x1B0))(cache, id, revision) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

static unsigned char eng_lobby_detour(void *manager, const void *id, const void *revision)
{
    char *item = NULL, *rev = NULL;
    int warm, pass;
    eng_cache_lobby_fn original = (eng_cache_lobby_fn)g_eng.original[ENG_LOBBY];
    if (!InterlockedCompareExchange(&g_eng.ready, 0, 0) || InterlockedCompareExchange(&g_resuming, 0, 0))
        return original(manager, id, revision);
    if (!eng_on_main(NULL) || !(item = eng_string(id)) || !(rev = eng_string(revision)) ||
        !item[0] || !rev[0] || eng_joiner_lobby_state(NULL, item, rev) != SH_MODPUB_LOBBY_SAME ||
        (warm = eng_cache_warm(id, revision)) < 0) {
        free(item);
        free(rev);
        return original(manager, id, revision);
    }
    if (warm == 0) {
        int started = eng_cold_read_op(NULL, manager, item, rev);
        if (started) {
            __try { sh_modpub_note_cold_read(manager, item, rev); }
            __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
        free(item);
        free(rev);
        return started ? 0 : original(manager, id, revision);
    }
    pass = eng_decide(SH_MODPUB_CACHE_LOBBY, manager, NULL, NULL, NULL, item, rev);
    free(item);
    free(rev);
    if (pass) return original(manager, id, revision);
    return 0;
}

static void eng_local_detour(void *manager, void *model, void *map)
{
    if (eng_decide(SH_MODPUB_LOCAL_OFFLINE, manager, NULL, map, model, NULL, NULL)) {
        eng_scope_play("My Maps play", SH_STORE_LAUNCH_LOCAL, model);
        ((eng_local_fn)g_eng.original[ENG_LOCAL])(manager, model, map);
    }
}

/* The SnapMap feed's read completion: only the play action launches. A held or refused play still runs the completion
 * with its action set to one that launches nothing, so the feed clears its wait state and the action's int is freed
 * as the engine expects. */
static void eng_feed_detour(void *widget, void *request, const void *metadata, void *map)
{
    int *action = NULL, value = -1;
    __try {
        action = request ? *(int **)((uint8_t *)request + 8) : NULL;
        value = action ? *action : -1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { action = NULL; value = -1; }
    if (value == ENG_FEED_PLAY_ACTION && !eng_decide(SH_MODPUB_FEED_PLAY, widget, metadata, map, NULL, NULL, NULL)) {
        __try { *action = 0; }
        __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    }
    ((eng_completion_fn)g_eng.original[ENG_FEED])(widget, request, metadata, map);
}

static int eng_launch_gate(int hook, void *manager, void *map, void *extra)
{
    if (!InterlockedCompareExchange(&g_eng.ready, 0, 0)) return 1;
    __try { return sh_modpub_launch_gate(hook, manager, map, extra); }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        backend_log("MODS: the published-map launch boundary faulted; the launch continues natively");
        return 1;
    }
}

/* The launch boundary. Its callers ignore the result; a held or refused
 * launch returns 0, as the function does when the lobby cannot be entered. */
static unsigned long long eng_lobby_launch_detour(void *manager, unsigned char flag)
{
    if (eng_launch_gate(SH_MODPUB_LOBBY_LAUNCH, manager, NULL, (void *)(uintptr_t)flag)) {
        eng_scope_play("published launch", SH_STORE_LAUNCH_PUBLISHED, NULL);
        return ((eng_lobby_launch_fn)g_eng.original[ENG_LOBBY_LAUNCH])(manager, flag);
    }
    return 0;
}

static void eng_offline_launch_detour(void *manager, const void *metadata, void *map)
{
    if (eng_launch_gate(SH_MODPUB_OFFLINE_LAUNCH, manager, map, NULL)) {
        eng_scope_play("published launch", SH_STORE_LAUNCH_PUBLISHED, metadata);
        ((eng_offline_launch_fn)g_eng.original[ENG_OFFLINE_LAUNCH])(manager, metadata, map);
    }
}

/* ------------------------------------------------------------ install */

static int eng_bind(const sig_result *results, size_t count, const uint8_t *base)
{
    const uint8_t *read, *limit, *selection, *destroy, *parse, *map_ctor, *map_dtor, *str_ctor, *str_dtor, *clear;
    const uint8_t *ready;
    sh_modpub_sites sites;
    sh_modpub_bound bound;
    const char *failed;
    uintptr_t shell, thread;
    for (size_t i = 0; i < ENG_HOOKS; i++)
        if (!(g_eng.site[i] = eng_site(results, count, base, ENG_HOOK_NAMES[i]))) {
            char line[160];
            _snprintf_s(line, sizeof line, _TRUNCATE, "MODS: published-map gate site %s did not resolve cleanly",
                        ENG_HOOK_NAMES[i]);
            backend_log(line);
            return 0;
        }
    read = eng_site(results, count, base, "PublishedMapRead");
    limit = eng_site(results, count, base, "SnapMapReadSizeLimit");
    selection = eng_site(results, count, base, "PublishedMapSelectionConstruct");
    destroy = eng_site(results, count, base, "PublishedMapMetadataDestroy");
    parse = eng_site(results, count, base, "DeserializeFromJson");
    map_ctor = eng_site(results, count, base, "SnapMapCtor");
    map_dtor = eng_site(results, count, base, "SnapMapDtor");
    str_ctor = eng_site(results, count, base, "IdStrCtor");
    str_dtor = eng_site(results, count, base, "IdStrDtor");
    clear = eng_site(results, count, base, "ClearDialogWrapper");
    if (!read || !limit || !selection || !destroy || !parse || !map_ctor || !map_dtor || !str_ctor ||
        !str_dtor || !clear || !sh_process_heap_bind(&g_eng.heap, results, count, base)) {
        backend_log("MODS: a published-map helper did not resolve cleanly");
        return 0;
    }
    shell = glb_resolve(base, "shell_ptr_slot", NULL);
    thread = glb_resolve(base, "main_thread_id", NULL);
    if (!shell || !thread) { backend_log("MODS: the shell or main-thread global did not resolve"); return 0; }
    ready = g_eng.site[ENG_READY];
    sites.on_snap = g_eng.site[ENG_ON_SNAP]; sites.browser = g_eng.site[ENG_BROWSER];
    sites.ready = ready; sites.lobby = g_eng.site[ENG_LOBBY]; sites.feed = g_eng.site[ENG_FEED];
    sites.lobby_launch = g_eng.site[ENG_LOBBY_LAUNCH]; sites.offline_launch = g_eng.site[ENG_OFFLINE_LAUNCH];
    sites.read = read; sites.limit = limit; sites.selection = selection; sites.parse = parse;
    sites.str_ctor = str_ctor; sites.str_dtor = str_dtor; sites.shell_slot = (const void *)shell;
    __try { failed = sh_modpub_check_sites(&sites, &bound); }
    __except (EXCEPTION_EXECUTE_HANDLER) { failed = "a site's bytes could not be read"; }
    if (failed) {
        char line[200];
        _snprintf_s(line, sizeof line, _TRUNCATE, "MODS: the published-map gate check '%s' did not hold", failed);
        backend_log(line);
        return 0;
    }
    g_eng.metadata_copy = (eng_copy_fn)bound.metadata_copy;
    g_eng.snap_params = (const uint8_t *)bound.snap_params;
    g_eng.snap_source = (const char *)bound.snap_source;
    g_eng.browser_flag = (eng_object_fn)bound.browser_flag;
    g_eng.hide_progress = (eng_object_fn)bound.hide_progress;
    g_eng.session_slot = (void **)bound.session_slot;
    g_eng.slot_lobby = bound.slot_lobby;
    g_eng.slot_parameters = bound.slot_parameters;
    g_eng.system = (eng_get_fn)bound.system;
    g_eng.wait_text = (const char *)bound.wait_text;
    g_eng.show_wait = (eng_show_fn)bound.show_wait;
    g_eng.op_new = (eng_new_fn)bound.op_new;
    g_eng.vft_ok = (void *)bound.vft_ok;
    g_eng.vft_fail = (void *)bound.vft_fail;
    g_eng.fail_fn = (void *)bound.fail_fn;
    /* The read-error handler's leave is used alone, and only when every byte of its sequence holds; else a joiner
     * cannot be taken out. */
    g_eng.slot_leave = bound.slot_leave;
    if (!g_eng.slot_leave) backend_log("MODS: the lobby's leave call did not verify; a joiner without its mods stays in the lobby");
    g_eng.ready_fn = (void *)ready;
    g_eng.read = (eng_read_fn)read;
    g_eng.metadata_destroy = (eng_destroy_fn)destroy;
    g_eng.map_ctor = (eng_ctor_fn)map_ctor;
    g_eng.map_dtor = (eng_destroy_fn)map_dtor;
    g_eng.parse = (eng_parse_fn)parse;
    g_eng.idstr_ctor = (eng_idstr_ctor_fn)str_ctor;
    g_eng.idstr_dtor = (eng_object_fn)str_dtor;
    g_eng.clear_dialog = (eng_clear_fn)clear;
    g_eng.shell_slot = (void **)shell;
    g_eng.main_thread = (DWORD *)thread;
    g_read_offline_return = read + 0x12A;
    g_read_online_return = limit + 0x5D;
    return 1;
}

int sh_modpublished_install(const sig_result *results, size_t count, const uint8_t *module_base)
{
    void *detours[ENG_HOOKS] = { (void *)eng_on_snap_detour, (void *)eng_browser_detour, (void *)eng_ready_detour,
                                 (void *)eng_lobby_detour, (void *)eng_local_detour, (void *)eng_feed_detour,
                                 (void *)eng_lobby_launch_detour, (void *)eng_offline_launch_detour,
                                 (void *)eng_browser_error_detour };
    if (InterlockedCompareExchange(&g_eng.ready, 0, 0)) return 1;
    if (!results || !module_base || !eng_bind(results, count, module_base)) {
        g_read_offline_return = g_read_online_return = NULL;
        backend_log("MODS: published-map gates are not installed on this build; published maps load natively");
        return 0;
    }
    g_ops = ENG_OPS; g_ops_set = 1;
    sh_modmanifest_set_substitute(sh_modpub_editor_substitute);
    /* OnSnapPlay: 11 bytes of pushes and sub, then the 7-byte security-cookie
     * load, rewritten. CacheReady: the stack-probe call at +7. The others are
     * whole, position-independent prologues. */
    g_eng.original[ENG_ON_SNAP] = hook_prepare_rip_load((void *)g_eng.site[ENG_ON_SNAP], detours[ENG_ON_SNAP], 18, 11);
    g_eng.original[ENG_BROWSER] = hook_prepare((void *)g_eng.site[ENG_BROWSER], detours[ENG_BROWSER], 20);
    g_eng.original[ENG_BROWSER_ERROR] = hook_prepare((void *)g_eng.site[ENG_BROWSER_ERROR], detours[ENG_BROWSER_ERROR], 16);
    g_eng.original[ENG_READY] = hook_prepare_relative_call((void *)g_eng.site[ENG_READY], detours[ENG_READY], 15, 7);
    g_eng.original[ENG_LOBBY] = hook_prepare((void *)g_eng.site[ENG_LOBBY], detours[ENG_LOBBY], 20);
    g_eng.original[ENG_LOCAL] = hook_prepare((void *)g_eng.site[ENG_LOCAL], detours[ENG_LOCAL], 22);
    /* Feed: seven pushes and sub rsp. Lobby launch: five pushes and the frame
     * LEA (its stack-probe call follows at +23). Offline launch: three
     * pushes, sub rsp and the frame-cookie store. All position-independent. */
    g_eng.original[ENG_FEED] = hook_prepare((void *)g_eng.site[ENG_FEED], detours[ENG_FEED], 14);
    g_eng.original[ENG_LOBBY_LAUNCH] = hook_prepare((void *)g_eng.site[ENG_LOBBY_LAUNCH], detours[ENG_LOBBY_LAUNCH], 18);
    g_eng.original[ENG_OFFLINE_LAUNCH] = hook_prepare((void *)g_eng.site[ENG_OFFLINE_LAUNCH],
                                                      detours[ENG_OFFLINE_LAUNCH], 17);
    for (size_t i = 0; i < ENG_HOOKS; i++) if (!g_eng.original[i]) goto failed;
    for (size_t i = 0; i < ENG_HOOKS; i++) if (hook_commit(g_eng.original[i]) != B2_PATCH_OK) goto failed;
    (void)sh_load_screen_stop_add_map_end(eng_map_cancel);
    InterlockedExchange(&g_eng.ready, 1);
    backend_log("MODS: published-map gates installed (published play, browser play, SnapMap feed play, lobby join, "
                "cached lobby join, My Maps play) with the lobby and offline launch boundary; maps whose mods are "
                "installed load natively");
    return 1;
failed:
    for (size_t i = ENG_HOOKS; i > 0; i--)
        if (g_eng.original[i - 1] && hook_unpatch(g_eng.original[i - 1])) g_eng.original[i - 1] = NULL;
    g_read_offline_return = g_read_online_return = NULL;
    g_ops_set = 0;
    backend_log("MODS: published-map gate hooks could not be installed; published maps load natively");
    return 0;
}
#endif
