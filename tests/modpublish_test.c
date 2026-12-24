/* modpublish_test -- the publish side of the mod system (modpublish.c) with the engine replaced by fakes and the mod
 * store by a scripted one at the modclaim.h seam (modclaim_fake.c). It covers the hold at PublishStart, the S7 question,
 * upload with progress, the pins of the resumed save, the refusals, S8, the feed post's claim and the launch step.
 */
#include "heap_out.h"
#include <time.h>
#include "saved_map_fixture.h"
#include "../src/backend/modpublish.h"
#include "../src/backend/modmanifest.h"
#include "../src/backend/modnet.h"
#include "../src/backend/modcache.h"
#include "../src/backend/modpin.h"
#include "../src/backend/modlibrary.h"
#include "../src/backend/modserve.h"
#include "../src/backend/mp_json.h"
#include "../src/backend/config.h"
#include "../src/backend/nav_bake.h"
#include "../src/backend/script/script_runtime.h"
#include "modclaim_fake.h"
#include "mod_test_util.h"

static int g_failed, g_checks;
#define CHECK(expr) do {                                                         \
    g_checks++;                                                                  \
    if (!(expr)) {                                                               \
        fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
        g_failed++;                                                              \
    }                                                                            \
} while (0)

static char g_log[512 * 1024];
static size_t g_log_n;
static int g_echo;
void backend_log(const char *line)
{
    size_t n = line ? strlen(line) : 0;
    if (g_echo && line) printf("    %s\n", line);
    if (n && g_log_n + n + 2 < sizeof g_log) { memcpy(g_log + g_log_n, line, n); g_log_n += n; g_log[g_log_n++] = '\n'; g_log[g_log_n] = 0; }
}

/* ------------------------------------------------------------ links the serving layer needs offline */
void sh_nav_bake_source_update_begin(void) {}
void sh_nav_bake_source_update_end(int committed) { (void)committed; }
int sh_nav_bake_open(const char *name, sh_nav_bake_reader read_shipped, unsigned char **out_bytes, size_t *out_len)
{ (void)name; (void)read_shipped; if (out_bytes) *out_bytes = NULL; if (out_len) *out_len = 0; return 0; }
int sh_nav_bake_overlay_open(const char *name, unsigned char **out, size_t *length)
{ (void)name; if (out) *out = NULL; if (length) *length = 0; return 0; }
int sh_navmesh_open(const char *name, unsigned char **out_bytes, size_t *out_len)
{ (void)name; *out_bytes = NULL; *out_len = 0; return 0; }
int sh_navmesh_validate_aas(const unsigned char *p, size_t n, char *e, size_t cap)
{ (void)p; (void)n; if (e && cap) e[0] = 0; return 0; }
void sh_script_set_map_provider(sh_script_map_mods_fn fn, void *context) { (void)fn; (void)context; }
int modserve_activate_bundles(const char *const *bundle_hashes, int count) { (void)bundle_hashes; (void)count; return 0; }

/* ------------------------------------------------------------ the fake engine */

static struct {
    unsigned long long token;     /* the editor's live edit object */
    int fails, starts, asks, ask_buttons, answer, resumed_pass, overwrite;
    char asked[256], toast[256];
    int busy_on, busy_calls;
    char busy[256];
    char busy_seen[2048];         /* every pacifier line shown, one per line */
    /* the search tag: calls, what the fake returns, whether the fake model has it */
    int tag_calls, tag_result, tags_present, untag_calls;
    char tag[32];
    /* the published edit's saved-map ids, and the published-items queries */
    char cloud[64], local[64];
    int queries, query_start;
    unsigned query_ticket;
    char query_cloud[64];
    char query_cursor[256];
} F;

static void *const EDITOR = (void *)(uintptr_t)0x1000;
static void *const MODEL = (void *)(uintptr_t)0x2000;
#define LOCAL_ID "LOCAL0001"

static void f_log(void *c, const char *line) { (void)c; backend_log(line); }
static int f_on_main(void *c) { (void)c; return 1; }
static unsigned long long f_token(void *c, void *editor) { (void)c; return editor == EDITOR ? F.token : 0; }
static void f_fail(void *c, void *editor) { (void)c; if (editor == EDITOR) F.fails++; }
/* The engine's PublishStart, through its detour: the hold passes it while resuming, then the search tag is armed. */
static void f_start(void *c, void *editor, unsigned char overwrite)
{
    (void)c;
    if (editor != EDITOR) return;
    F.starts++;
    F.overwrite = overwrite;
    F.resumed_pass = sh_modpublish_publish_start(editor, overwrite);
    if (F.resumed_pass) sh_modpublish_publish_started(LOCAL_ID);
}
static void f_busy(void *c, void *editor, const char *text)
{
    (void)c;
    if (editor != EDITOR) return;
    F.busy_calls++;
    F.busy_on = text != NULL;
    strcpy_s(F.busy, sizeof F.busy, text ? text : "");
    if (text && strlen(F.busy_seen) + strlen(text) + 2 < sizeof F.busy_seen) {
        strcat_s(F.busy_seen, sizeof F.busy_seen, text);
        strcat_s(F.busy_seen, sizeof F.busy_seen, "\n");
    }
}
static int f_placed_names(void *c, char ***names, size_t *count) { (void)c; *names = NULL; *count = 0; return 0; }
static int f_add_tag(void *c, void *model, const char *tag)
{
    (void)c;
    if (model != MODEL) return -1;
    F.tag_calls++;
    strcpy_s(F.tag, sizeof F.tag, tag);
    if (F.tag_result > 0 && F.tags_present) return 0;   /* already on the list */
    if (F.tag_result > 0) F.tags_present = 1;
    return F.tag_result;
}
static char g_description[512];   /* the saved-map model's description */
static int f_description_notice(void *c, void *model)
{
    char *want;
    (void)c;
    if (model != MODEL) return -1;
    if (!(want = sh_modpublish_with_notice(g_description))) return 0;
    strcpy_s(g_description, sizeof g_description, want);
    free(want);
    return 1;
}
static int f_remove_tag(void *c, void *model, const char *tag)
{
    (void)c;
    if (model != MODEL || strcmp(tag, SH_MODPUBLISH_TAG)) return -1;
    F.untag_calls++;
    if (!F.tags_present) return 0;
    F.tags_present = 0;
    return 1;
}
static char g_account[64];
static int f_account_name(void *c, char *out, size_t cap) { (void)c; strcpy_s(out, cap, g_account); return 1; }
static int f_editor_ids(void *c, void *editor, char *cloud, size_t ccap, char *local, size_t lcap)
{
    (void)c;
    if (editor != EDITOR) return 0;
    strcpy_s(cloud, ccap, F.cloud);
    strcpy_s(local, lcap, F.local);
    return 1;
}
static int f_edit_ids(void *c, void *edit, char *cloud, size_t ccap, char *local, size_t lcap)
{
    (void)c; (void)edit;
    strcpy_s(cloud, ccap, F.cloud);
    strcpy_s(local, lcap, F.local);
    return F.cloud[0] || F.local[0];
}
static int f_published_query(void *c, const char *cloud, const char *cursor, unsigned ticket)
{
    (void)c;
    F.queries++;
    strcpy_s(F.query_cursor, sizeof F.query_cursor, cursor ? cursor : "");
    F.query_ticket = ticket;
    strcpy_s(F.query_cloud, sizeof F.query_cloud, cloud);
    return F.query_start;
}
static void f_notice(void *c, void *editor, const char *text) { (void)c; (void)editor; strcpy_s(F.toast, sizeof F.toast, text); }
static char g_menu_notice[512];
static void f_menu_notice(void *c, const char *text) { (void)c; strcpy_s(g_menu_notice, sizeof g_menu_notice, text); }
static int f_window_open(void *c) { (void)c; return 1; }
/* The publish screens' FINISH step: the editor's own dialog over them, their close, their pending result. */
static struct {
    int asks, yes_no, answer, closes, clears, refuse_one_button, busy_blocks;
    int dones, starts_at_close, starts_at_done;   /* the frame's order: close, PublishStart, the success event */
    char title[64], text[256];
} FF;
static void f_finish_done(void *c, void *editor) { (void)c; if (editor == EDITOR) { FF.dones++; FF.starts_at_done = F.starts; } }
static int g_cloud_unhooked;   /* the cloud save's read of the slot is not hooked on this build */
static unsigned f_decl_hash(const char *text, long long size)
{
    unsigned h = 0;
    for (long long i = 0; i < size; i++) h = h * 33u + (unsigned char)text[i];
    return h;
}
static int f_cloud_ready(void *c) { (void)c; return !g_cloud_unhooked; }
static int f_finish_can_ask(void *c, void *editor) { (void)c; return editor == EDITOR && !(FF.busy_blocks && F.busy_on); }
static int f_finish_ask(void *c, void *editor, const char *title, const char *text, int yes_no)
{
    (void)c;
    if (editor != EDITOR || (!yes_no && FF.refuse_one_button)) return 0;
    FF.asks++;
    FF.yes_no = yes_no;
    strcpy_s(FF.title, sizeof FF.title, title ? title : "(publish failed)");
    strcpy_s(FF.text, sizeof FF.text, text);
    /* the one question surface: a Yes/No is the S7 question (6 buttons), one button a refusal */
    if (yes_no) { F.asks++; F.ask_buttons = 6; strcpy_s(F.asked, sizeof F.asked, text); }
    else strcpy_s(F.toast, sizeof F.toast, text);
    return 1;
}
static int f_finish_poll(void *c, void *editor) { (void)c; return editor == EDITOR ? (FF.answer ? FF.answer : F.answer) : 2; }
static void f_finish_close(void *c, void *editor) { (void)c; if (editor == EDITOR) { FF.closes++; FF.starts_at_close = F.starts; } }
static void f_finish_clear(void *c, void *editor) { (void)c; if (editor == EDITOR) FF.clears++; }
static void set_ops(void)
{
    sh_modpublish_ops ops;
    memset(&ops, 0, sizeof ops);
    ops.on_main = f_on_main;
    ops.editor_token = f_token; ops.publish_fail = f_fail; ops.start = f_start; ops.busy = f_busy;
    ops.placed_names = f_placed_names; ops.editor_notice = f_notice; ops.log = f_log;
    ops.add_tag = f_add_tag; ops.remove_tag = f_remove_tag; ops.edit_ids = f_edit_ids;
    ops.description_notice = f_description_notice;
    ops.published_query = f_published_query; ops.notice = f_menu_notice;
    ops.finish_can_ask = f_finish_can_ask; ops.finish_ask = f_finish_ask; ops.finish_poll = f_finish_poll;
    ops.finish_close = f_finish_close; ops.finish_clear = f_finish_clear; ops.finish_done = f_finish_done;
    ops.cloud_ready = f_cloud_ready;
    ops.decl_hash = f_decl_hash;
    sh_modpublish_test_set_ops(&ops);
}

/* Tick until the condition holds (the worker runs meanwhile). */
#define PUMP_UNTIL(cond) do {                                                     \
    int pump_i_;                                                                  \
    for (pump_i_ = 0; pump_i_ < 3000 && !(cond); pump_i_++) { sh_modpublish_poll(); Sleep(5); } \
} while (0)

static int idle_all(void) { return !sh_modpublish_holding() && !sh_modpublish_test_background_busy(); }

/* ------------------------------------------------------------ the map's rows */

#define UNIT_T "1111111111111111111111111111111111111111111111111111111111111111"
#define UNIT_M "2222222222222222222222222222222222222222222222222222222222222222"
#define UNIT_W "3333333333333333333333333333333333333333333333333333333333333333"

/* What a save of the open map would write (the publish asks before PublishStart). */
static sh_modmanifest_list g_rows;

static int t_rows_for(const char *const *names, size_t count, sh_modmanifest_list *out)
{
    size_t i;
    (void)names; (void)count;
    memset(out, 0, sizeof *out);
    out->uses = g_rows.uses;
    for (i = 0; i < g_rows.count; i++) if (!sh_modmanifest_list_add(out, &g_rows.rows[i])) return -1;
    return (int)out->count;
}

/* A pinned row of Eternal Demons placing the Tyrant (and the Marauder), as a downloaded or published map has it. */
static void rows_pinned(int with_marauder)
{
    sh_modmanifest_row row;
    const char *roots[2] = { "entities/ai/demon/tyrant", "entities/ai/demon/marauder" };
    const char *units[2] = { UNIT_T, UNIT_M };
    sh_modmanifest_list_free(&g_rows);
    memset(&row, 0, sizeof row);
    strcpy_s(row.salt, sizeof row.salt, "eterndem");
    sh_modmanifest_row_set_name(&row, "Eternal Demons");
    sh_modmanifest_row_add_name(&row, "mods/eterndem/entities/ai/demon/tyrant");
    if (with_marauder) sh_modmanifest_row_add_name(&row, "mods/eterndem/entities/ai/demon/marauder");
    CHECK(sh_modmanifest_row_pin(&row, roots, units, with_marauder ? 2 : 1));
    CHECK(sh_modmanifest_list_add(&g_rows, &row));
    sh_modmanifest_row_free(&row);
}

static void rows_whole(void)
{
    sh_modmanifest_row row;
    const char *roots[1] = { "map" };
    const char *units[1] = { UNIT_T };
    sh_modmanifest_list_free(&g_rows);
    memset(&row, 0, sizeof row);
    strcpy_s(row.salt, sizeof row.salt, "eterndem");
    sh_modmanifest_row_set_name(&row, "Eternal Demons");
    CHECK(sh_modmanifest_row_pin(&row, roots, units, 1));
    CHECK(!row.name_count && row.uses_map);
    CHECK(sh_modmanifest_list_add(&g_rows, &row));
    sh_modmanifest_row_free(&row);
}

/* A local row of a mod whose folder this computer does not have. */
static void rows_local(void)
{
    sh_modmanifest_row row;
    sh_modmanifest_list_free(&g_rows);
    memset(&row, 0, sizeof row);
    strcpy_s(row.salt, sizeof row.salt, "hellguar");
    strcpy_s(row.build, sizeof row.build, SH_MODMANIFEST_LOCAL_BUILD);
    sh_modmanifest_row_set_name(&row, "Hell Guards");
    sh_modmanifest_row_add_name(&row, "mods/hellguar/entities/ai/hellguard");
    CHECK(sh_modmanifest_list_add(&g_rows, &row));
    sh_modmanifest_row_free(&row);
}

static char *no_folder(void *context, const struct sh_modmanifest_row *row) { (void)context; (void)row; return NULL; }
/* The game as the unit walk sees it: nothing of a mod's namespace, every other path a stock file. */
static int t_game(void *ctx, const char *request, char sha[SH_MB_HASH_HEX + 1], char *source, size_t cap)
{
    (void)ctx;
    if (strstr(request, "mods/")) return 0;
    memset(sha, 'a', SH_MB_HASH_HEX);
    sha[SH_MB_HASH_HEX] = 0;
    strcpy_s(source, cap, "snap_gameresources");
    return 1;
}

static const char EMPTY_MAP[] = "{\"name\":\"t\",\"variables\":{\"allocCount\":[0,0,0,0,0],\"string\":[]}}";

/* The saved text of the rows as they are (HeapFree). */
static char *rows_text(const sh_modmanifest_list *rows, size_t *len)
{
    char err[192];
    char *text = sh_modmanifest_write(EMPTY_MAP, strlen(EMPTY_MAP), rows, len, err, sizeof err);
    if (!text) fprintf(stderr, "rows_text: %s\n", err);
    return text;
}

/* The engine after the resume: the Save state's save (the pin step on a copy of the rows, the slot's text written from
 * the rows themselves, the save observer, the metadata write), then the Save state's callback, then the cloud save's
 * read of the slot. Returns what PublishAfterSave's gate said; the slot's text and the uploaded text are kept. */
static char g_slot[64 * 1024], g_uploaded[64 * 1024];
static int g_cloud_skip;   /* the cloud save sends nothing new, so it does not read the slot (the slot's text is in the cloud) */
static int engine_save(void)
{
    sh_modmanifest_list rows, copy;
    char *text, *up;
    size_t len = 0, ul = 0, i;
    int pass;
    memset(&rows, 0, sizeof rows);
    memset(&copy, 0, sizeof copy);
    (void)t_rows_for(NULL, 0, &rows);
    copy.uses = rows.uses;
    /* As the save writes them: the stock row is left out, the product's entry says "stock-content". */
    for (i = 0; i < rows.count; i++) {
        if (sh_modmanifest_row_is_stock(&rows.rows[i])) { copy.uses |= SH_MODMANIFEST_USES_STOCK_CONTENT; continue; }
        (void)sh_modmanifest_list_add(&copy, &rows.rows[i]);
    }
    if (copy.count || copy.uses) text = rows_text(&copy, &len);
    else {
        /* With no carrier to edit, the engine keeps its original text. */
        len = strlen(EMPTY_MAP);
        text = HeapAlloc(GetProcessHeap(), 0, len + 1);
        if (text) memcpy(text, EMPTY_MAP, len + 1);
    }
    (void)sh_modpublish_pin_save(&copy, text, len);   /* the slot keeps the rows as they are */
    sh_modmanifest_list_free(&copy);
    sh_modpublish_save_seen(text, len);
    (void)sh_modpublish_save_tag(LOCAL_ID, MODEL);
    pass = sh_modpublish_after_save(EDITOR);
    g_slot[0] = g_uploaded[0] = 0;
    if (text && len < sizeof g_slot) { memcpy(g_slot, text, len); g_slot[len] = 0; }
    /* the cloud save reads the slot back to upload it: the published copy */
    unsigned sum = 0;
    CHECK(!sh_modpublish_cloud_checksum(EDITOR, &sum));
    up = pass && text && !g_cloud_skip && sh_modpublish_cloud_checksum((void *)(uintptr_t)F.token, &sum) ? sh_modpublish_cloud_text(LOCAL_ID, text, len, &ul) : NULL;
    if (up) CHECK(sum == f_decl_hash(up, (long long)ul));
    if (up && ul < sizeof g_uploaded) { memcpy(g_uploaded, up, ul); g_uploaded[ul] = 0; }
    else if (!up && text && len < sizeof g_uploaded) { memcpy(g_uploaded, text, len); g_uploaded[len] = 0; }
    if (up) HeapFree(GetProcessHeap(), 0, up);
    if (text) HeapFree(GetProcessHeap(), 0, text);
    sh_modmanifest_list_free(&rows);
    return pass;
}

/* The product record holds `needle` in a section (canonical JSON). */
static int section_contains(const char *store, const char *section, const char *needle)
{
    char *text = NULL;
    int hit = sh_mb_record_get(store, section, &text) == 1 && text && strstr(text, needle) != NULL;
    free(text);
    return hit;
}

static int make_sized(const char *path, unsigned long long size)
{
    HANDLE h = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    LARGE_INTEGER at;
    int ok;
    if (h == INVALID_HANDLE_VALUE) return 0;
    at.QuadPart = (LONGLONG)size;
    ok = SetFilePointerEx(h, at, NULL, FILE_BEGIN) && SetEndOfFile(h);
    CloseHandle(h);
    return ok;
}

/* One publish of the rows in g_rows through the hold, answering `answer` if asked; returns with the hold idle. */
static void publish(int answer)
{
    int i;
    F.answer = answer;
    CHECK(sh_modpublish_finish_gate(EDITOR, 1) == 1);
    for (i = 0; i < 3000 && sh_modpublish_holding(); i++) {
        sh_modpublish_poll();
        sh_modpublish_editor_tick(EDITOR);   /* the frame after the engine's, where the screens close */
        Sleep(5);
    }
}

/* Tick until the condition holds, the editor's frame running too. */
#define PUMP_FRAMES_UNTIL(cond) do {                                              \
    int pump_i_;                                                                  \
    for (pump_i_ = 0; pump_i_ < 3000 && !(cond); pump_i_++) {                     \
        sh_modpublish_poll(); sh_modpublish_editor_tick(EDITOR); Sleep(5);        \
    }                                                                             \
} while (0)

static int sweeps;
static void schedule_sweep(void) { sweeps++; }

int main(int argc, char **argv)
{
    char tmp[MAX_PATH], store[MAX_PATH * 2], cache[MAX_PATH * 2], path[MAX_PATH * 2];
    wchar_t wtmp[MAX_PATH * 2];
    g_echo = argc > 1 && !strcmp(argv[1], "-v");

    CHECK(mt_temp_dir("modpublish", tmp, sizeof tmp));
    MultiByteToWideChar(CP_ACP, 0, tmp, -1, wtmp, MAX_PATH * 2);
    sh_config_test_set_local_appdata(wtmp);
    CHECK(sh_config_init() == 1);
    _snprintf_s(store, sizeof store, _TRUNCATE, "%s\\mods", tmp);
    _snprintf_s(cache, sizeof cache, _TRUNCATE, "%s\\published-maps", tmp);
    CreateDirectoryA(cache, NULL);
    CHECK(sh_ms_set_root(store));
    CHECK(modnet_set_base_url("http://127.0.0.1:9/"));   /* nothing here reaches it: the store is the fake */
    /* Copy to My Maps reads the same cache as the game's FSPATH_CACHE write. */
    bind_game_paths(NULL, tmp, 0);
    char *downloaded = sh_modpublish_cache_path("item", "rev");
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\base\\doomsnapmaps\\published-maps\\item_rev_map.decl", tmp);
    CHECK(downloaded && !strcmp(downloaded, path));
    free(downloaded);
    bind_game_paths("", NULL, 0);
    CHECK(sh_modpublish_cache_path("item", "rev") == NULL);
    sh_modpublish_test_set_cache_root(cache);
    sh_modpublish_test_set_rows_for(t_rows_for);
    sh_modpin_set_folder(no_folder, NULL);
    set_ops();
    fc_reset();
    memset(&F, 0, sizeof F);
    F.token = 0xED17;
    F.tag_result = 1;
    F.query_start = 1;

    printf("-- the sentences\n");
    {
        char q[256];
        sh_modpublish_compose_question(q, sizeof q, 212ull * 1024 * 1024);
        CHECK(!strcmp(q, "Publishing uploads 212 MB of mod content that the mod store does not have yet. Publish?"));
        sh_modpublish_compose_question(q, sizeof q, 300ull * 1024);
        CHECK(!strcmp(q, "Publishing uploads 1 MB of mod content that the mod store does not have yet. Publish?"));
        sh_modpublish_progress_text(q, sizeof q, 84ull * 1024 * 1024, 212ull * 1024 * 1024);
        CHECK(!strcmp(q, "Uploading mod content: 84 of 212 MB."));
        sh_modpublish_progress_text(q, sizeof q, 0, 0);
        CHECK(!strcmp(q, "Preparing this map's mod content."));
        sh_modpublish_size_text(q, sizeof q, 512);
        CHECK(!strcmp(q, "512 bytes"));
    }

    printf("-- the description notice: one first line, written once; a vanilla map's description untouched\n");
    {
        char *t;
        t = sh_modpublish_with_notice("Fight!");
        CHECK(t && !strcmp(t, "Needs Snapmap+: snapmapplus.com\nFight!"));
        CHECK(t && sh_modpublish_with_notice(t) == NULL);
        free(t);
        t = sh_modpublish_with_notice("");
        CHECK(t && !strcmp(t, SH_MODPUBLISH_NOTICE));
        CHECK(t && sh_modpublish_with_notice(t) == NULL);
        free(t);
        t = sh_modpublish_with_notice(NULL);
        CHECK(t && !strcmp(t, SH_MODPUBLISH_NOTICE));
        free(t);
        CHECK(sh_modpublish_with_notice("Needs Snapmap+: snapmapplus.com") == NULL);
        CHECK(sh_modpublish_with_notice("Needs Snapmap+: snapmapplus.com\r\nFight!") == NULL);
        t = sh_modpublish_with_notice("Needs Snapmap+: snapmapplus.community");
        CHECK(t && !strncmp(t, SH_MODPUBLISH_NOTICE, sizeof SH_MODPUBLISH_NOTICE - 1));
        free(t);
        /* DOOM's publish page takes 128 bytes: a long text keeps its first 96 after the notice, never half a character */
        {
            char longd[300];
            size_t k;
            CHECK(SH_MODPUBLISH_NOTICE_ROOM == 96);
            for (k = 0; k < 200; k++) longd[k] = (char)('a' + k % 26);
            longd[200] = 0;
            t = sh_modpublish_with_notice(longd);
            CHECK(t && strlen(t) == SH_MODPUBLISH_DESCRIPTION_MAX && !strncmp(t + 32, longd, 96));
            CHECK(t && sh_modpublish_with_notice(t) == NULL);
            free(t);
            memcpy(longd, SH_MODPUBLISH_NOTICE_LINE "\r\n", sizeof SH_MODPUBLISH_NOTICE);
            t = sh_modpublish_with_notice(longd);
            CHECK(t && strlen(t) == SH_MODPUBLISH_DESCRIPTION_MAX && !memcmp(t, longd, strlen(t)));
            free(t);
            memcpy(longd, SH_MODPUBLISH_NOTICE, sizeof SH_MODPUBLISH_NOTICE - 1);
            memcpy(longd + 127, "\xe2\x82\xac", 3);
            t = sh_modpublish_with_notice(longd);
            CHECK(t && strlen(t) == 127 && !memcmp(t, longd, 127) && !sh_modpublish_with_notice(t));
            free(t);
            /* a two-byte character straddling byte 96 is left out whole */
            memset(longd, 'x', 95);
            longd[95] = (char)0xC3;
            longd[96] = (char)0xA9;
            strcpy_s(longd + 97, sizeof longd - 97, " and more text past the bound");
            t = sh_modpublish_with_notice(longd);
            CHECK(t && strlen(t) == 32 + 95 && (unsigned char)t[strlen(t) - 1] == 'x');
            free(t);
            /* exactly 96 bytes is kept whole */
            memset(longd, 'y', 96);
            longd[96] = 0;
            t = sh_modpublish_with_notice(longd);
            CHECK(t && strlen(t) == SH_MODPUBLISH_DESCRIPTION_MAX);
            free(t);
        }
        /* a publish's save of a map with no row and no product use */
        strcpy_s(g_description, sizeof g_description, "Plain map.");
        sh_modpublish_publish_started(LOCAL_ID);
        sh_modpublish_save_seen(EMPTY_MAP, strlen(EMPTY_MAP));
        (void)sh_modpublish_save_tag(LOCAL_ID, MODEL);
        CHECK(!strcmp(g_description, "Plain map."));
    }

    printf("-- a map without mod rows publishes as the engine would\n");
    {
        sh_modmanifest_list_free(&g_rows);
        CHECK(sh_modpublish_finish_gate(EDITOR, 0) == 0);   /* FINISH goes on as the game's */
        CHECK(sh_modpublish_publish_start(EDITOR, 0) == 1);
        CHECK(!sh_modpublish_holding() && F.busy_calls == 0 && g_fc.plans == 0 && !sh_modpublish_test_pin_armed());
        sh_modpublish_save_seen(EMPTY_MAP, strlen(EMPTY_MAP));
        CHECK(sh_modpublish_after_save(EDITOR) == 1);
        sh_modpublish_feed_post((void *)(uintptr_t)F.token, "aaaaaaaaaaaaaaaaaaaaaaa1", "r1");
        PUMP_UNTIL(idle_all());
        CHECK(g_fc.claims == 0 && g_fc.releases == 0);
    }

    printf("-- units the store holds: held under the pacifier, then the engine's publish; its save pins\n");
    {
        size_t mark = g_log_n;
        rows_pinned(1);
        F.busy_seen[0] = 0;
        CHECK(sh_modpublish_finish_gate(EDITOR, 1) == 1);
        CHECK(sh_modpublish_holding() && sh_modpublish_test_state() == 1 && F.starts == 0);
        CHECK(F.busy_on && !strcmp(F.busy, "Preparing this map's mod content."));
        CHECK(sh_modpublish_finish_gate(EDITOR, 1) == 1 && F.starts == 0);   /* a second PUBLISH waits */
        CHECK(sh_modpublish_publish_start(EDITOR, 1) == 0 && F.starts == 0);
        PUMP_FRAMES_UNTIL(!sh_modpublish_holding());
        CHECK(F.starts == 1 && F.resumed_pass == 1 && F.overwrite == 1 && !F.busy_on && F.asks == 0);
        CHECK(g_fc.plans == 1 && g_fc.uploads == 0 && g_fc.signers >= 1);
        CHECK(strstr(g_log + mark, "2 unit(s): 2 held by the store, 0 to upload") != NULL);
        CHECK(sh_modpublish_test_pin_armed());
        CHECK(engine_save() == 1);
        CHECK(!sh_modpublish_test_pin_armed());
        CHECK(sh_modpublish_test_context_units() == 2);
        CHECK(F.tag_calls == 1 && F.tags_present);
        sh_modpublish_feed_post((void *)(uintptr_t)F.token, "aaaaaaaaaaaaaaaaaaaaaaa1", "rev1");
        PUMP_UNTIL(idle_all());
        CHECK(g_fc.claims == 1 && !strcmp(g_fc.claim_ref, "aaaaaaaaaaaaaaaaaaaaaaa1") && g_fc.claim_n == 2);
        CHECK(!strcmp(g_fc.claim_units[0], UNIT_T) && !strcmp(g_fc.claim_units[1], UNIT_M));
        CHECK(g_menu_notice[0] == 0);
        /* only the resumed publish's save pins: a later plain save does not */
        CHECK(sh_modpublish_pin_save(&g_rows, EMPTY_MAP, strlen(EMPTY_MAP)) == 0);
    }

    printf("-- vanilla and feature-only maps keep native cloud text and checksums\n");
    {
        const void *edit = (void *)(uintptr_t)F.token;
        int plans = g_fc.plans, claims = g_fc.claims, signers = g_fc.signers;
        sh_modmanifest_list_free(&g_rows);
        g_cloud_unhooked = 1;   /* no pin, no dependency on the cloud relay */
        for (int existing = 0; existing <= 1; existing++) {
            strcpy_s(F.cloud, sizeof F.cloud, existing ? "saved-cloud" : "");
            for (int feature = 0; feature <= 1; feature++) {
                size_t length = 1;
                unsigned sum = 0;
                g_rows.uses = feature ? SH_MODMANIFEST_USES_MODULE_SIZES : 0;
                strcpy_s(g_description, sizeof g_description, "Map.");
                F.tags_present = !feature;
                sh_modpublish_cloud_sum_note(LOCAL_ID, 123);
                CHECK(!sh_modpublish_finish_gate(EDITOR, existing));
                CHECK(sh_modpublish_publish_start(EDITOR, existing));
                CHECK(!sh_modpublish_holding() && !sh_modpublish_test_pin_armed());
                CHECK(!sh_modpublish_cloud_sum_take(LOCAL_ID, &sum));
                sh_modpublish_publish_started(LOCAL_ID);
                CHECK(engine_save() && !sh_modpublish_test_context_units());
                CHECK(feature || !strcmp(g_slot, EMPTY_MAP));
                CHECK(F.tags_present == feature && !strcmp(g_slot, g_uploaded));
                CHECK(!!strstr(g_description, SH_MODPUBLISH_NOTICE_LINE) == feature);
                CHECK(!!strstr(g_slot, "module-sizes") == feature && !strstr(g_slot, "\"units\""));
                CHECK(!sh_modpublish_cloud_checksum(edit, &sum));
                sh_modpublish_cloud_sum_note(LOCAL_ID, 456);
                char *copy = sh_modpublish_cloud_text(LOCAL_ID, g_slot, strlen(g_slot), &length);
                CHECK(!copy && !length && !sh_modpublish_cloud_sum_take(LOCAL_ID, &sum));
                if (copy) HeapFree(GetProcessHeap(), 0, copy);
                sh_modpublish_feed_post((void *)edit, "aaaaaaaaaaaaaaaaaaaaaaa4", "rev4");
                PUMP_UNTIL(idle_all());
            }
        }
        CHECK(g_fc.plans == plans && g_fc.claims == claims && g_fc.signers == signers);
        g_cloud_unhooked = 0;
        F.cloud[0] = 0;
        g_rows.uses = 0;
    }

    printf("-- stock content: its units are claimed first and named by the published copy alone\n");
    {
        sh_modmanifest_row row;
        const char *roots[2] = { "art/campaign/rock", "campaign/thing" };
        const char *units[2] = { UNIT_M, UNIT_T };
        int claims = g_fc.claims;
        sh_modmanifest_list_free(&g_rows);
        memset(&row, 0, sizeof row);
        strcpy_s(row.salt, sizeof row.salt, SH_MODMANIFEST_STOCK_SALT);
        CHECK(sh_modmanifest_row_set_name(&row, SH_MODMANIFEST_STOCK_NAME));
        CHECK(sh_modmanifest_row_pin(&row, roots, units, 2));
        CHECK(sh_modmanifest_list_add(&g_rows, &row));
        sh_modmanifest_row_free(&row);
        CHECK(sh_modpublish_finish_gate(EDITOR, 1) == 1 && sh_modpublish_holding());
        PUMP_FRAMES_UNTIL(!sh_modpublish_holding());
        CHECK(sh_modpublish_test_pin_armed());
        strcpy_s(g_description, sizeof g_description, "Fight through the foundry.");
        sh_modpublish_publish_started(LOCAL_ID);
        CHECK(engine_save() == 1);
        CHECK(sh_modpublish_test_context_units() == 2);
        /* a modded map's published description begins with the notice, once */
        CHECK(!strcmp(g_description, "Needs Snapmap+: snapmapplus.com\nFight through the foundry."));
        sh_modpublish_publish_started(LOCAL_ID);
        sh_modpublish_save_seen(g_slot, strlen(g_slot));
        (void)sh_modpublish_save_tag(LOCAL_ID, MODEL);
        CHECK(!strcmp(g_description, "Needs Snapmap+: snapmapplus.com\nFight through the foundry."));
        /* the slot: the word, no unit; the published copy: one unit per stock name */
        CHECK(strstr(g_slot, "\"uses\":[\"stock-content\"]") && !strstr(g_slot, "\"units\""));
        CHECK(strstr(g_uploaded, "\"units\":{\"art/campaign/rock\":\"" UNIT_M "\",\"campaign/thing\":\"" UNIT_T "\"}"));
        CHECK(!strstr(g_uploaded, "\"mod\":\"" SH_MODMANIFEST_STOCK_SALT "\""));
        sh_modpublish_feed_post((void *)(uintptr_t)F.token, "aaaaaaaaaaaaaaaaaaaaaaa3", "rev3");
        PUMP_UNTIL(idle_all());
        CHECK(g_fc.claims == claims + 1 && g_fc.claim_n == 2);
        rows_pinned(1);
    }

    printf("-- units the store lacks: asked once; No leaves the map unpublished\n");
    {
        int starts = F.starts, fails = F.fails;
        fc_set_unit(UNIT_M, MODCLAIM_MISSING, 212ull * 1024 * 1024);
        F.toast[0] = 0;
        publish(2);   /* declined */
        CHECK(F.asks == 1 && F.ask_buttons == 6);
        CHECK(!strcmp(F.asked, "Publishing uploads 212 MB of mod content that the mod store does not have yet. Publish?"));
        CHECK(F.starts == starts && F.fails == fails && !F.busy_on && F.toast[0] == 0);
        CHECK(g_fc.uploads == 0 && !sh_modpublish_test_pin_armed());
        CHECK(strstr(g_log, "not started: the author chose not to upload") != NULL);
    }

    printf("-- Yes uploads with progress on the pacifier, then the engine's publish\n");
    {
        int starts = F.starts;
        F.busy_seen[0] = 0;
        size_t mark = g_log_n;
        g_fc.upload_delay_ms = 400;
        publish(1);
        CHECK(F.asks == 2 && g_fc.uploads == 1 && g_fc.uploaded_bytes == 212ull * 1024 * 1024);
        /* the summary counts what this publish sent, not the emptied hold */
        CHECK(strstr(g_log + mark, "MODS: publish: uploaded 1 unit(s), 212.0 MB (222298112 bytes)") != NULL);
        if (!strstr(g_log + mark, "MODS: publish: uploaded 1 unit(s)")) printf("%s\n", g_log + mark);
        CHECK(strstr(F.busy_seen, "Uploading mod content: 0 of 212 MB.\n") != NULL);
        CHECK(strstr(F.busy_seen, "of 212 MB.\n") != NULL);
        CHECK(F.starts == starts + 1 && !F.busy_on);
        CHECK(engine_save() == 1);
        sh_modpublish_feed_post((void *)(uintptr_t)F.token, "aaaaaaaaaaaaaaaaaaaaaaa1", "rev2");
        PUMP_UNTIL(idle_all());
        CHECK(g_fc.claims == 3 && g_fc.claim_n == 2);
        g_fc.upload_delay_ms = 0;
        /* held now: the next publish asks nothing */
        publish(0);
        CHECK(F.asks == 2 && F.starts == starts + 2);
        CHECK(engine_save() == 1);
        sh_modpublish_feed_post((void *)(uintptr_t)F.token, "aaaaaaaaaaaaaaaaaaaaaaa1", "rev3");
        PUMP_UNTIL(idle_all());
    }

    printf("-- a refused upload refuses the publish with the store's sentence\n");
    {
        int starts = F.starts;
        fc_set_unit(UNIT_M, MODCLAIM_MISSING, 5ull * 1024 * 1024);
        g_fc.upload_code = MODNET_E_REFUSED;
        strcpy_s(g_fc.why, sizeof g_fc.why, "This mod content is over the mod store's size limit for one map.");
        publish(1);
        CHECK(F.starts == starts && !F.busy_on);
        CHECK(!strcmp(F.toast, "The map was not published. This mod content is over the mod store's size limit for one map."));
        /* the store's text with no capital or full stop is made one sentence */
        g_fc.upload_code = MODNET_E_REFUSED;
        strcpy_s(g_fc.why, sizeof g_fc.why, "over the size limit");
        publish(1);
        CHECK(!strcmp(F.toast, "The map was not published. Over the size limit."));
        /* the store sent no text: the client's own stand-in reads as a clause of the plain reason, never "refused by the store" */
        g_fc.upload_code = MODNET_E_REFUSED;
        strcpy_s(g_fc.why, sizeof g_fc.why, modnet_code_text(MODNET_E_REFUSED));
        publish(1);
        CHECK(!strcmp(F.toast, "The map was not published: the mod store refused it; use Send feedback in the Snapmap+ window."));
        g_fc.why[0] = 0;
    }

    printf("-- Claim First: a store that does not answer stops the publish; a claim that fails after it is queued\n");
    {
        int starts = F.starts, protects, qf;
        g_menu_notice[0] = 0;
        /* the upload did not finish: nothing is published, the sentence is the store's (unreachable stops it) */
        g_fc.upload_code = MODNET_E_UNAVAILABLE;
        publish(1);
        CHECK(F.starts == starts && !strncmp(F.toast, "The map was not published: ", 27));
        CHECK(g_fc.nprov == 0 && !sh_modpublish_test_provisional()[0]);
        /* the preparation got no answer: the same */
        g_fc.plan_code = MODNET_E_TIMEOUT;
        publish(0);
        CHECK(F.starts == starts && !strncmp(F.toast, "The map was not published: ", 27));
        fc_set_unit(UNIT_M, MODCLAIM_HELD, 0);
        /* the provisional claim got no acknowledgement: the same, and nothing is left recorded */
        protects = g_fc.protects;
        g_fc.protect_code = MODNET_E_NET;
        publish(0);
        CHECK(g_fc.protects == protects + 1 && F.starts == starts && !strncmp(F.toast, "The map was not published: ", 27));
        CHECK(g_fc.nprov == 0);
        /* the key's quota: its own sentence */
        g_fc.protect_code = MODNET_E_QUOTA;
        publish(0);
        CHECK(F.starts == starts && strstr(F.toast, "publishing key has used all of its storage") != NULL);
        /* acknowledged: the engine publishes, and the provisional claim travels with the publish */
        publish(0);
        CHECK(F.starts == starts + 1 && g_fc.nprov == 1 && g_fc.prov[0].claimed && g_fc.prov[0].n == 2);
        CHECK(!strcmp(sh_modpublish_test_provisional(), g_fc.prov[0].ref));
        CHECK(engine_save() == 1);
        g_fc.claim_code = MODNET_E_UNAVAILABLE;
        g_menu_notice[0] = 0;
        qf = g_fc.queued_failed;
        sh_modpublish_feed_post((void *)(uintptr_t)F.token, "bbbbbbbbbbbbbbbbbbbbbbb2", "rev1");
        PUMP_UNTIL(idle_all());
        /* the claim that fails after the publish is queued with its cause; the content stays protected */
        CHECK(!strcmp(g_menu_notice, "The map is published and its mod content is in the mod store; Snapmap+ finishes "
                                     "linking them the next time DOOM starts."));
        CHECK(g_fc.queued_failed == qf + 1 && g_fc.last_queued_code == MODNET_E_UNAVAILABLE);
        CHECK(!strcmp(g_fc.queued_ref, "bbbbbbbbbbbbbbbbbbbbbbb2") && g_fc.queued_n == 2);
        CHECK(g_fc.promotes >= 1 && g_fc.nprov == 1 && !strcmp(g_fc.prov[0].item, "bbbbbbbbbbbbbbbbbbbbbbb2"));
        CHECK(strstr(g_log, "(queued; retried at the next start)") != NULL);
        g_fc.nprov = 0;
    }

    printf("-- a retired client and a key that cannot be made refuse with one sentence\n");
    {
        int starts = F.starts;
        g_fc.plan_code = MODNET_E_RETIRED;
        publish(0);
        CHECK(F.starts == starts && !strcmp(F.toast, MODNET_RETIRED_SENTENCE));
        g_fc.signer_fails = 1;
        publish(0);
        CHECK(F.starts == starts &&
              !strcmp(F.toast, "The map was not published: Snapmap+ could not use your publishing key; restore it from your "
                               "backup in the Settings menu."));
    }

    printf("-- a claim the store will not take after the publish: said once, with its reason\n");
    {
        int starts = F.starts;
        g_menu_notice[0] = 0;
        publish(0);
        CHECK(F.starts == starts + 1);
        CHECK(engine_save() == 1);
        g_fc.claim_code = MODNET_E_FORBIDDEN;
        sh_modpublish_feed_post((void *)(uintptr_t)F.token, "bbbbbbbbbbbbbbbbbbbbbbb3", "rev1");
        PUMP_UNTIL(idle_all());
        CHECK(!strcmp(g_menu_notice, "The map is published and its mod content is in the mod store, but Snapmap+ could "
                                     "not link them: the mod store did not accept your publishing key for this map; restore "
                                     "the key that published it from its backup (Settings menu)."));
        CHECK(strlen(g_menu_notice) < 255);
        CHECK(strstr(g_log, "(queued; asked again in a day)") != NULL && g_fc.last_queued_code == MODNET_E_FORBIDDEN);
        g_fc.nprov = 0;
    }

    printf("-- a missing or removed pin never starts a partial publish or replaces the previous claim\n");
    {
        int starts = F.starts, claims = g_fc.claims, releases = g_fc.releases;
        g_menu_notice[0] = 0;
        F.toast[0] = 0;
        fc_set_unit(UNIT_T, MODCLAIM_ABSENT, 0);
        publish(0);
        CHECK(F.starts == starts && !g_menu_notice[0] && strstr(F.toast, "Tyrant from Eternal Demons"));
        fc_set_unit(UNIT_T, MODCLAIM_REMOVED, 0);
        publish(0);
        CHECK(F.starts == starts && strstr(F.toast, "removed from the mod store"));
        rows_whole();
        fc_set_unit(UNIT_T, MODCLAIM_ABSENT, 0);
        publish(0);
        CHECK(F.starts == starts && strstr(F.toast, "Eternal Demons"));
        CHECK(g_fc.claims == claims && g_fc.releases == releases);
        fc_set_unit(UNIT_T, MODCLAIM_HELD, 0);
        /* A repair can now publish the whole map. Unpublish below releases this claim. */
        publish(0);
        CHECK(F.starts == starts + 1 && engine_save() == 1);
        sh_modpublish_feed_post((void *)(uintptr_t)F.token, "ccccccccccccccccccccccc3", "rev4");
        PUMP_UNTIL(idle_all());
        CHECK(g_fc.claim_n == 1 && !strcmp(g_fc.claim_units[0], UNIT_T));
    }

    printf("-- an unavailable author folder cannot produce a new stand-in publish\n");
    {
        int starts = F.starts, plans = g_fc.plans, claims = g_fc.claims;
        F.toast[0] = 0;
        rows_local();
        publish(0);
        CHECK(F.starts == starts && g_fc.plans == plans && !sh_modpublish_holding());
        CHECK(strstr(F.toast, "Hellguard from Hell Guards"));
        CHECK(g_fc.claims == claims);

        /* A separate detour preventing the slot read still cannot replace the item's claim. */
        rows_pinned(1);
        publish(0);
        g_cloud_skip = 1;
        CHECK(engine_save() == 1);
        g_cloud_skip = 0;
        size_t mark = g_log_n;
        sh_modpublish_feed_post((void *)(uintptr_t)F.token, "ccccccccccccccccccccccc4", "rev3");
        PUMP_UNTIL(idle_all());
        CHECK(strstr(g_log + mark, "the cloud save's read of the slot never reached Snapmap+") != NULL);
        CHECK(g_fc.claims == claims);
        g_fc.nprov = 0;
    }

    printf("-- the editor leaving abandons the held publish\n");
    {
        int starts = F.starts;
        fc_set_unit(UNIT_M, MODCLAIM_MISSING, 1024 * 1024);
        F.answer = 0;   /* the question stays open */
        CHECK(sh_modpublish_finish_gate(EDITOR, 1) == 1);
        PUMP_UNTIL(sh_modpublish_test_state() == 3);
        F.token = 0;
        sh_modpublish_poll();
        CHECK(!sh_modpublish_holding() && F.starts == starts && strstr(g_log, "abandoned: the editor left the map"));
        F.token = 0xED18;
        PUMP_UNTIL(idle_all());
        fc_set_unit(UNIT_M, MODCLAIM_HELD, 0);
    }

    printf("-- S7 at FINISH: the publish holds with the screens up and asks over them, the only shape (R-LB1)\n");
    {
        int starts = F.starts;
        size_t mark = g_log_n;
        /* a map without mod rows: FINISH goes on as the game's */
        sh_modmanifest_list_free(&g_rows);
        CHECK(sh_modpublish_finish_gate(EDITOR, 1) == 0 && !sh_modpublish_holding());
        rows_pinned(1);

        /* every unit held: no question; the screens close and the publish starts in the editor's frame */
        memset(&FF, 0, sizeof FF);
        FF.busy_blocks = 1;
        CHECK(sh_modpublish_finish_gate(EDITOR, 1) == 1);
        CHECK(sh_modpublish_holding() && sh_modpublish_test_state() == 1 && F.busy_on && FF.closes == 0);
        CHECK(sh_modpublish_finish_gate(EDITOR, 1) == 1);   /* a second PUBLISH waits for it */
        PUMP_UNTIL(sh_modpublish_test_state() == 5);
        CHECK(sh_modpublish_test_state() == 5 && F.starts == starts && FF.closes == 0 && F.busy_on);
        sh_modpublish_editor_tick((void *)(uintptr_t)0x9999);   /* another editor's frame does nothing */
        CHECK(sh_modpublish_test_state() == 5);
        sh_modpublish_editor_tick(EDITOR);
        CHECK(!sh_modpublish_holding() && FF.closes == 1 && F.starts == starts + 1 && F.resumed_pass == 1 &&
              F.overwrite == 1 && !F.busy_on && FF.asks == 0);
        /* in the frame's own order: the screens' close, PublishStart, then its success event */
        CHECK(FF.dones == 1 && FF.starts_at_close == starts && FF.starts_at_done == starts + 1);
        CHECK(strstr(g_log + mark, "publish held at FINISH: preparing 1 row(s)") != NULL);
        CHECK(strstr(g_log + mark, "the publish screens close and the publish starts") != NULL);
        CHECK(engine_save() == 1);
        sh_modpublish_feed_post((void *)(uintptr_t)F.token, "ddddddddddddddddddddddd1", "rev1");
        PUMP_UNTIL(idle_all());

        /* units the store lacks: asked in the editor's dialog over the screens; No leaves them as they were */
        fc_set_unit(UNIT_M, MODCLAIM_MISSING, 5ull * 1024 * 1024);
        memset(&FF, 0, sizeof FF);
        FF.busy_blocks = 1;
        FF.answer = 2;
        F.toast[0] = 0;
        starts = F.starts;
        CHECK(sh_modpublish_finish_gate(EDITOR, 0) == 1);
        PUMP_UNTIL(sh_modpublish_test_state() >= 2);
        /* prepared: the pacifier stays up until the tick that raises the question, so the screens take no input */
        CHECK(sh_modpublish_test_state() == 2 && F.busy_on && FF.asks == 0);
        PUMP_UNTIL(!sh_modpublish_holding());
        CHECK(FF.asks == 1 && FF.yes_no == 1 && !strcmp(FF.title, "Mod content to upload"));
        CHECK(!strcmp(FF.text, "Publishing uploads 5 MB of mod content that the mod store does not have yet. Publish?"));
        CHECK(F.starts == starts && FF.closes == 0 && FF.clears == 1 && !F.busy_on && F.toast[0] == 0);
        CHECK(!sh_modpublish_test_pin_armed());

        /* Yes: the upload with progress on the pacifier over the screens, then they close and the publish starts */
        memset(&FF, 0, sizeof FF);
        FF.busy_blocks = 1;
        FF.answer = 1;
        F.busy_seen[0] = 0;
        g_fc.upload_delay_ms = 200;
        {
            int uploads = g_fc.uploads;
            CHECK(sh_modpublish_finish_gate(EDITOR, 0) == 1);
            PUMP_UNTIL(sh_modpublish_test_state() == 5);
            CHECK(FF.asks == 1 && g_fc.uploads == uploads + 1 && F.starts == starts && FF.closes == 0);
            CHECK(strstr(F.busy_seen, "Uploading mod content: 0 of 5 MB.\n") != NULL);
            sh_modpublish_editor_tick(EDITOR);
            CHECK(!sh_modpublish_holding() && FF.closes == 1 && F.starts == starts + 1 && F.overwrite == 0);
        }
        g_fc.upload_delay_ms = 0;
        CHECK(engine_save() == 1);
        sh_modpublish_feed_post((void *)(uintptr_t)F.token, "ddddddddddddddddddddddd1", "rev2");
        PUMP_UNTIL(idle_all());

        /* a refusal is the editor's one-button dialog over the screens; the toast when that cannot show */
        fc_set_unit(UNIT_M, MODCLAIM_MISSING, 5ull * 1024 * 1024);
        memset(&FF, 0, sizeof FF);
        FF.answer = 1;
        F.toast[0] = 0;
        starts = F.starts;
        g_fc.upload_code = MODNET_E_REFUSED;
        strcpy_s(g_fc.why, sizeof g_fc.why, "over the size limit");
        CHECK(sh_modpublish_finish_gate(EDITOR, 1) == 1);
        PUMP_UNTIL(!sh_modpublish_holding());
        CHECK(F.starts == starts && FF.closes == 0 && FF.clears == 1 && FF.asks == 2 && FF.yes_no == 0);
        CHECK(!strcmp(FF.title, "(publish failed)") && !strcmp(FF.text, "The map was not published. Over the size limit."));
        memset(&FF, 0, sizeof FF);
        FF.answer = 1;
        FF.refuse_one_button = 1;
        g_fc.upload_code = MODNET_E_REFUSED;
        strcpy_s(g_fc.why, sizeof g_fc.why, "over the size limit");
        CHECK(sh_modpublish_finish_gate(EDITOR, 1) == 1);
        PUMP_UNTIL(!sh_modpublish_holding());
        CHECK(F.starts == starts && !strcmp(F.toast, "The map was not published. Over the size limit."));
        g_fc.why[0] = 0;

        /* the editor leaving abandons it, the question open */
        memset(&FF, 0, sizeof FF);
        FF.answer = 0;
        CHECK(sh_modpublish_finish_gate(EDITOR, 1) == 1);
        PUMP_UNTIL(sh_modpublish_test_state() == 3);
        CHECK(sh_modpublish_test_state() == 3 && FF.asks == 1);
        F.token = 0;
        sh_modpublish_poll();
        CHECK(!sh_modpublish_holding() && F.starts == starts && FF.closes == 0);
        F.token = 0xED19;
        PUMP_UNTIL(idle_all());
        fc_set_unit(UNIT_M, MODCLAIM_HELD, 0);

        /* no editor frame comes (its hook not installed): the tick closes the screens and starts it itself */
        memset(&FF, 0, sizeof FF);
        mark = g_log_n;
        CHECK(sh_modpublish_finish_gate(EDITOR, 1) == 1);
        PUMP_UNTIL(!sh_modpublish_holding());
        CHECK(FF.closes == 1 && F.starts == starts + 1);
        CHECK(strstr(g_log + mark, "no editor frame came to close the publish screens") != NULL);
        CHECK(engine_save() == 1);
        sh_modpublish_feed_post((void *)(uintptr_t)F.token, "ddddddddddddddddddddddd1", "rev3");
        PUMP_UNTIL(idle_all());

        /* one shape: a map with mods that reaches PublishStart without its FINISH hold (FINISH did not bind) is not
         * published, with one sentence; a vanilla map still is */
        {
            int fails = F.fails, plans = g_fc.plans;
            F.toast[0] = 0;
            CHECK(sh_modpublish_publish_start(EDITOR, 1) == 0 && !sh_modpublish_holding() && F.fails == fails + 1);
            CHECK(g_fc.plans == plans && !strcmp(F.toast, "The map was not published: Snapmap+ cannot send its mod "
                                                          "content with this game version. Use Send feedback in the "
                                                          "Snapmap+ window."));
        }
    }

    printf("-- the author's own map: the slot keeps its local rows, the published copy is pinned, and a republish after the folder changed claims the new unit (R-LB1 F6)\n");
    {
        static const char V1[] = "{\r\n\tvalue = \"first\";\r\n}";
        static const char V2[] = "{\r\n\tvalue = \"second\";\r\n}";
        char src[MAX_PATH * 2], key[HO_TEXT + 1], cause[HO_TEXT], folder[MAX_PATH * 2] = "", first[65] = "", now[65] = "";
        sh_ms_install_stats st;
        sh_ms_list l;
        sh_mb_bundle b;
        sh_modmanifest_row row;
        size_t i;
        int starts = F.starts, claims = g_fc.claims, releases_before = 0;
        _snprintf_s(src, sizeof src, _TRUNCATE, "%s\\repub-src", tmp);
        CreateDirectoryA(src, NULL);
        mt_write(src, "mod.json", "{\"name\":\"Repub Tyrant\",\"snapmap-plus\":{\"format\":2,\"salt\":\"repubm01\"}}");
        mt_write(src, "entities\\tyrant.decl", V1);
        memset(&b, 0, sizeof b);
        CHECK(HO2(key, cause, sh_ms_install_from_folder(src, NULL, HO_P(0), &st, &b, HO_P(1))));
        CHECK(sh_modserve_index_build(store) >= 1);
        sh_cache_set_mods_root(store);      /* the content cache the units go to */
        sh_modserve_set_blob_source(sh_cache_file_source, sh_cache_local_changed);
        sh_modpin_set_folder(NULL, NULL);   /* the folder the serving index names, as the game's publish uses */
        sh_modpin_set_game(t_game, NULL);
        /* the author's map: a local row of the installed folder */
        memset(&row, 0, sizeof row);
        strcpy_s(row.salt, sizeof row.salt, "repubm01");
        strcpy_s(row.build, sizeof row.build, b.hash);
        sh_modmanifest_row_set_name(&row, "Repub Tyrant");
        sh_modmanifest_row_add_name(&row, "mods/repubm01/tyrant");
        sh_modmanifest_list_free(&g_rows);
        CHECK(sh_modmanifest_list_add(&g_rows, &row));
        sh_modmanifest_row_free(&row);
        sh_mb_free(&b);

        /* the first publish: the store lacks the Tyrant's unit, so it is asked about and uploaded; the slot keeps the
         * local row, the cloud save's read of it is pinned, and that unit is claimed */
        {
            sh_modmanifest_list probe;
            sh_modpin_row_result pr;
            memset(&probe, 0, sizeof probe);
            CHECK(sh_modmanifest_list_add(&probe, &g_rows.rows[0]));
            memset(&pr, 0, sizeof pr);
            CHECK(probe.count && sh_modpin_row(&probe.rows[0], NULL, 0, NULL, &pr) == SH_MODPIN_PINNED &&
                  probe.rows[0].unit_count == 1);
            free(pr.why);
            if (probe.count && probe.rows[0].unit_count) fc_set_unit(probe.rows[0].units[0], MODCLAIM_MISSING, 1024 * 1024);
            sh_modmanifest_list_free(&probe);
        }
        {
            int uploads = g_fc.uploads, asks = F.asks;
            publish(1);
            CHECK(g_fc.uploads == uploads + 1 && F.asks == asks + 1);
        }
        CHECK(F.starts == starts + 1);
        CHECK(engine_save() == 1);
        CHECK(strstr(g_slot, "\"local\":true") && !strstr(g_slot, "\"units\""));
        CHECK(strstr(g_uploaded, "\"units\"") && !strstr(g_uploaded, "\"local\":true"));
        {
            size_t ul = 0;
            char *other;
            unsigned sum = 0;
            /* the request's metadata read takes the published copy's checksum once, for its own slot */
            sh_modpublish_cloud_sum_note(LOCAL_ID, 0x1234abcdu);
            CHECK(!sh_modpublish_cloud_sum_take("ANOTHERSLOT", &sum));
            CHECK(sh_modpublish_cloud_sum_take(LOCAL_ID, &sum) && sum == 0x1234abcdu);
            CHECK(!sh_modpublish_cloud_sum_take(LOCAL_ID, &sum));
            /* another slot's read is left as it is, and forgets a checksum noted for a served copy */
            sh_modpublish_cloud_sum_note(LOCAL_ID, 7);
            {
                size_t mark = g_log_n;
                other = sh_modpublish_cloud_text("ANOTHERSLOT", g_slot, strlen(g_slot), &ul);
                CHECK(other == NULL && !sh_modpublish_cloud_sum_take(LOCAL_ID, &sum));
                /* a read of the wrong slot says so */
                CHECK(strstr(g_log + mark, "the cloud save read slot 'ANOTHERSLOT', not the published slot") != NULL);
            }
            if (other) HeapFree(GetProcessHeap(), 0, other);
        }
        sh_modpublish_feed_post((void *)(uintptr_t)F.token, "eeeeeeeeeeeeeeeeeeeeeee1", "rev1");
        PUMP_UNTIL(idle_all());
        CHECK(g_fc.claims == claims + 1 && g_fc.claim_n == 1 && strstr(g_uploaded, g_fc.claim_units[0]));
        strcpy_s(first, sizeof first, g_fc.claim_units[0]);
        {
            /* after the feed post the slot's reads are its own again */
            size_t ul = 0;
            char *late = sh_modpublish_cloud_text(LOCAL_ID, g_slot, strlen(g_slot), &ul);
            CHECK(late == NULL);
            if (late) HeapFree(GetProcessHeap(), 0, late);
        }

        /* an unchanged republish: the map's text goes up again (its published copy's checksum differs from the slot's),
         * but the mod content the store holds is not asked about or uploaded again, and nothing else is said */
        {
            int uploads = g_fc.uploads, asks = F.asks, claims0 = g_fc.claims;
            g_menu_notice[0] = 0;
            F.toast[0] = 0;
            publish(1);
            CHECK(F.starts == starts + 2 && g_fc.uploads == uploads && F.asks == asks);
            CHECK(engine_save() == 1 && strstr(g_uploaded, first));
            sh_modpublish_feed_post((void *)(uintptr_t)F.token, "eeeeeeeeeeeeeeeeeeeeeee1", "rev1b");
            PUMP_UNTIL(idle_all());
            CHECK(g_fc.claims == claims0 + 1 && g_fc.claim_n == 1 && !strcmp(g_fc.claim_units[0], first));
            CHECK(g_menu_notice[0] == 0 && F.toast[0] == 0);
            starts++;
        }

        /* the author changes the Tyrant in the folder and presses Refresh; the map's row is still local */
        if (sh_ms_enumerate(&l)) {
            for (i = 0; i < l.count; i++)
                if (!_stricmp(l.items[i].salt, "repubm01") && l.items[i].folder) strcpy_s(folder, sizeof folder, l.items[i].folder);
            sh_ms_list_free(&l);
        }
        CHECK(folder[0] != 0);
        {
            sh_modmanifest_list wire = {0};
            sh_modserve_hit hit = {0};
            const char *req = "generated/decls/entitydef/mods/repubm01/tyrant.decl";
            unsigned char *buf = NULL;
            size_t len = 0;
            char sha[65], *blob;
            int complete = 0;
            CHECK(modnet_bg_wait(10000));
            CHECK(sh_modmanifest_read(g_uploaded, strlen(g_uploaded), &wire, NULL) == 1);
            sh_mb_sha256_hex(V1, strlen(V1), sha);
            blob = sh_cache_blob_path(sha);
            CHECK(!blob);
            free(blob);
            if (wire.count) {
                const char *pins[] = {wire.rows[0].build};
                CHECK(sh_cache_composed(pins[0], &complete) && complete);
                sh_modserve_scope_enable(1);
                CHECK(sh_modserve_index_build(store) >= 1);
                (void)sh_modserve_scope_set(pins, 1, 1);
                (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY);
                CHECK(sh_modserve_lookup(req, &hit) && !strcmp(hit.bundle_hash, pins[0]) && strstr(hit.disk_path, folder));
                CHECK(sh_modserve_open(req, &buf, &len) == 1 && len == strlen(V1) && !memcmp(buf, V1, len));
                if (buf) HeapFree(GetProcessHeap(), 0, buf);
                mt_write(folder, "entities\\tyrant.decl", "{\r\n\tvalue = \"other\";\r\n}");
                CHECK(sh_modserve_open_disk(req, &buf, &len) == -1 && !buf && !len);
                CHECK(sh_cache_composed(pins[0], &complete) && !complete);
                (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR);
                (void)sh_modserve_scope_set(NULL, 0, 0);
                sh_modserve_scope_enable(0);
            }
            sh_modmanifest_list_free(&wire);
        }
        mt_write(folder, "entities\\tyrant.decl", V2);
        CHECK(sh_ms_sync(NULL, NULL));
        CHECK(sh_modserve_index_build(store) >= 1);

        /* the republish snapshots the folder's current build: the new unit is uploaded and claimed, and the old one goes
         * only by that claim's replacing the item's set: no release */
        claims = g_fc.claims;
        releases_before = g_fc.releases;
        publish(1);
        CHECK(F.starts == starts + 2);
        CHECK(engine_save() == 1);
        sh_modpublish_feed_post((void *)(uintptr_t)F.token, "eeeeeeeeeeeeeeeeeeeeeee1", "rev2");
        PUMP_UNTIL(idle_all());
        CHECK(g_fc.claims == claims + 1 && g_fc.claim_n == 1 && strstr(g_uploaded, g_fc.claim_units[0]));
        strcpy_s(now, sizeof now, g_fc.claim_units[0]);
        CHECK(first[0] && now[0] && strcmp(first, now));
        CHECK(g_fc.releases == releases_before);
        CHECK(strstr(g_slot, "\"local\":true") && !strstr(g_slot, "\"units\""));

        /* a build whose cloud-save read is not hooked: a map with mods is not published (players would get
         * stand-ins), with no hold and nothing asked of the store */
        {
            int plans = g_fc.plans;
            g_cloud_unhooked = 1;
            F.toast[0] = 0;
            CHECK(sh_modpublish_finish_gate(EDITOR, 1) == 1 && !sh_modpublish_holding() && g_fc.plans == plans);
            CHECK(!strcmp(F.toast, "The map was not published: Snapmap+ cannot send its mod content with this game "
                                   "version. Use Send feedback in the Snapmap+ window."));
            g_cloud_unhooked = 0;
        }
        /* A real sibling cannot conceal a missing selection. Keep a legacy
         * partial pin for the compatibility checks below. */
        {
            sh_modmanifest_list wire = {0};
            sh_modpin_row_result result = {0};
            char frozen[65];
            int before = F.starts;
            CHECK(sh_modmanifest_row_add_name(&g_rows.rows[0], "mods/repubm01/deleted"));
            publish(1);
            CHECK(F.starts == before && strstr(F.toast, "Deleted"));
            CHECK(sh_modmanifest_list_add(&wire, &g_rows.rows[0]));
            CHECK(sh_modpin_publish_row(&wire.rows[0], &result) == SH_MODPIN_PINNED);
            free(result.why);
            CHECK(wire.count == 1 && wire.rows[0].pinned && wire.rows[0].unit_count == 1 &&
                  !strcmp(wire.rows[0].units[0], now) && wire.rows[0].missing_count == 1 &&
                  !strcmp(wire.rows[0].missing[0], "mods/repubm01/deleted"));
            if (wire.count) {
                strcpy_s(frozen, sizeof frozen, wire.rows[0].build);
                CHECK(sh_modpin_row_differs(&wire.rows[0]) == 0);
                mt_write(folder, "entities\\deleted.decl", V1);
                CHECK(sh_ms_sync(NULL, NULL));
                CHECK(sh_modserve_index_build(store) >= 1);
                CHECK(sh_modpin_row_differs(&wire.rows[0]) == 1);
                {
                    sh_modserve_bundle_ref ref = {0};
                    CHECK(!sh_modserve_row_build(&wire.rows[0], &ref)); /* foreign source alone is ineligible */
                    sh_modserve_bundle_ref_free(&ref);
                    const char *places[] = {"mods/repubm01/tyrant", "mods/repubm01/deleted"};
                    sh_cache_on_load(&wire, (char *const *)places, 2);
                    CHECK(sh_modserve_index_build(store) >= 1);
                    CHECK(sh_modserve_row_build(&wire.rows[0], &ref) && ref.place && !strcmp(ref.place, SH_MODSERVE_CONTENT));
                    sh_modserve_bundle_ref_free(&ref);
                    unsigned mask = 0;
                    CHECK(sh_cache_absent_causes(frozen, &mask) && mask == (1u << SH_CACHE_ABSENT_UNPUBLISHED));
                }
                sh_modmanifest_list_free(&g_rows);
                CHECK(sh_modmanifest_list_add(&g_rows, &wire.rows[0]));
                publish(1);
                CHECK(F.starts == before && strstr(F.toast, "Deleted"));
            }
            sh_modmanifest_list_free(&wire);
        }
        /* A selected file disappears after the build. Even a failed whole fallback must keep the proven sibling. */
        {
            sh_modmanifest_row local = {0};
            sh_modpin_row_result result = {0};
            char live[MAX_PATH * 2], parked[MAX_PATH * 2];
            mt_write(folder, "entities\\glitch.decl", V1);
            CHECK(sh_ms_sync(NULL, NULL) && sh_modserve_index_build(store) >= 1);
            snprintf(live, sizeof live, "%s\\entities\\glitch.decl", folder);
            snprintf(parked, sizeof parked, "%s\\glitch-hold", tmp);
            CHECK(MoveFileA(live, parked));
            strcpy_s(local.salt, sizeof local.salt, "repubm01");
            strcpy_s(local.build, sizeof local.build, SH_MODMANIFEST_LOCAL_BUILD);
            CHECK(sh_modmanifest_row_add_name(&local, "mods/repubm01/tyrant"));
            CHECK(sh_modmanifest_row_add_name(&local, "mods/repubm01/glitch"));
            CHECK(sh_modpin_publish_row(&local, &result) == SH_MODPIN_PINNED);
            CHECK(local.unit_count == 1 && local.missing_count == 1 && !strcmp(local.units[0], now) &&
                  !strcmp(local.missing[0], "mods/repubm01/glitch"));
            CHECK(MoveFileA(parked, live));
            free(result.why);
            sh_modmanifest_row_free(&local);
        }
        sh_modpin_set_folder(no_folder, NULL);
        sh_modserve_set_blob_source(NULL, NULL);
        sh_cache_set_mods_root(NULL);
        rows_pinned(1);
    }

    printf("-- PublishAfterSave refuses a text over the service bound and an unreadable mod list\n");
    {
        static const char BAD[] = "{\"name\":\"t\",\"variables\":{\"allocCount\":[0,0,0,0,0],\"string\":[]},"
            "\"snapmap-plus\":{\"format\":3,\"mods\":[{\"mod\":\"NOT A SALT\",\"name\":\"Hell Guards\",\"size\":1,"
            "\"roots\":[]}]}}";
        size_t len = 0, big_len = (size_t)SH_MODPUBLISH_TEXT_BOUND + 4096;
        char *text = rows_text(&g_rows, &len), *big = malloc(big_len + 1);
        int fails = F.fails;
        sh_modpublish_save_seen(BAD, strlen(BAD));
        CHECK(sh_modpublish_after_save(EDITOR) == 0 && F.fails == fails + 1);
        CHECK(!strcmp(F.toast, "The map was not published: Snapmap+ cannot read the mod Hell Guards in its list. "
                               "Remove that mod in the Mods tab, save, and publish again."));
        CHECK(text && big);
        if (text && big) {
            memset(big, ' ', big_len);
            memcpy(big, text, len - 1);
            big[big_len - 1] = '}';
            big[big_len] = 0;
            sh_modpublish_save_seen(big, big_len);
            CHECK(sh_modpublish_after_save(EDITOR) == 0 && F.fails == fails + 2);
            CHECK(strstr(F.toast, "over the map service's 10.0 MB limit by 4096 bytes") != NULL);
        }
        free(big);
        if (text) HeapFree(GetProcessHeap(), 0, text);
        /* the bound counts the snapmap-plus member: a map with navigation and no mods */
        {
            static const char head[] = "{\"name\":\"t\",\"variables\":{\"allocCount\":[0,0,0,0,0],\"string\":[]},"
                                       "\"snapmap-plus\":{\"format\":3,\"nav\":[{\"data\":[\"";
            static const char tail[] = "\"]}]}}";
            size_t n2 = (size_t)SH_MODPUBLISH_TEXT_BOUND + 100;
            char *nav = malloc(n2 + 1);
            CHECK(nav != NULL);
            if (nav) {
                memset(nav, 'A', n2);
                memcpy(nav, head, sizeof head - 1);
                memcpy(nav + n2 - (sizeof tail - 1), tail, sizeof tail - 1);
                nav[n2] = 0;
                sh_modpublish_save_seen(nav, n2);
                CHECK(sh_modpublish_after_save(EDITOR) == 0 && F.fails == fails + 3);
                CHECK(strstr(F.toast, "over the map service's 10.0 MB limit by 100 bytes") != NULL);
                /* without the member the text is the engine's, and so is the check */
                memset(nav, ' ', n2);
                memcpy(nav, EMPTY_MAP, sizeof EMPTY_MAP - 2);
                nav[n2 - 1] = '}';
                nav[n2] = 0;
                sh_modpublish_save_seen(nav, n2);
                CHECK(sh_modpublish_after_save(EDITOR) == 1 && F.fails == fails + 3);
            }
            free(nav);
        }
        F.fails = fails;
    }

    printf("-- a republish without mods and an unpublish release the item's claim\n");
    {
        int releases = g_fc.releases;
        CHECK(modclaim_known("aaaaaaaaaaaaaaaaaaaaaaa1"));
        sh_modmanifest_list_free(&g_rows);
        CHECK(sh_modpublish_publish_start(EDITOR, 1) == 1);
        sh_modpublish_save_seen(EMPTY_MAP, strlen(EMPTY_MAP));
        CHECK(sh_modpublish_after_save(EDITOR) == 1);
        sh_modpublish_feed_post((void *)(uintptr_t)F.token, "aaaaaaaaaaaaaaaaaaaaaaa1", "rev4");
        PUMP_UNTIL(idle_all());
        CHECK(g_fc.releases == releases + 1 && !modclaim_known("aaaaaaaaaaaaaaaaaaaaaaa1"));
        sh_modpublish_unpublished("ccccccccccccccccccccccc3");
        PUMP_UNTIL(idle_all());
        CHECK(g_fc.releases == releases + 2 && !strcmp(g_fc.release_ref, "ccccccccccccccccccccccc3"));
        /* an item this computer never claimed: nothing is sent */
        sh_modpublish_unpublished("ddddddddddddddddddddddd4");
        PUMP_UNTIL(idle_all());
        CHECK(g_fc.releases == releases + 2);
        /* a release the store could not take is queued */
        g_fc.release_code = MODNET_E_NET;
        sh_modpublish_unpublished("bbbbbbbbbbbbbbbbbbbbbbb2");
        PUMP_UNTIL(idle_all());
        CHECK(g_fc.last_queued_code == MODNET_E_NET && !strcmp(g_fc.queued_ref, "bbbbbbbbbbbbbbbbbbbbbbb2") &&
              g_fc.queued_n == 0);
        rows_pinned(1);
    }

    printf("-- delete from My Maps releases a claim only when its item is no longer published\n");
    {
        const char *still[2] = { "ggggggggggggggggggggggg7", "zzzzzzzzzzzzzzzzzzzzzzz9" };
        const char *other[1] = { "zzzzzzzzzzzzzzzzzzzzzzz9" };
        int queries, releases;
        strcpy_s(F.cloud, sizeof F.cloud, "cloud-g");
        strcpy_s(F.local, sizeof F.local, "local-g");
        publish(0);
        CHECK(engine_save() == 1);
        sh_modpublish_feed_post((void *)(uintptr_t)F.token, "ggggggggggggggggggggggg7", "rev1");
        PUMP_UNTIL(idle_all());
        CHECK(modclaim_known("ggggggggggggggggggggggg7"));
        CHECK(section_contains(store, "links", "\"ggggggggggggggggggggggg7\":{\"at\":") &&
              section_contains(store, "links", ",\"cloud\":\"cloud-g\",\"local\":\"local-g\"}"));
        F.cloud[0] = 0;
        strcpy_s(F.local, sizeof F.local, "local-h");
        publish(0);
        CHECK(engine_save() == 1);
        sh_modpublish_feed_post((void *)(uintptr_t)F.token, "hhhhhhhhhhhhhhhhhhhhhhh8", "rev1");
        PUMP_UNTIL(idle_all());
        CHECK(section_contains(store, "links", ",\"local\":\"local-h\"}"));
        F.local[0] = 0;

        queries = F.queries;
        sh_modpublish_deleted("local-g", "cloud-g");
        sh_modpublish_poll();
        CHECK(F.queries == queries && sh_modpublish_test_delete_checks() == 0);
        CHECK(strstr(g_log, "published less than 10 minute(s) ago") != NULL);
        /* the young link keeps the delete's mark in the record, to be asked about at a later delete */
        CHECK(section_contains(store, "links", "\"deleted\":\"cloud-g\""));
        sh_modpublish_deleted("local-x", "cloud-x");
        CHECK(F.queries == queries && sh_modpublish_test_delete_checks() == 0);   /* still too young */
        sh_modpublish_test_set_link_min_age(0);

        printf("-- a link too young at its delete is asked about at each later delete until an answer settles it\n");
        {
            size_t mark = g_log_n;
            sh_modpublish_deleted("local-x", "cloud-x");
            CHECK(sh_modpublish_test_delete_checks() == 1 &&
                  strstr(g_log + mark, "1 claimed item(s) of maps deleted earlier are asked about again") != NULL);
            sh_modpublish_deleted("local-x", "cloud-x");
            CHECK(sh_modpublish_test_delete_checks() == 1);   /* an item in flight is not asked about twice */
            sh_modpublish_poll();
            CHECK(F.queries == queries + 1 && !strcmp(F.query_cloud, "cloud-g"));
            sh_modpublish_published_result(F.query_ticket, 0, NULL, 0);
            sh_modpublish_poll();
            /* no answer settles nothing: the mark stays */
            CHECK(sh_modpublish_test_delete_checks() == 0 && section_contains(store, "links", "\"deleted\":\"cloud-g\""));
            sh_modpublish_deleted("local-x", "cloud-x");
            sh_modpublish_poll();
            CHECK(F.queries == queries + 2 && !strcmp(F.query_cloud, "cloud-g"));
            sh_modpublish_published_result(F.query_ticket, 1, still, 2);
            sh_modpublish_poll();
            PUMP_UNTIL(idle_all());
            CHECK(modclaim_known("ggggggggggggggggggggggg7") && !section_contains(store, "links", "\"deleted\""));
            sh_modpublish_deleted("local-x", "cloud-x");
            CHECK(sh_modpublish_test_delete_checks() == 0);   /* settled: not asked about again */
            queries = F.queries;
        }

        {
            size_t mark = g_log_n;
            sh_modpublish_deleted("local-h", "");
            CHECK(F.queries == queries && strstr(g_log + mark, "no cloud-saved id") != NULL);
            CHECK(!section_contains(store, "links", "\"deleted\""));   /* nothing to ask about: no mark */
        }

        {
            size_t mark = g_log_n;
            sh_modpublish_deleted("local-g", "cloud-g");
            CHECK(F.queries == queries && sh_modpublish_test_delete_checks() == 1);
            sh_modpublish_poll();
            CHECK(F.queries == queries + 1 && !strcmp(F.query_cloud, "cloud-g"));
            sh_modpublish_published_result(F.query_ticket, 1, still, 2);
            sh_modpublish_poll();
            PUMP_UNTIL(idle_all());
            CHECK(sh_modpublish_test_delete_checks() == 0 && modclaim_known("ggggggggggggggggggggggg7"));
            CHECK(strstr(g_log + mark, "0 claim(s) released, 1 kept (still published)") != NULL);
        }
        {
            const char *page[30];
            for (int i = 0; i < 30; i++) page[i] = "zzzzzzzzzzzzzzzzzzzzzzz9";
            sh_modpublish_deleted("", "cloud-g");
            sh_modpublish_poll();
            sh_modpublish_published_result(F.query_ticket, 1, page, 30);
            sh_modpublish_poll();
            CHECK(strstr(g_log, "did not complete (1 item(s) over 1 page(s)); 1 claim(s) kept") != NULL);
            CHECK(section_contains(store, "links", "\"deleted\":\"cloud-g\""));   /* a full page judges nothing */
        }
        {
            size_t mark = g_log_n;
            sh_modpublish_deleted("", "cloud-g");
            sh_modpublish_poll();
            sh_modpublish_published_result(F.query_ticket, 0, NULL, 0);
            sh_modpublish_poll();
            CHECK(sh_modpublish_test_delete_checks() == 0 && strstr(g_log + mark, "check for 'cloud-g' failed") != NULL);
        }
        sh_modpublish_deleted("", "cloud-g");
        sh_modpublish_poll();
        sh_modpublish_test_age_delete_checks(SH_MODPUBLISH_DELETE_CHECK_MS + 1000);
        sh_modpublish_poll();
        CHECK(sh_modpublish_test_delete_checks() == 0 && strstr(g_log, "no published-items answer for 'cloud-g'") != NULL);
        F.query_start = 0;
        sh_modpublish_deleted("", "cloud-g");
        sh_modpublish_poll();
        CHECK(sh_modpublish_test_delete_checks() == 0 && strstr(g_log, "could not start") != NULL);
        F.query_start = 1;
        PUMP_UNTIL(idle_all());
        CHECK(modclaim_known("ggggggggggggggggggggggg7"));

        releases = g_fc.releases;
        {
            size_t mark = g_log_n;
            sh_modpublish_deleted("local-g", "cloud-g");
            sh_modpublish_poll();
            sh_modpublish_published_result(F.query_ticket, 1, other, 1);
            PUMP_UNTIL(idle_all() && !modclaim_known("ggggggggggggggggggggggg7"));
            CHECK(!modclaim_known("ggggggggggggggggggggggg7") && g_fc.releases == releases + 1);
            CHECK(strstr(g_log + mark, "1 claim(s) released, 0 kept") != NULL);
        }
        CHECK(!section_contains(store, "links", "ggggggggggggggggggggggg7") &&
              section_contains(store, "links", "hhhhhhhhhhhhhhhhhhhhhhh8"));
        queries = F.queries;
        sh_modpublish_deleted("local-g", "cloud-g");
        CHECK(F.queries == queries && sh_modpublish_test_delete_checks() == 0);
        sh_modpublish_unpublished("hhhhhhhhhhhhhhhhhhhhhhh8");
        PUMP_UNTIL(idle_all());
        CHECK(!section_contains(store, "links", "hhhhhhhhhhhhhhhhhhhhhhh8"));
    }

    printf("-- a delete asks about every claimed item its map links, however many\n");
    {
        enum { MANY = 20 };
        char refs[MANY][32];
        const char *published[1];
        char *text = NULL;
        mpj *links = NULL;
        size_t len = 0;
        int releases = g_fc.releases, queries = F.queries;
        size_t mark = g_log_n;
        CHECK(sh_mb_record_get(store, "links", &text) == 1 && text && (links = mpj_parse(text, strlen(text))) != NULL);
        free(text);
        CHECK(g_fc.nknown + MANY <= FC_MAX);
        for (int i = 0; links && i < MANY && g_fc.nknown < FC_MAX; i++) {
            mpj *link = mpj_new(MPJ_OBJ);
            _snprintf_s(refs[i], sizeof refs[i], _TRUNCATE, "mmmmmmmmmmmmmmmmmmmmmm%02d", i);
            CHECK(link && mpj_set(link, "at", mpj_new_int(1)) && mpj_set(link, "cloud", mpj_new_str("cloud-m")) &&
                  mpj_set(link, "local", mpj_new_str("local-m")) && mpj_set(links, refs[i], link));
            strcpy_s(g_fc.known[g_fc.nknown++], sizeof g_fc.known[0], refs[i]);
        }
        text = links ? mpj_dump(links, &len) : NULL;
        CHECK(text && sh_mb_record_put(store, "links", text));
        free(text);
        mpj_free(links);
        published[0] = refs[0];
        sh_modpublish_deleted("local-m", "cloud-m");
        CHECK(sh_modpublish_test_delete_checks() == 1);
        sh_modpublish_poll();
        CHECK(F.queries == queries + 1 && !strcmp(F.query_cloud, "cloud-m"));
        CHECK(strstr(g_log + mark, "checking whether the 20 claimed item(s) published from 'cloud-m'") != NULL);
        sh_modpublish_published_result(F.query_ticket, 1, published, 1);
        sh_modpublish_poll();
        PUMP_UNTIL(idle_all() && g_fc.releases == releases + MANY - 1);
        CHECK(g_fc.releases == releases + MANY - 1 && modclaim_known(refs[0]) && !modclaim_known(refs[MANY - 1]));
        CHECK(strstr(g_log + mark, "19 claim(s) released, 1 kept (still published)") != NULL);
        sh_modpublish_unpublished(refs[0]);
        PUMP_UNTIL(idle_all());
        CHECK(!section_contains(store, "links", "mmmmmmmmmmmmmmmmmmmmmm"));
    }

    printf("-- every local save makes the search tag match it: present with rows, absent without\n");
    {
        size_t len = 0;
        char *text = rows_text(&g_rows, &len);
        int calls = F.tag_calls, untags = F.untag_calls;
        F.tags_present = 0;
        sh_modpublish_save_seen(text, len);
        CHECK(sh_modpublish_save_tag(LOCAL_ID, MODEL) == 1 && F.tag_calls == calls + 1 && F.tags_present);
        CHECK(sh_modpublish_save_tag(LOCAL_ID, MODEL) == 0 && F.tag_calls == calls + 2);
        sh_modpublish_save_seen(EMPTY_MAP, strlen(EMPTY_MAP));
        CHECK(sh_modpublish_save_tag(LOCAL_ID, MODEL) == 2 && F.untag_calls == untags + 1 && !F.tags_present);
        CHECK(sh_modpublish_save_tag(LOCAL_ID, MODEL) == 0 && F.untag_calls == untags + 2);
        {
            static const char RESIZED[] = "{\"entities\":[],\"snapmap-plus\":{\"format\":3,\"mods\":["
                                          "{\"mod\":\"snapmap-plus\",\"name\":\"Snapmap+\",\"uses\":[\"module-sizes\"]}]}}";
            sh_modpublish_save_seen(RESIZED, sizeof RESIZED - 1);
            CHECK(sh_modpublish_save_tag(LOCAL_ID, MODEL) == 1 && F.tags_present);
            sh_modpublish_save_seen(EMPTY_MAP, strlen(EMPTY_MAP));
            CHECK(sh_modpublish_save_tag(LOCAL_ID, MODEL) == 2 && !F.tags_present);
        }
        sh_modpublish_save_seen(text, len);
        CHECK(sh_modpublish_save_tag(LOCAL_ID, NULL) == 0);   /* no model: nothing asked */
        /* a publish whose save was not tagged says so at PublishAfterSave */
        {
            size_t mark = g_log_n;
            sh_modpublish_save_seen(text, len);
            CHECK(sh_modpublish_after_save(EDITOR) == 1);
            CHECK(strstr(g_log + mark, "'mods' was not written with this save; the published map will not carry it") != NULL);
            sh_modpublish_feed_post((void *)(uintptr_t)F.token, "jjjjjjjjjjjjjjjjjjjjjj11", "rev1");
            PUMP_UNTIL(idle_all());
        }
        /* a tag that cannot be written does not stop the publish */
        {
            int starts = F.starts;
            F.tag_result = -1;
            F.tags_present = 0;
            publish(0);
            CHECK(F.starts == starts + 1 && engine_save() == 1);
            CHECK(strstr(g_log, "could not be written; the map publishes without it") != NULL);
            sh_modpublish_feed_post((void *)(uintptr_t)F.token, "iiiiiiiiiiiiiiiiiiiiii10", "rev1");
            PUMP_UNTIL(idle_all());
            F.tag_result = 1;
        }
        if (text) HeapFree(GetProcessHeap(), 0, text);
    }

    printf("-- the copy gate on both sides of the bound\n");
    {
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\dddddddddddddddddddddd44_eeeeeeeeeeeeeeeeeeeeee55_map.decl", cache);
        g_menu_notice[0] = 0;
        CHECK(sh_modpublish_copy_allowed("dddddddddddddddddddddd44", "eeeeeeeeeeeeeeeeeeeeee55") == 1);
        CHECK(make_sized(path, SH_MODPUBLISH_TEXT_BOUND));
        CHECK(sh_modpublish_copy_allowed("dddddddddddddddddddddd44", "eeeeeeeeeeeeeeeeeeeeee55") == 1);
        CHECK(g_menu_notice[0] == 0);
        CHECK(make_sized(path, SH_MODPUBLISH_TEXT_BOUND + 1));
        CHECK(sh_modpublish_copy_allowed("dddddddddddddddddddddd44", "eeeeeeeeeeeeeeeeeeeeee55") == 0);
        CHECK(strstr(g_menu_notice, "over the map service's 10.0 MB limit by 1 byte") != NULL &&
              strstr(g_menu_notice, "cannot be copied to My Maps") != NULL);
        CHECK(sh_modpublish_copy_allowed("../x", "y") == 1);
        DeleteFileA(path);
    }

    printf("-- the copy of a map whose pinned rows' content is not complete queues its fetch in the background (D25)\n");
    {
        static const char PINNED[] =
            "{\"entities\":[{\"entityDef\":{\"className\":\"idPlaceableSnapAIEncounter\",\"inherit\":\"mods/pk7salt1/tyrant\","
            "\"targetType\":\"idDeclEntityDef\",\"~type\":\"idDeclEntityDef\"},\"uniqueId\":1,\"~type\":\"idSnapEntity\"}],"
            "\"instances\":[],\"variables\":{\"allocCount\":[0,0,0,0,0],\"string\":[]}"
            ",\"snapmap-plus\":{\"format\":3,\"mods\":[{\"mod\":\"pk7salt1\",\"name\":\"Eternal Demons\",\"size\":42,"
            "\"units\":{\"entities/tyrant\":\"cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc\"}}]}}";
        static const char VANILLA_TEXT[] =
            "{\"entities\":[],\"instances\":[],\"variables\":{\"allocCount\":[0,0,0,0,0],\"string\":[]}}";
        char mods[MAX_PATH * 2];
        size_t mark;
        FILE *f = NULL;
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\dddddddddddddddddddddd44_eeeeeeeeeeeeeeeeeeeeee55_map.decl", cache);
        _snprintf_s(mods, sizeof mods, _TRUNCATE, "%s\\copy_mods", tmp);
        CreateDirectoryA(mods, NULL);
        sh_cache_set_mods_root(mods);
        sh_modmanifest_set_content(sh_cache_on_load);
        CHECK(modnet_set_base_url("http://127.0.0.1:9/"));   /* nothing answers: the fetch fails fast */
        /* A cached text naming a pinned row whose composition is not here: its content is fetched in the background. */
        if (!fopen_s(&f, path, "wb") && f) { fwrite(PINNED, 1, sizeof PINNED - 1, f); fclose(f); }
        mark = g_log_n;
        CHECK(sh_modpublish_copy_allowed("dddddddddddddddddddddd44", "eeeeeeeeeeeeeeeeeeeeee55") == 1);
        CHECK(strstr(g_log + mark, "the content of 1 of its row(s) is fetched in the background") != NULL);
        PUMP_UNTIL(idle_all());
        /* A vanilla text names no row: nothing is queued. */
        if (!fopen_s(&f, path, "wb") && f) { fwrite(VANILLA_TEXT, 1, sizeof VANILLA_TEXT - 1, f); fclose(f); }
        mark = g_log_n;
        CHECK(sh_modpublish_copy_allowed("dddddddddddddddddddddd44", "eeeeeeeeeeeeeeeeeeeeee55") == 1);
        CHECK(strstr(g_log + mark, "is fetched in the background") == NULL);
        PUMP_UNTIL(idle_all());
        CHECK(modnet_set_base_url(NULL));
        sh_modmanifest_set_content(NULL);
        DeleteFileA(path);
    }

    printf("-- launch: the queue retried and the claims repaired on the worker\n");
    {
        int launches = g_fc.launches;
        sh_modpublish_launch();
        PUMP_UNTIL(idle_all());
        CHECK(g_fc.launches == launches + 1);
        CHECK(strstr(g_log, "MODS: launch: the queue: 1 retried") != NULL);
    }

    printf("-- Claim First: the provisional claim through refusals, the feed post, a lost context, and the launch's reconcile\n");
    {
        sh_modpublish_ops ops;
        int abandons, starts, reconciles;
        char prov[MODCLAIM_PROVISIONAL_CAP];
        memset(&ops, 0, sizeof ops);
        ops.on_main = f_on_main;
        ops.editor_token = f_token; ops.publish_fail = f_fail; ops.start = f_start; ops.busy = f_busy;
        ops.placed_names = f_placed_names; ops.editor_notice = f_notice; ops.log = f_log;
        ops.add_tag = f_add_tag; ops.remove_tag = f_remove_tag; ops.edit_ids = f_edit_ids;
        ops.editor_ids = f_editor_ids; ops.account_name = f_account_name;
        ops.published_query = f_published_query; ops.notice = f_menu_notice;
        ops.finish_can_ask = f_finish_can_ask; ops.finish_ask = f_finish_ask; ops.finish_poll = f_finish_poll;
        ops.finish_close = f_finish_close; ops.finish_clear = f_finish_clear; ops.finish_done = f_finish_done;
        ops.cloud_ready = f_cloud_ready;
    ops.decl_hash = f_decl_hash;
        ops.sweep = schedule_sweep;
        sh_modpublish_test_set_ops(&ops);
        g_fc.nprov = 0;
        rows_pinned(1);
        fc_set_unit(UNIT_T, MODCLAIM_HELD, 0);
        fc_set_unit(UNIT_M, MODCLAIM_HELD, 0);
        strcpy_s(F.cloud, sizeof F.cloud, "cloud-cf");
        strcpy_s(F.local, sizeof F.local, LOCAL_ID);
        strcpy_s(g_account, sizeof g_account, "Author");

        /* the provisional claim records the map's ids and the account; the engine takes the publish only after it */
        starts = F.starts;
        publish(0);
        CHECK(F.starts == starts + 1 && g_fc.nprov == 1 && g_fc.prov[0].n == 2);
        CHECK(!strcmp(g_fc.prov[0].cloud, "cloud-cf") && !strcmp(g_fc.prov[0].local, LOCAL_ID) &&
              !strcmp(g_fc.prov[0].account, "Author"));
        CHECK(!strncmp(g_fc.prov[0].ref, MODCLAIM_PROVISIONAL_PREFIX, 8));
        strcpy_s(prov, sizeof prov, g_fc.prov[0].ref);
        /* PublishAfterSave refuses (the service is not contacted): the provisional claim is released at once */
        abandons = g_fc.abandons;
        rows_pinned(0);   /* the save's rows are not the prepared ones */
        CHECK(engine_save() == 0);
        rows_pinned(1);
        PUMP_UNTIL(idle_all());
        CHECK(g_fc.abandon_records >= 1 && g_fc.abandons == abandons + 1 && fc_prov(prov) < 0);
        CHECK(!sh_modpublish_test_provisional()[0]);

        /* the editor leaves while the publish waits for its frame: the acknowledged claim is released */
        abandons = g_fc.abandons;
        F.answer = 0;
        CHECK(sh_modpublish_finish_gate(EDITOR, 1) == 1);
        PUMP_UNTIL(sh_modpublish_test_state() == 5);
        CHECK(sh_modpublish_test_state() == 5 && g_fc.nprov == 1);
        F.token = 0;
        sh_modpublish_poll();
        PUMP_UNTIL(idle_all());
        CHECK(!sh_modpublish_holding() && g_fc.abandons == abandons + 1 && g_fc.nprov == 0);
        F.token = 0x5000;

        /* the feed post promotes it: the item's claim is recorded naming it, then made, and it settles */
        publish(0);
        CHECK(g_fc.nprov == 1);
        strcpy_s(prov, sizeof prov, g_fc.prov[0].ref);
        CHECK(engine_save() == 1);
        sh_modpublish_feed_post((void *)(uintptr_t)F.token, "cfcfcfcfcfcfcfcfcfcfcf01", "rev1");
        PUMP_UNTIL(idle_all());
        CHECK(!strcmp(g_fc.claim_ref, "cfcfcfcfcfcfcfcfcfcfcf01") && g_fc.claim_n == 2 && fc_prov(prov) < 0);
        CHECK(!sh_modpublish_test_provisional()[0]);

        /* The item is linked but its store claim is still pending when Unpublish completes. */
        publish(0);
        strcpy_s(prov, sizeof prov, g_fc.prov[0].ref);
        CHECK(engine_save() == 1);
        g_fc.claim_code = MODNET_E_UNAVAILABLE;
        sh_modpublish_feed_post((void *)(uintptr_t)F.token, "cfcfcfcfcfcfcfcfcfcfcf04", "rev1");
        PUMP_UNTIL(idle_all());
        CHECK(fc_prov(prov) >= 0 && modclaim_known("cfcfcfcfcfcfcfcfcfcfcf04"));
        {
            int before = sweeps, abandons_before = g_fc.abandons;
            sh_modpublish_unpublished("cfcfcfcfcfcfcfcfcfcfcf04");
            CHECK(sweeps == before + 1);
            PUMP_UNTIL(idle_all());
            CHECK(!modclaim_known("cfcfcfcfcfcfcfcfcfcfcf04") && fc_prov(prov) < 0 && g_fc.abandons == abandons_before + 1);
        }

        /* the promote's record cannot be written: the claim is still sent; the provisional claim stays for the
         * next start (more kept, never less) */
        publish(0);
        strcpy_s(prov, sizeof prov, g_fc.prov[0].ref);
        CHECK(engine_save() == 1);
        g_fc.promote_fails = 1;
        sh_modpublish_feed_post((void *)(uintptr_t)F.token, "cfcfcfcfcfcfcfcfcfcfcf02", "rev1");
        PUMP_UNTIL(idle_all());
        CHECK(!strcmp(g_fc.claim_ref, "cfcfcfcfcfcfcfcfcfcfcf02") && fc_prov(prov) >= 0);
        CHECK(strstr(g_log, "could not be recorded; it is sent now only") != NULL);
        /* The saved slot is the fallback when promotion failed. No worker tick is needed for local cleanup. */
        {
            int before = sweeps;
            sh_modpublish_unpublished("cfcfcfcfcfcfcfcfcfcfcf02");
            CHECK(sweeps == before + 1);
            PUMP_UNTIL(idle_all());
            CHECK(!modclaim_known("cfcfcfcfcfcfcfcfcfcfcf02") && fc_prov(prov) < 0);
        }

        /* the session's context is gone before the feed post (the editor left during a long publish): the durable
         * record of the provisional claim names the units (defect 8) */
        publish(0);
        strcpy_s(prov, sizeof prov, g_fc.prov[0].ref);
        CHECK(engine_save() == 1);
        {
            unsigned long long token = F.token;
            F.token = 0x6000;   /* the editor moved on: the context ends */
            sh_modpublish_poll();
            CHECK(sh_modpublish_test_context_units() == 0);
            g_fc.claims = 0;
            sh_modpublish_feed_post((void *)(uintptr_t)token, "cfcfcfcfcfcfcfcfcfcfcf03", "rev1");
            PUMP_UNTIL(idle_all());
            CHECK(g_fc.claims == 1 && !strcmp(g_fc.claim_ref, "cfcfcfcfcfcfcfcfcfcfcf03") && g_fc.claim_n == 2);
            CHECK(fc_prov(prov) < 0 && strstr(g_log, "after its publish's context ended") != NULL);
            F.token = 0x5000;
        }

        /* the launch: each provisional claim's map is listed page by page, then reconciled on the worker */
        g_fc.nprov = 0;
        publish(0);
        CHECK(engine_save() == 1);   /* no feed post: the engine's publish ended unseen */
        CHECK(g_fc.nprov == 1);
        strcpy_s(prov, sizeof prov, g_fc.prov[0].ref);
        reconciles = g_fc.reconciles;
        CHECK(modclaim_active(prov));
        {
            int queries = F.queries;
            sh_modpublish_test_reconcile();
            sh_modpublish_poll();
            CHECK(F.queries == queries && fc_prov(prov) >= 0);
        }
        sh_modpublish_test_reset();   /* restart leaves the durable record, but no publish in flight */
        CHECK(!modclaim_active(prov));
        {
            const char *page1[2] = { "cfcfcfcfcfcfcfcfcfcfcf04", "cfcfcfcfcfcfcfcfcfcfcf05" };
            const char *page2[1] = { "cfcfcfcfcfcfcfcfcfcfcf06" };
            int queries = F.queries;
            strcpy_s(g_account, sizeof g_account, "");   /* not signed in yet: it waits */
            sh_modpublish_test_reconcile();
            sh_modpublish_poll();
            CHECK(F.queries == queries && sh_modpublish_test_reconcile_wanted());
            strcpy_s(g_account, sizeof g_account, "Author");
            g_fc.prov[0].created = (long long)time(NULL);
            sh_modpublish_test_reset_reconcile_wait();
            sh_modpublish_poll();
            CHECK(F.queries == queries && sh_modpublish_test_reconcile_wanted());
            g_fc.prov[0].created -= MODCLAIM_MARGIN_SECONDS;
            sh_modpublish_test_reset_reconcile_wait();
            sh_modpublish_poll();
            CHECK(F.queries == queries + 1 && !strcmp(F.query_cloud, "cloud-cf") && !F.query_cursor[0]);
            sh_modpublish_published_page(F.query_ticket, 1, page1, 2, "next-1");
            sh_modpublish_poll();
            sh_modpublish_poll();
            CHECK(F.queries == queries + 2 && !strcmp(F.query_cursor, "next-1"));
            sh_modpublish_published_page(F.query_ticket, 1, page2, 1, "");
            sh_modpublish_poll();
            PUMP_UNTIL(idle_all());
            CHECK(g_fc.reconciles == reconciles + 1 && !strcmp(g_fc.recon_ref, prov) && g_fc.recon_n == 3 &&
                  g_fc.recon_complete);
            CHECK(!strcmp(g_fc.recon_items[2], "cfcfcfcfcfcfcfcfcfcfcf06"));
        }
        /* a page the engine's cursor could not be read for, a full page without a token, and a repeated token are
         * incomplete; a failed listing leaves the claim alone and asks again later */
        {
            const char *full[30];
            int i, queries;
            for (i = 0; i < 30; i++) full[i] = "cfcfcfcfcfcfcfcfcfcfcf07";
            queries = F.queries;
            sh_modpublish_test_reconcile();
            sh_modpublish_poll();
            CHECK(F.queries == queries + 1);
            sh_modpublish_published_page(F.query_ticket, 1, full, 30, "");
            sh_modpublish_poll();
            PUMP_UNTIL(idle_all());
            CHECK(g_fc.reconciles == reconciles + 2 && !g_fc.recon_complete);
            sh_modpublish_test_reconcile();
            sh_modpublish_poll();
            sh_modpublish_published_page(F.query_ticket, 1, full, 2, NULL);
            sh_modpublish_poll();
            PUMP_UNTIL(idle_all());
            CHECK(g_fc.reconciles == reconciles + 3 && !g_fc.recon_complete);
            sh_modpublish_test_reconcile();
            sh_modpublish_poll();
            sh_modpublish_published_page(F.query_ticket, 1, full, 2, "same");
            sh_modpublish_poll();
            sh_modpublish_poll();
            sh_modpublish_published_page(F.query_ticket, 1, full, 2, "same");
            sh_modpublish_poll();
            PUMP_UNTIL(idle_all());
            CHECK(g_fc.reconciles == reconciles + 4 && !g_fc.recon_complete);
            sh_modpublish_test_reconcile();
            sh_modpublish_poll();
            sh_modpublish_published_page(F.query_ticket, 0, NULL, 0, "");
            sh_modpublish_poll();
            PUMP_UNTIL(idle_all());
            CHECK(g_fc.reconciles == reconciles + 4 && sh_modpublish_test_reconcile_wanted());
            CHECK(strstr(g_log, "failed; provisional claim") != NULL);
        }
        /* another account's provisional claim, and one whose map has no cloud-saved id, are kept unlisted */
        {
            int queries = F.queries;
            strcpy_s(g_fc.prov[0].account, sizeof g_fc.prov[0].account, "Someone");
            sh_modpublish_test_reconcile();
            sh_modpublish_poll();
            CHECK(F.queries == queries && strstr(g_log, "was made under another account") != NULL);
            strcpy_s(g_fc.prov[0].account, sizeof g_fc.prov[0].account, "Author");
            g_fc.prov[0].cloud[0] = 0;
            strcpy_s(g_fc.prov[0].local, sizeof g_fc.prov[0].local, "NO-SUCH-SLOT");
            sh_modpublish_test_reconcile();
            sh_modpublish_poll();
            CHECK(F.queries == queries && strstr(g_log, "has no cloud-saved id to list") != NULL);
        }
        /* a delete of the map gives its provisional claim the cloud-saved id it lacked */
        sh_modpublish_deleted("NO-SUCH-SLOT", "cloud-late");
        CHECK(!strcmp(g_fc.prov[0].cloud, "cloud-late"));
        g_fc.nprov = 0;
        PUMP_UNTIL(idle_all());

        /* delete: a listing follows the pages to the end before it releases anything (defect 15) */
        {
            const char *p1[1] = { "zzzzzzzzzzzzzzzzzzzzzzz9" };
            const char *p2[1] = { "yyyyyyyyyyyyyyyyyyyyyyy8" };
            int releases = g_fc.releases;
            size_t mark;
            sh_modpublish_test_set_link_min_age(0);
            mark = g_log_n;
            sh_modpublish_deleted(LOCAL_ID, "cloud-cf");
            sh_modpublish_poll();
            sh_modpublish_published_page(F.query_ticket, 1, p1, 1, "page-2");
            sh_modpublish_poll();
            sh_modpublish_poll();
            CHECK(!strcmp(F.query_cursor, "page-2") && g_fc.releases == releases);
            sh_modpublish_published_page(F.query_ticket, 1, p2, 1, "");
            sh_modpublish_poll();
            PUMP_UNTIL(idle_all());
            CHECK(strstr(g_log + mark, "'cloud-cf' has 2 published item(s) now") != NULL);
            CHECK(g_fc.releases > releases);
            sh_modpublish_test_set_link_min_age(MODCLAIM_MARGIN_SECONDS);
        }
        set_ops();
    }

    printf("-- the publish that makes the key: with the Snapmap+ window closed, the notice says where its backup is\n");
    {
        int k;
        for (k = 0; k < 2; k++) {
            sh_modpublish_ops ops;
            memset(&ops, 0, sizeof ops);
            ops.on_main = f_on_main;
            ops.editor_token = f_token; ops.publish_fail = f_fail; ops.start = f_start; ops.busy = f_busy;
            ops.placed_names = f_placed_names; ops.editor_notice = f_notice; ops.log = f_log;
            ops.add_tag = f_add_tag; ops.remove_tag = f_remove_tag; ops.edit_ids = f_edit_ids;
            ops.published_query = f_published_query; ops.notice = f_menu_notice;
            ops.window_open = k ? f_window_open : NULL;
            ops.finish_can_ask = f_finish_can_ask; ops.finish_ask = f_finish_ask; ops.finish_poll = f_finish_poll;
            ops.finish_close = f_finish_close; ops.finish_clear = f_finish_clear; ops.finish_done = f_finish_done;
            sh_modpublish_test_set_ops(&ops);
            rows_pinned(0);
            fc_set_unit(UNIT_T, MODCLAIM_HELD, 0);
            g_menu_notice[0] = 0;
            g_fc.made_key = 1;
            publish(1);
            CHECK(k ? !strstr(g_menu_notice, SH_MODPUBLISH_KEY_MADE_TEXT)
                    : strstr(g_menu_notice, SH_MODPUBLISH_KEY_MADE_TEXT) != NULL);
            (void)engine_save();
            PUMP_UNTIL(idle_all());
        }
        set_ops();
    }

    printf("-- Tier 0A: publishing a locally present pinned row pre-composes served\\<build> in the background (0 network)\n");
    {
        static const char u_manifest[] =
            "{\"files\":[{\"path\":\"entities/prop.decl\","
            "\"sha256\":\"%s\",\"size\":%u}],\"format\":2,"
            "\"root\":{\"kind\":\"entity\",\"name\":\"entities/prop\"}}";
        static const char decl_bytes[] = "{\n\tedit = {\n\t}\n}\n";
        char dsha[65], um_buf[512], uhash[65], cmods[MAX_PATH * 2];
        sh_modmanifest_row prow;
        const char *proots[1] = { "entities/prop" }, *punits[1];
        int damaged = 0, complete = 0;
        _snprintf_s(cmods, sizeof cmods, _TRUNCATE, "%s\\precompose_mods", tmp);
        CreateDirectoryA(cmods, NULL);
        sh_cache_set_mods_root(cmods);
        sh_mb_sha256_hex(decl_bytes, sizeof decl_bytes - 1, dsha);
        _snprintf_s(um_buf, sizeof um_buf, _TRUNCATE, u_manifest, dsha, (unsigned)(sizeof decl_bytes - 1));
        sh_mb_sha256_hex(um_buf, strlen(um_buf), uhash);
        CHECK(sh_cache_import_blob(dsha, decl_bytes, sizeof decl_bytes - 1, &damaged) && !damaged);
        CHECK(sh_cache_put_manifest(uhash, um_buf, strlen(um_buf)));
        CHECK(sh_cache_unit_state(uhash, NULL, NULL, NULL) == 1);
        punits[0] = uhash;
        sh_modmanifest_list_free(&g_rows);
        memset(&prow, 0, sizeof prow);
        strcpy_s(prow.salt, sizeof prow.salt, "alexpink");
        CHECK(sh_modmanifest_row_set_name(&prow, "Alex Props"));
        CHECK(sh_modmanifest_row_pin(&prow, proots, punits, 1));
        CHECK(!sh_cache_composed(prow.build, &complete));
        CHECK(sh_modmanifest_list_add(&g_rows, &prow));
        fc_set_unit(uhash, MODCLAIM_HELD, 0);
        publish(1);
        CHECK(engine_save() == 1);
        CHECK(modnet_bg_wait(10000));
        PUMP_UNTIL(idle_all());
        CHECK(sh_cache_composed(prow.build, &complete) && complete == 1);
        sh_modmanifest_row_free(&prow);
        sh_cache_set_mods_root(NULL);
    }

    printf("-- unpublish purges published-maps cache immediately; My Maps / Downloaded Maps delete purges saved-maps while keeping published-maps warm\n");
    {
        char pub_dir[MAX_PATH * 2], sav_dir[MAX_PATH * 2], pfile[MAX_PATH * 2], pother[MAX_PATH * 2], sfile[MAX_PATH * 2], pwarm[MAX_PATH * 2];
        _snprintf_s(pub_dir, sizeof pub_dir, _TRUNCATE, "%s\\unpub_published", tmp);
        _snprintf_s(sav_dir, sizeof sav_dir, _TRUNCATE, "%s\\unpub_saved", tmp);
        CreateDirectoryA(pub_dir, NULL);
        CreateDirectoryA(sav_dir, NULL);
        sh_modpublish_test_set_cache_root(pub_dir);
        sh_modpublish_test_set_saved_root(sav_dir);

        _snprintf_s(pfile, sizeof pfile, _TRUNCATE, "%s\\6b164fe0f6c9461756d5a537_1_map.decl", pub_dir);
        _snprintf_s(pother, sizeof pother, _TRUNCATE, "%s\\6b164fe0f6c9461756d5a537extra_1_map.decl", pub_dir);
        _snprintf_s(pwarm, sizeof pwarm, _TRUNCATE, "%s\\6b9999990000000000000001_1_map.decl", pub_dir);
        _snprintf_s(sfile, sizeof sfile, _TRUNCATE, "%s\\6b8888880000000000000002_2_map.decl", sav_dir);
        mt_write(pub_dir, "6b164fe0f6c9461756d5a537_1_map.decl", "{\"entities\":[]}");
        mt_write(pub_dir, "6b164fe0f6c9461756d5a537extra_1_map.decl", "{\"entities\":[]}");
        mt_write(pub_dir, "6b9999990000000000000001_1_map.decl", "{\"entities\":[]}");
        mt_write(sav_dir, "6b8888880000000000000002_2_map.decl", "{\"entities\":[]}");
        CHECK(mt_exists(pfile) && mt_exists(pother) && mt_exists(pwarm) && mt_exists(sfile));

        /* Unpublishing purges <item_id>_*_map.decl from published-maps without touching unrelated prefixes. */
        sh_modpublish_unpublished("6b164fe0f6c9461756d5a537");
        PUMP_UNTIL(idle_all());
        CHECK(!mt_exists(pfile) && mt_exists(pother) && mt_exists(pwarm));

        /* Deleting a map (even with no links record in snapmap-plus.json) purges saved-maps while keeping published-maps warm. */
        (void)sh_mb_record_put(store, "links", NULL);
        sh_modpublish_deleted("", "6b8888880000000000000002");
        CHECK(!mt_exists(sfile) && mt_exists(pwarm));

        sh_modpublish_test_set_saved_root(NULL);
        sh_modpublish_test_set_cache_root(cache);
    }

    sh_modmanifest_list_free(&g_rows);
    sh_modpublish_test_reset();
    sh_modpublish_test_set_ops(NULL);
    modnet_shutdown();
    mt_remove_tree(tmp);
    printf("modpublish_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
