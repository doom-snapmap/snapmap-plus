/* rawmap_paths_test -- where a rawmap save goes, driven through the functions the console and the File menu call, with
 * no hooks, engine or editor. A destination chosen with Save Rawmap As belongs to the open map until another opens; a
 * ZIP import and every export run on the transport thread and are taken by the main tick, and every path is UTF-8. */
#define WIN32_LEAN_AND_MEAN
#include "heap_out.h"
#include <windows.h>

#include <stdio.h>
#include <string.h>

#include "../src/backend/rawmap.c"
/* No serving index in this harness. Installed-folder resolution runs in prefab_mods_test. */
int sh_modlocal_prepare(const char *text, size_t len, sh_modmanifest_list *rows, const char *prefab,
                        char **edited, size_t *size, char **notice, char *err, size_t cap)
{
    (void)text; (void)rows; (void)prefab; (void)err; (void)cap;
    *edited = *notice = NULL; *size = len;
    return 1;
}

#include "saved_map_fixture.h"
#include <process.h>

/* ---- STUBS -------------------------------------------------------------------------------------
 * rawmap.c also holds the hooks, navmesh embedder and editor bridge, which the destination rules never reach, so those
 * collaborators are stubbed and return failure ("not available"). modmanifest.c, map_carrier.c and map_shards.c are
 * linked for real; the mod builder and serving layer use their built-in defaults. */
#include "signatures.h"
#include "navmesh.h"
#include "nav_bake.h"
#include "editor_frame.h"
#include "cvars.h"
#include "hook.h"
#include "modpublished.h"
#include "image_sites.h"

static int log_refused;
void backend_log(const char *line)
{
    /* One line per map refused for its earlier shape (rawmap.c). */
    if (line && !strncmp(line, "CARRIER: map refused: ", 22)) log_refused++;
}
static int render_loaded_calls;
int sh_modscope_launch_refused(const char *why) { (void)why; return 0; }
void sh_cache_published_probe(int on) { (void)on; }
void sh_map_render_loaded(void *map) { (void)map; render_loaded_calls++; }
void shield_note_refused_load(void) {}
void sh_map_settings_prepare_load(const char *json, size_t len) { (void)json; (void)len; }
void  sh_map_settings_loaded(int ok) { (void)ok; }
static const char *g_stub_settings_json;
static int g_stub_settings_op;
static const char *g_stub_nav_json;
static int g_stub_nav_op;
static size_t g_stub_nav_sets;

char *sh_map_settings_on_save(const char *json, size_t len, size_t *out_len)
{ (void)json; (void)len; if (out_len) *out_len = 0; return NULL; }
int sh_map_settings_save_part(char **out_json, size_t *out_len, unsigned *written)
{
    if (out_json) *out_json = NULL;
    if (out_len) *out_len = 0;
    if (written) *written = 0;
    if (g_stub_settings_op == SH_CARRIER_PART_SET && g_stub_settings_json) {
        size_t n = strlen(g_stub_settings_json);
        char *copy = (char *)malloc(n + 1);
        if (!copy) return SH_CARRIER_PART_KEEP;
        memcpy(copy, g_stub_settings_json, n + 1);
        if (out_json) *out_json = copy; else free(copy);
        if (out_len) *out_len = n;
        if (written) *written = 1;
        return SH_CARRIER_PART_SET;
    }
    return g_stub_settings_op;
}
void sh_map_settings_save_log(unsigned written, int failed) { (void)written; (void)failed; }

void *install_inline_hook(void *target, void *detour, size_t stolen)
{ (void)target; (void)detour; (void)stolen; return NULL; }

#include "map_carrier.h"
void sh_navmesh_build_from_map(const char *json, size_t len, const sh_carrier_span *nav) { (void)json; (void)len; (void)nav; }
char *sh_navmesh_strip(const char *json, size_t len, size_t *out_len)
{ (void)json; (void)len; if (out_len) *out_len = 0; return NULL; }
char *sh_navmesh_embed_all(const char *json, size_t len, size_t *out_len, int *failed)
{ (void)json; (void)len; if (out_len) *out_len = 0; if (failed) *failed = 0; return NULL; }
int sh_navmesh_save_part(char **out_json, size_t *out_len, size_t *sets_out, int *failed)
{
    if (out_json) *out_json = NULL;
    if (out_len) *out_len = 0;
    if (sets_out) *sets_out = 0;
    if (failed) *failed = 0;
    if (g_stub_nav_op == SH_CARRIER_PART_SET && g_stub_nav_json) {
        size_t n = strlen(g_stub_nav_json);
        char *copy = (char *)HeapAlloc(GetProcessHeap(), 0, n + 1);
        if (!copy) { if (failed) *failed = 1; return SH_CARRIER_PART_KEEP; }
        memcpy(copy, g_stub_nav_json, n + 1);
        if (out_json) *out_json = copy; else HeapFree(GetProcessHeap(), 0, copy);
        if (out_len) *out_len = n;
        if (sets_out) *sets_out = g_stub_nav_sets;
        return SH_CARRIER_PART_SET;
    }
    return g_stub_nav_op;
}
void  sh_nav_bake_set_map(const char *json, size_t len) { (void)json; (void)len; }
static int g_maps_opened;
void  sh_nav_bake_map_opened(void) { g_maps_opened++; }

int sh_editor_frame_request_rawmap_save_to(const char *destination, char **msg)
{ (void)destination; ho_set(msg, "stub: no editor in this test"); return 0; }
int sh_editor_frame_can_rawmap_save(char **msg)
{ ho_set(msg, "stub: no editor in this test"); return 0; }
int sh_editor_frame_request_reload(char **msg)
{ ho_set(msg, "stub: no editor in this test"); return 0; }
int sh_editor_frame_can_reload(char **msg)
{ ho_set(msg, "stub: no editor in this test"); return 0; }

static int g_pretty_on;   /* sh_pretty_on is the only cvar rawmap.c reads */
int sh_cvar_value_int(int index, int def) { (void)index; return g_pretty_on ? 1 : def; }

/* ---- end stubs -------------------------------------------------------------------------------- */

static int g_failed;
static int g_checks;

#define CHECK(expr) do {                                                         \
    g_checks++;                                                                  \
    if (!(expr)) {                                                               \
        fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
        g_failed++;                                                              \
    }                                                                            \
} while (0)

static const char BODY[] = "{\"entities\":[]}";

/* The interface hands text over as process-heap strings (sh_iface_text_free). HOIF copies a
 * slot's *out into the test's buffer and releases it; HOIFS does the same for a returned string and is 1 when
 * there was one. */
static intptr_t hoif_take(char *buf, size_t cap, intptr_t r)
{
    ho_copy(buf, cap, g_ho[0], "hoif");
    sh_iface_text_free(g_ho[0]);
    g_ho[0] = NULL;
    return r;
}
static int hoif_str(char *buf, size_t cap, char *text)
{
    ho_copy(buf, cap, text, "hoif");
    if (!text && buf && cap) buf[0] = 0;
    sh_iface_text_free(text);
    return text != NULL;
}
#define HOIF(buf, call) ((int)hoif_take((buf), sizeof(buf), (g_ho[0] = NULL, (intptr_t)(call))))
#define HOIFS(buf, call) hoif_str((buf), sizeof(buf), (call))

/* The paths in force, into the test's buffers (whole, or the test ends). */
static void eff_paths(char *load, int load_cap, char *save, int save_cap)
{
    if (load) ho_str(load, (size_t)load_cap, sh_rawmap_load_path());
    if (save) ho_str(save, (size_t)save_cap, sh_rawmap_save_path());
}

static int save_is_default(void)
{
    char *eff = sh_rawmap_save_path(), *def = sh_rawmap_default_path();
    int same = eff && def && eff[0] && _stricmp(eff, def) == 0;
    free(eff);
    free(def);
    return same;
}

static int temp_path(const char *name, char *out, size_t cap)
{
    char dir[MAX_PATH];
    if (GetTempPathA((DWORD)sizeof dir, dir) == 0) return 0;
    _snprintf_s(out, cap, _TRUNCATE, "%s%s", dir, name);
    return 1;
}

/* Setting the LOAD source validates the file, so it has to exist and parse as a rawmap. */
static int make_json(const char *name, char *out, size_t cap)
{
    HANDLE h;
    DWORD wrote = 0;
    if (!temp_path(name, out, cap)) return 0;
    h = CreateFileA(out, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    WriteFile(h, BODY, (DWORD)(sizeof BODY - 1), &wrote, NULL);
    CloseHandle(h);
    return 1;
}

static int file_exists(const char *p)
{
    DWORD a = GetFileAttributesA(p);
    return (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY)) ? 1 : 0;
}

static void clean_state(void)
{
    sh_rawmap_swap_set_source(NULL);
    sh_rawmap_set_save_target(NULL);
}

/* --------------------------------------------------------------------------------------------- */

/* Save Rawmap As picks a file, and Save keeps writing there. */
static void a_chosen_file_stays_chosen(void)
{
    char picked[MAX_PATH], save[MAX_PATH];

    printf("\n-- a file chosen for saving is still the target after the write\n");

    clean_state();
    CHECK(save_is_default());
    CHECK(temp_path("rawmap_test_export.json", picked, sizeof picked));
    DeleteFileA(picked);

    CHECK(sh_rawmap_set_save_target(picked) == 1);
    eff_paths(NULL, 0, save, (int)sizeof save);
    printf("   chosen:           save to: %s\n", save);
    CHECK(_stricmp(save, picked) == 0);
    CHECK(!save_is_default());

    CHECK(sh_rawmap_test_write(BODY, sizeof BODY - 1) == (sizeof BODY - 1));
    CHECK(file_exists(picked));                       /* the file is at the chosen path */

    eff_paths(NULL, 0, save, (int)sizeof save);
    printf("   after the write:  save to: %s\n", save);
    CHECK(_stricmp(save, picked) == 0);               /* THE POINT: still there */
    CHECK(!save_is_default());

    DeleteFileA(picked);
    clean_state();
}

/* A write that FAILED keeps its aim, so a retry still goes to the named file. */
static void a_failed_write_keeps_its_destination(void)
{
    char save[MAX_PATH];
    /* a path that cannot be created: a directory component that is not a directory */
    static const char bad[] = "\\\\?\\Z:\\no-such-volume\\nope.json";

    printf("\n-- a write that fails keeps the destination, so a retry is still aimed there\n");

    clean_state();
    CHECK(sh_rawmap_set_save_target(bad) == 1);
    CHECK(sh_rawmap_test_write(BODY, sizeof BODY - 1) == 0);   /* the write fails */

    eff_paths(NULL, 0, save, (int)sizeof save);
    printf("   after the failure: save to: %s\n", save);
    CHECK(_stricmp(save, bad) == 0);
    CHECK(!save_is_default());

    clean_state();
}

/* THE ARCHIVE RULE. Opening a rawmap must never aim saves at it. */
static void opening_a_rawmap_never_aims_saves_at_it(const char *archive)
{
    char save[MAX_PATH];

    printf("\n-- opening a rawmap leaves saves on the usual file\n");

    clean_state();
    CHECK(sh_rawmap_swap_set_source(archive) == 1);

    eff_paths(NULL, 0, save, (int)sizeof save);
    printf("   after opening:    save to: %s\n", save);
    CHECK(_stricmp(save, archive) != 0);              /* not the opened file */
    CHECK(save_is_default());

    clean_state();
}

/* Choosing the opened rawmap is allowed -- it just has to be asked for. */
static void choosing_the_opened_rawmap_works(const char *archive)
{
    char save[MAX_PATH];

    printf("\n-- choosing the opened rawmap aims saves at it\n");

    clean_state();
    CHECK(sh_rawmap_swap_set_source(archive) == 1);
    CHECK(sh_rawmap_set_save_target(archive) == 1);

    eff_paths(NULL, 0, save, (int)sizeof save);
    printf("   after choosing:   save to: %s\n", save);
    CHECK(_stricmp(save, archive) == 0);

    clean_state();
}

/* Opening a different map drops the target, so it cannot follow the person around. */
static void a_different_map_drops_the_target(void)
{
    char picked[MAX_PATH], save[MAX_PATH];

    printf("\n-- opening a different map puts saves back on the usual file\n");

    clean_state();
    CHECK(temp_path("rawmap_test_export3.json", picked, sizeof picked));
    CHECK(sh_rawmap_set_save_target(picked) == 1);
    CHECK(!save_is_default());

    sh_rawmap_clear_save_target_for_new_map();

    eff_paths(NULL, 0, save, (int)sizeof save);
    printf("   after the change: save to: %s\n", save);
    CHECK(save_is_default());

    clean_state();
}

/* A bare word is not a destination: it would land in DOOM's own install folder. */
static void a_bare_word_is_refused(void)
{
    printf("\n-- a name with no folder is refused\n");

    clean_state();
    CHECK(sh_rawmap_set_save_target("banana") == 0);
    CHECK(save_is_default());

    clean_state();
}

/* Picking the usual file is not a choice to keep saves off it, so nothing is held. */
static void picking_the_usual_file_holds_nothing(void)
{
    char dflt[MAX_PATH] = "", target[MAX_PATH] = "x";

    printf("\n-- picking the usual file leaves nothing in force\n");

    clean_state();
    HOS(dflt, sh_rawmap_default_path());
    CHECK(dflt[0] != '\0');

    CHECK(sh_rawmap_set_save_target(dflt) == 1);
    HOS(target, sh_rawmap_save_target());
    printf("   after picking it: target is %s\n", target[0] ? target : "(nothing)");
    CHECK(target[0] == '\0');            /* the tick stays clear */
    CHECK(save_is_default());

    clean_state();
}

/* Picking the usual file releases a chosen one. */
static void picking_the_usual_file_releases_a_chosen_one(void)
{
    char dflt[MAX_PATH] = "", picked[MAX_PATH], target[MAX_PATH] = "x";

    printf("\n-- picking the usual file releases a file chosen before it\n");

    clean_state();
    HOS(dflt, sh_rawmap_default_path());
    CHECK(temp_path("rawmap_test_export5.json", picked, sizeof picked));
    CHECK(sh_rawmap_set_save_target(picked) == 1);
    CHECK(!save_is_default());

    CHECK(sh_rawmap_set_save_target(dflt) == 1);
    HOS(target, sh_rawmap_save_target());
    CHECK(target[0] == '\0');
    CHECK(save_is_default());

    clean_state();
}

/* Write a file with exact bytes -- these tests are about what the LAST bytes say. */
static int write_file(const char *name, const char *bytes, char *out, size_t cap)
{
    HANDLE h;
    DWORD wrote = 0;
    if (!temp_path(name, out, cap)) return 0;
    h = CreateFileA(out, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    WriteFile(h, bytes, (DWORD)strlen(bytes), &wrote, NULL);
    CloseHandle(h);
    return 1;
}

/* What `sh_rawmaps list` counts as a rawmap: config.json, install.json and *.snapmap.json prefabs are
 * JSON but not maps. A prefab has a top-level "entities" array like a map, so the engine's top-level "~type" tells
 * them apart. */
static void looks_like_rawmap_tells_them_apart(void)
{
    char p[MAX_PATH];

    printf("\n-- what counts as a rawmap (the `list` filter)\n");

    /* a rawmap: keys come out sorted, so "~type" is second to last */
    CHECK(write_file("rawmap_sniff_map.json",
                     "{\"entities\":[],\"version\":111,\"~type\":\"idSnapMap\",\"~version\":111}",
                     p, sizeof p));
    printf("   rawmap                        -> %d\n", sh_rawmap_looks_like_rawmap(p));
    CHECK(sh_rawmap_looks_like_rawmap(p) == 1);
    DeleteFileA(p);

    /* a PREFAB: the same "entities" array, a different type */
    CHECK(write_file("rawmap_sniff_prefab.json",
                     "{\"cameraYaw\":125.5,\"entities\":[],\"grabAxis\":0,"
                     "\"~type\":\"idSnapEntityPrefab\",\"~version\":111}",
                     p, sizeof p));
    printf("   prefab                        -> %d\n", sh_rawmap_looks_like_rawmap(p));
    CHECK(sh_rawmap_looks_like_rawmap(p) == 0);
    DeleteFileA(p);

    /* a prefab holding MAP geometry, so the string idSnapMap appears -- as a PREFIX of
     * idSnapMapCapEntity. Searching without the closing quote would call this a map. */
    CHECK(write_file("rawmap_sniff_prefab_caps.json",
                     "{\"entities\":[{\"~type\":\"idSnapMapCapEntity\"}],"
                     "\"~type\":\"idSnapEntityPrefab\",\"~version\":111}",
                     p, sizeof p));
    printf("   prefab of map caps            -> %d\n", sh_rawmap_looks_like_rawmap(p));
    CHECK(sh_rawmap_looks_like_rawmap(p) == 0);
    DeleteFileA(p);

    /* our own settings files, which sit in the DEFAULT rawmap folder */
    CHECK(write_file("rawmap_sniff_config.json",
                     "{\"schema_version\":1,\"settings\":{\"theme\":\"dark\"}}", p, sizeof p));
    printf("   config.json                   -> %d\n", sh_rawmap_looks_like_rawmap(p));
    CHECK(sh_rawmap_looks_like_rawmap(p) == 0);
    DeleteFileA(p);

    /* not JSON at all */
    CHECK(write_file("rawmap_sniff_binary.json", "\x1f\x8b\x08 not json", p, sizeof p));
    printf("   not JSON                      -> %d\n", sh_rawmap_looks_like_rawmap(p));
    CHECK(sh_rawmap_looks_like_rawmap(p) == 0);
    DeleteFileA(p);

    /* a pretty-printed rawmap: sh_pretty_on re-lays these out, so the search cannot assume there
     * is no space after the colon */
    CHECK(write_file("rawmap_sniff_pretty.json",
                     "{\n  \"entities\": [],\n  \"version\": 111,\n"
                     "  \"~type\": \"idSnapMap\",\n  \"~version\": 111\n}\n",
                     p, sizeof p));
    printf("   pretty-printed rawmap         -> %d\n", sh_rawmap_looks_like_rawmap(p));
    CHECK(sh_rawmap_looks_like_rawmap(p) == 1);
    DeleteFileA(p);

    /* a rawmap whose save carries the product's member after "~type" (map_carrier.h): a
     * navigation bake pushes the root type tag far beyond the last 8 KiB */
    {
        static char big[12000 + 400];
        size_t n = 0;
        n += (size_t)sprintf_s(big + n, sizeof big - n,
                               "{\"entities\":[],\"version\":111,\"~type\":\"idSnapMap\",\"~version\":111,"
                               "\"snapmap-plus\":{\"format\":3,\"nav\":[{\"module\":\"m\",\"class\":\"c\",\"data\":[\"");
        memset(big + n, 'A', 12000);
        n += 12000;
        n += (size_t)sprintf_s(big + n, sizeof big - n, "\"]}]}}");
        CHECK(write_file("rawmap_sniff_carrier.json", big, p, sizeof p));
        printf("   rawmap with a long carrier    -> %d\n", sh_rawmap_looks_like_rawmap(p));
        CHECK(sh_rawmap_looks_like_rawmap(p) == 1);
        DeleteFileA(p);
        /* the same member on a prefab is still not a map */
        n = 0;
        n += (size_t)sprintf_s(big + n, sizeof big - n,
                               "{\"entities\":[],\"~type\":\"idSnapEntityPrefab\",\"~version\":111,"
                               "\"snapmap-plus\":{\"format\":3,\"nav\":[{\"module\":\"m\",\"class\":\"c\",\"data\":[\"");
        memset(big + n, 'A', 12000);
        n += 12000;
        n += (size_t)sprintf_s(big + n, sizeof big - n, "\"]}]}}");
        CHECK(write_file("rawmap_sniff_carrier_prefab.json", big, p, sizeof p));
        printf("   prefab with a long carrier    -> %d\n", sh_rawmap_looks_like_rawmap(p));
        CHECK(sh_rawmap_looks_like_rawmap(p) == 0);
        DeleteFileA(p);
    }

    /* and real engine-written rawmaps checked into tests\fixtures\maps (hermetic, independent of
     * whatever may currently sit at %LOCALAPPDATA%\snapmap-plus\rawmaps\rawmap.json) */
    {
        static const char *const fixtures[] = {
            "fixtures\\maps\\vanilla_camera_water_logic_timeline.json",
            "fixtures\\maps\\resized_grid_room.json"
        };
        char exe[MAX_PATH] = "";
        char *slash;
        if (GetModuleFileNameA(NULL, exe, (DWORD)(sizeof exe)) > 0 &&
            (slash = strrchr(exe, '\\')) != NULL) {
            *slash = '\0';
            if ((slash = strrchr(exe, '\\')) != NULL) *slash = '\0'; /* tests\obj -> tests */
            for (size_t i = 0; i < sizeof fixtures / sizeof fixtures[0]; i++) {
                char real[MAX_PATH] = "";
                _snprintf_s(real, sizeof real, _TRUNCATE, "%s\\%s", exe, fixtures[i]);
                CHECK(file_exists(real));
                printf("   fixture %-48s -> %d\n", fixtures[i], sh_rawmap_looks_like_rawmap(real));
                CHECK(sh_rawmap_looks_like_rawmap(real) == 1);
            }
        } else {
            CHECK(0);
        }
    }
}

static void refused_menu_save_changes_nothing(void)
{
    char original[MAX_PATH], requested[MAX_PATH], actual[MAX_PATH], message[192];
    sh_rawmap_configure_fn configure = NULL;
    clean_state();
    CHECK(temp_path("rawmap_review_original.json", original, sizeof original));
    CHECK(temp_path("rawmap_review_requested.json", requested, sizeof requested));
    CHECK(sh_rawmap_set_save_target(original));
    sh_rawmap_get_slots(NULL, &configure, NULL);
    CHECK(HOIF(message, configure(NULL, NULL, requested, -1, HO_P(0))) == 0);
    HOS(actual, sh_rawmap_save_target());
    CHECK(strcmp(actual, original) == 0);
    CHECK(strstr(message, "no editor") != NULL);
    CHECK(HOIF(message, configure(NULL, NULL, NULL, 5, HO_P(0))) == 0);
    clean_state();
}

static void missing_overwrite_protection_refuses_opening(const char *archive)
{
    sh_rawmap_configure_fn configure = NULL;
    char before[MAX_PATH], after[MAX_PATH], message[192];
    clean_state();
    sh_rawmap_set_branch_tag(1);
    HOS(before, sh_rawmap_load_path());
    sh_rawmap_get_slots(NULL, &configure, NULL);
    CHECK(!sh_rawmap_load_is_safe());
    CHECK(!HOIF(message, configure(NULL, archive, NULL, 2, HO_P(0))));
    HOS(after, sh_rawmap_load_path());
    CHECK(strcmp(before, after) == 0);
    CHECK(strstr(message, "overwriting the map a rawmap opens over") != NULL);
    sh_rawmap_set_branch_tag(0);
    CHECK(sh_rawmap_load_is_safe());
    sh_rawmap_set_branch_tag(1);
}

static int live_serializations;
static void *fixture_idstr_ctor(void *self, const char *initial)
{ (void)initial; memset(self, 0, IDSTR_SIZE); return self; }
static void fixture_idstr_dtor(void *self) { (void)self; }
static unsigned char fixture_serialize(void *map, void *out, unsigned char compact)
{
    (void)map; (void)compact;
    ++live_serializations;
    *(int *)((char *)out + IDSTR_LEN_OFF) = sizeof BODY - 1;
    *(const char **)((char *)out + IDSTR_DATA_OFF) = BODY;
    return 1;
}
static unsigned char fixture_map_to_json(void *map, void *out, unsigned char compact)
{ return sh_ser_detour(map, out, compact); }

static int snapshot_visits, snapshot_accept;
static int fixture_visit(const void *map, const void *out, void *ctx)
{
    CHECK(map == (void *)1 && ctx == (void *)2);
    CHECK(*(const char *const *)((const char *)out + IDSTR_DATA_OFF) == BODY);
    CHECK(g_snapshot_depth == 1);
    snapshot_visits++;
    if (snapshot_accept < 0) RaiseException(0xe0000001, 0, 0, NULL);
    return snapshot_accept;
}

static void snapshots_visit_without_save_effects(void)
{
    unsigned char str[IDSTR_SIZE] = {0};
    unsigned long before = sh_rawmap_save_count();
    int caught = 0;
    clean_state();
    g_ser_orig = fixture_serialize;
    snapshot_visits = 0; snapshot_accept = 1;
    CHECK(sh_rawmap_snapshot_inspect(fixture_map_to_json,(void *)1,str,fixture_visit,(void *)2));
    CHECK(snapshot_visits == 1 && sh_rawmap_save_count() == before);
    CHECK(!g_snapshot_depth && !g_snapshot_visit && !g_snapshot_visit_ctx);
    CHECK(sh_rawmap_snapshot(fixture_map_to_json,(void *)1,str));
    CHECK(snapshot_visits == 1);
    snapshot_accept = 0;
    CHECK(!sh_rawmap_snapshot_inspect(fixture_map_to_json,(void *)1,str,fixture_visit,(void *)2));
    snapshot_accept = -1;
    __try { sh_rawmap_snapshot_inspect(fixture_map_to_json,(void *)1,str,fixture_visit,(void *)2); }
    __except(EXCEPTION_EXECUTE_HANDLER) { caught = 1; }
    CHECK(caught && !g_snapshot_depth && !g_snapshot_visit && !g_snapshot_visit_ctx);
    CHECK(sh_rawmap_save_count() == before);
    g_ser_orig = NULL;
    clean_state();
}

static void a_live_export_writes_once(void)
{
    char target[MAX_PATH], msg[192];
    unsigned long before = sh_rawmap_save_count();
    unsigned long long wrote = 0;
    clean_state();
    CHECK(temp_path("rawmap_review_live.json", target, sizeof target));
    CHECK(sh_rawmap_set_save_target(target));
    g_map_to_json = fixture_map_to_json;
    g_ser_orig = fixture_serialize;
    g_idstr_ctor = fixture_idstr_ctor;
    g_idstr_dtor = fixture_idstr_dtor;
    live_serializations = 0;
    CHECK(HO(msg, sh_rawmap_write_from_live((void *)1, target, HO_P(0), &wrote)));
    CHECK(live_serializations == 1 && wrote == sizeof BODY - 1);
    CHECK(sh_rawmap_save_count() == before + 1);
    CHECK(g_snapshot_depth == 0);
    CHECK(strstr(msg, "Saved the open map to ") != NULL && strstr(msg, "rawmap_review_live.json") != NULL);
    g_map_to_json = NULL;
    g_ser_orig = NULL;
    g_idstr_ctor = NULL;
    g_idstr_dtor = NULL;
    DeleteFileA(target);
    clean_state();
}

static void a_live_export_is_pretty_when_asked(void)
{
    char target[MAX_PATH], msg[192], bytes[128] = {0};
    unsigned long long wrote = 0;
    DWORD got = 0;
    HANDLE h;
    clean_state();
    CHECK(temp_path("rawmap_review_pretty.json", target, sizeof target));
    g_map_to_json = fixture_map_to_json;
    g_ser_orig = fixture_serialize;
    g_idstr_ctor = fixture_idstr_ctor;
    g_idstr_dtor = fixture_idstr_dtor;
    g_pretty_on = 1;
    CHECK(HO(msg, sh_rawmap_write_from_live((void *)1, target, HO_P(0), &wrote)));
    g_pretty_on = 0;
    CHECK(wrote > sizeof BODY - 1);
    h = CreateFileA(target, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(h != INVALID_HANDLE_VALUE);
    if (h != INVALID_HANDLE_VALUE) {
        CHECK(ReadFile(h, bytes, sizeof bytes - 1, &got, NULL));
        CloseHandle(h);
        CHECK(got == wrote && strchr(bytes, '\n') != NULL);
    }
    g_map_to_json = NULL;
    g_ser_orig = NULL;
    g_idstr_ctor = NULL;
    g_idstr_dtor = NULL;
    DeleteFileA(target);
    clean_state();
}

static void an_existing_scratch_file_survives(void)
{
    char target[MAX_PATH], scratch[MAX_PATH], bytes[64] = {0};
    HANDLE h;
    DWORD got = 0;
    static const char saved[] = "previous scratch contents";
    CHECK(temp_path("rawmap_review_atomic.json", target, sizeof target));
    CHECK(write_file("rawmap_review_atomic.json.tmp", saved, scratch, sizeof scratch));
    CHECK(sh_rawmap_set_save_target(target));
    CHECK(sh_rawmap_test_write(BODY, sizeof BODY - 1) == sizeof BODY - 1);
    h = CreateFileA(scratch, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(h != INVALID_HANDLE_VALUE);
    if (h != INVALID_HANDLE_VALUE) {
        CHECK(ReadFile(h, bytes, sizeof bytes - 1, &got, NULL));
        CloseHandle(h);
        CHECK(strcmp(bytes, saved) == 0);
    }
    /* A target locked against replacement must retain its original complete bytes. */
    h = CreateFileA(target, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(h != INVALID_HANDLE_VALUE);
    if (h != INVALID_HANDLE_VALUE) {
        CHECK(sh_rawmap_test_write("replacement", 11) == 0);
        memset(bytes, 0, sizeof bytes);
        CHECK(ReadFile(h, bytes, sizeof bytes - 1, &got, NULL));
        CHECK(strcmp(bytes, BODY) == 0);
        CloseHandle(h);
    }
    DeleteFileA(scratch);
    DeleteFileA(target);
    clean_state();
}

static void large_sources_use_native_lengths(void)
{
    char path[MAX_PATH], message[256], block[65536];
    HANDLE file;
    DWORD wrote;
    size_t i, length = 0;
    char *body;
    CHECK(temp_path("rawmap_large_source.json", path, sizeof(path)));
    file = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(file != INVALID_HANDLE_VALUE);
    if (file == INVALID_HANDLE_VALUE) return;
    memset(block, ' ', sizeof(block));
    CHECK(WriteFile(file, "{", 1, &wrote, NULL) && wrote == 1);
    for (i = 0; i < 1040; i++) {
        if (!WriteFile(file, block, sizeof(block), &wrote, NULL) || wrote != sizeof(block)) {
            CHECK(0); CloseHandle(file); DeleteFileA(path); return;
        }
    }
    CHECK(WriteFile(file, "}", 1, &wrote, NULL) && wrote == 1);
    CloseHandle(file);
    CHECK(sh_rawmap_validate_source(path, NULL));
    CHECK(sh_rawmap_swap_set_source(path));
    {
        int importing = 0;
        body = read_source_file_why(&length, NULL, &importing);
    }
    CHECK(body && length == (size_t)1040 * sizeof(block) + 2);
    if (body) {
        CHECK(body[0] == '{' && body[length - 1] == '}' && !body[length]);
        HeapFree(GetProcessHeap(), 0, body);
    }
    CHECK(sh_rawmap_swap_set_source(NULL));
    DeleteFileA(path); clean_state();
}

/* ---- maps in an earlier shape are refused ------------------------------------------------- */

/* A map in the earlier shape: packages ride as "smpkg." string variables beside an ordinary one, and allocCount[4]
 * counts all three. */
static const char LEGACY_MAP[] =
    "{\"~type\":\"idSnapMap\",\"entities\":[],\"variables\":{\"allocCount\":[0,0,0,0,3],"
    "\"string\":["
    "{\"info\":{\"name\":\"smpkg.acceptance.cyberdemon.0.2.0123456789abcdef\",\"~type\":\"snapVarInfo_t\"},"
    "\"initialValue\":\"QUJD\"},"
    "{\"info\":{\"name\":\"door_label\",\"~type\":\"snapVarInfo_t\"},\"initialValue\":\"Open\"},"
    "{\"info\":{\"name\":\"smpkg.acceptance.cyberdemon.1.2.0123456789abcdef\",\"~type\":\"snapVarInfo_t\"},"
    "\"initialValue\":\"REVG\"}"
    "]}}";

static char g_parsed[2048];
static int g_parses;
static int fixture_deser(const char *json, void *out_map)
{
    (void)out_map;
    g_parses++;
    strncpy_s(g_parsed, sizeof g_parsed, json ? json : "", _TRUNCATE);
    return 1;
}

/* A refused parse leaves the engine with nothing parsed and the load's refusal as the plain sentence. */
static void refused_plainly(int parses_before, int refusals_before)
{
    char refusal[256];
    CHECK(g_parses == parses_before);
    CHECK(log_refused == refusals_before + 1);
    CHECK(HO(refusal, sh_modmanifest_load_refusal(HO_P(0))) &&
          !strcmp(refusal, "This map was saved by an earlier Snapmap+; run the Snapmap+ installer to update it."));
    (void)sh_modmanifest_load_notes_flush(0);
}

/* Every load the parse detour sees (a local save, a published map) refuses a map in an earlier shape before the
 * engine parses it; a map in the current shape, or one whose words only look like a family's, parses. */
static void earlier_shape_maps_are_refused(void)
{
    static const char plain[] = "{\"~type\":\"idSnapMap\",\"entities\":[]}";
    static const struct { const char *name, *value; int earlier; } families[] = {
        {"smpkg.a.0.1.0123456789abcdef", "QUJD", 1},
        {"smpmod1.0.1", "{\\\"id\\\":\\\"tiny\\\",\\\"bundle\\\":\\\"damaged\\\"}", 1},
        {"smp.render.v1", "1;0;0;0;0;0;0;0", 1},
        {"smp.render.v1","2;check the west door",0},{"smp.bounds.v1","2;900",0},
        {"smp.render.v1","2;1;400;",1}, {"smp.bounds.v1", "1;32672", 1},
        {"smnav1.ind_dlc/room.monster48.0.1.0123456789abcdef.fedcba9876543210", "QUJD", 1},
        {"smpbind.x.0123456789abcdef", "QUJD", 0}, {"smpref.y.0123456789abcdef", "QUJD", 0},
        {"smpprod1.v0.2.1-beta.24", "QUJD", 0}, {"smp.render.v1", "QUJD", 0} };
    char map[1024];
    size_t i;
    int parses, refusals;
    printf("\n-- a map in an earlier shape is refused with the plain sentence; its text is unchanged\n");
    clean_state();
    g_deser_orig = fixture_deser;

    g_parses = 0; log_refused = 0;
    CHECK(sh_deser_detour(LEGACY_MAP, (void *)1) == 0);
    refused_plainly(0, 0);
    CHECK(strstr(LEGACY_MAP, "smpkg.") != NULL);   /* the engine's own buffer is never edited */
    for (i = 0; i < sizeof families / sizeof families[0]; i++) {
        _snprintf_s(map, sizeof map, _TRUNCATE,
                    "{\"~type\":\"idSnapMap\",\"entities\":[],\"variables\":{\"allocCount\":[0,0,0,0,1],\"string\":["
                    "{\"info\":{\"name\":\"%s\",\"~type\":\"snapVarInfo_t\"},\"initialValue\":\"%s\"}]}}",
                    families[i].name, families[i].value);
        parses = g_parses; refusals = log_refused;
        if (families[i].earlier) {
            CHECK(sh_deser_detour(map, (void *)1) == 0);
            refused_plainly(parses, refusals);
        } else {
            CHECK(sh_deser_detour(map, (void *)1) == 1);
            CHECK(g_parses == parses + 1 && log_refused == refusals && strcmp(map, g_parsed) == 0);
        }
    }
    {
        static const char id_rows[] = "{\"~type\":\"idSnapMap\",\"entities\":[],\"snapmap-plus\":{\"format\":1,"
            "\"mods\":[{\"id\":\"alex.pink-imp\",\"version\":\"1\",\"bundle\":\"" "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
            "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa" "\",\"size\":1,\"roots\":[]}]}}";
        parses = g_parses; refusals = log_refused;
        CHECK(sh_deser_detour(id_rows, (void *)1) == 0);
        refused_plainly(parses, refusals);
    }

    /* The current shape is handed to the engine byte for byte. */
    g_parses = 0; log_refused = 0;
    CHECK(sh_deser_detour(plain, (void *)1) == 1);
    CHECK(g_parses == 1 && log_refused == 0 && strcmp(g_parsed, plain) == 0);
    /* A name that only looks like a family, or a family's words in a value, is the author's. */
    {
        static const char lookalike[] =
            "{\"variables\":{\"allocCount\":[0,0,0,0,1],\"string\":["
            "{\"info\":{\"name\":\"notes smpkg.\",\"~type\":\"snapVarInfo_t\"},\"initialValue\":\"smnav1.x\"}]}}";
        g_parses = 0; log_refused = 0;
        CHECK(sh_deser_detour(lookalike, (void *)1) == 1);
        CHECK(log_refused == 0 && strcmp(g_parsed, lookalike) == 0);
    }
    g_deser_orig = NULL;
    clean_state();
}

/* The editor can reload into the same map object. Every parse still counts as a
 * new map for anything keyed on the open map, so a module copy can never keep
 * the previous map's cut placement grid. */
static void a_reload_into_the_same_map_object_is_a_new_map(void)
{
    static const char plain[] = "{\"~type\":\"idSnapMap\",\"entities\":[]}";
    void *same = (void *)1;
    unsigned long generation;
    int opened;
    printf("\n-- a reload into the same map object is a new map\n");
    clean_state();
    g_deser_orig = fixture_deser;
    generation = sh_rawmap_load_generation();
    opened = g_maps_opened;
    CHECK(sh_deser_detour(plain, same) == 1);
    CHECK(sh_deser_detour(plain, same) == 1);
    CHECK(g_maps_opened == opened + 2);   /* each parse drops the last map's cut models */
    CHECK(sh_rawmap_load_generation() == generation + 2);
    g_deser_orig = NULL;
    clean_state();
}

/* The editor reload's parse: what LoadMap's DeserializeFromJson sees between
 * sh_rawmap_prepare_reload and sh_rawmap_reload_done. */
static int open_through_reload(const char *borrowed)
{
    char why[1280];
    int rc;
    if (!HO(why, sh_rawmap_prepare_reload(HO_P(0)))) return -1;
    rc = sh_deser_detour(borrowed, (void *)1);
    sh_rawmap_reload_done(0, 0);
    return rc;
}

/* A rawmap opened through the reload is refused the same way. */
static void a_staged_rawmap_in_an_earlier_shape_is_refused(void)
{
    char staged[MAX_PATH];
    printf("\n-- a rawmap in an earlier shape is refused the same way\n");
    clean_state();
    CHECK(write_file("rawmap_legacy_payload.json", LEGACY_MAP, staged, sizeof staged));
    CHECK(sh_rawmap_swap_set_source(staged));
    sh_rawmap_set_branch_tag(0);                /* this test installs no IsBranchMap answer */
    g_deser_orig = fixture_deser;
    g_parses = 0; log_refused = 0;
    CHECK(open_through_reload("{\"~type\":\"idSnapMap\",\"entities\":[]}") == 0);
    refused_plainly(0, 0);
    sh_rawmap_set_branch_tag(1);
    g_deser_orig = NULL;
    DeleteFileA(staged);
    clean_state();
}

/* A rawmap the swap opens is a new map until a save names it: its identity is
 * the rawmap's, not the saved map whose id the reload borrowed. */
static void a_rawmap_open_is_unsaved_until_its_first_save(void)
{
    static const char plain[] = "{\"~type\":\"idSnapMap\",\"entities\":[]}";
    unsigned char str[IDSTR_SIZE] = {0};
    char staged[MAX_PATH], name[MAX_PATH];
    printf("\n-- a rawmap opened as a new map is unsaved until its first save\n");
    clean_state();
    CHECK(write_file("rawmap_open_unsaved.json", plain, staged, sizeof staged));
    CHECK(sh_rawmap_swap_set_source(staged));
    sh_rawmap_set_branch_tag(0);
    g_deser_orig = fixture_deser;
    CHECK(!HO(name, sh_rawmap_open_unsaved(HO_P(0))) && !name[0]);
    CHECK(open_through_reload("{\"~type\":\"idSnapMap\",\"entities\":[{}]}") == 1);
    CHECK(HO(name, sh_rawmap_open_unsaved(HO_P(0))) && !strcmp(name, "rawmap_open_unsaved.json"));
    /* An export of the live map (a snapshot) is not a save. */
    g_ser_orig = fixture_serialize;
    CHECK(sh_rawmap_snapshot(fixture_map_to_json, (void *)1, str));
    CHECK(sh_rawmap_open_unsaved(NULL));
    /* The first save names it. */
    CHECK(sh_ser_detour((void *)1, str, 1) == 1);
    CHECK(!HO(name, sh_rawmap_open_unsaved(HO_P(0))) && !name[0]);
    /* Opened again, then the engine's own map: that map is itself. */
    CHECK(open_through_reload(plain) == 1 && sh_rawmap_open_unsaved(NULL));
    CHECK(sh_deser_detour(plain, (void *)1) == 1 && !sh_rawmap_open_unsaved(NULL));
    g_ser_orig = NULL;
    sh_rawmap_set_branch_tag(1);
    g_deser_orig = NULL;
    DeleteFileA(staged);
    clean_state();
}

static int g_single_pass_assigns;
static char g_single_pass_buf[4096];
static void *single_pass_idstr_assign(void *dst, const void *src)
{
    const unsigned char *s = (const unsigned char *)src;
    int len = *(const int *)(s + IDSTR_LEN_OFF);
    const char *data = *(const char *const *)(s + IDSTR_DATA_OFF);
    size_t n = (len > 0 && data) ? (size_t)len : 0;
    g_single_pass_assigns++;
    if (n >= sizeof g_single_pass_buf) n = sizeof g_single_pass_buf - 1;
    if (n) memcpy(g_single_pass_buf, data, n);
    g_single_pass_buf[n] = 0;
    *(int *)((unsigned char *)dst + IDSTR_LEN_OFF) = (int)n;
    *(const char **)((unsigned char *)dst + IDSTR_DATA_OFF) = g_single_pass_buf;
    return dst;
}

static void saves_embed_all_parts_in_one_pass(void)
{
    unsigned char str[IDSTR_SIZE] = {0};
    sh_modmanifest_row r;
    static const char WANT[] =
        "{\"entities\":[],\"snapmap-plus\":{\"format\":3,"
        "\"mods\":[{\"mod\":\"testalph\",\"name\":\"test.alpha\",\"size\":1024,\"local\":true,\"roots\":[\"map\"]}],"
        "\"settings\":{\"render\":\"4;0\"},"
        "\"nav\":[{\"module\":\"a/b\",\"class\":\"monster48\",\"digest\":\"0123456789abcdef\","
        "\"geom\":\"fedcba9876543210\",\"data\":[\"QUJD\"]}]}}";
    printf("\n-- sh_ser_detour embeds settings, nav, and mods in a single sh_carrier_put_all pass\n");
    clean_state();
    memset(&r, 0, sizeof r);
    strcpy_s(r.salt, sizeof r.salt, "testalph");
    r.name = "test.alpha";
    strcpy_s(r.build, sizeof r.build, SH_MODMANIFEST_LOCAL_BUILD);
    r.size = 1024;
    r.uses_map = 1;
    CHECK(sh_modmanifest_current_use_map(&r));

    g_stub_settings_op = SH_CARRIER_PART_SET;
    g_stub_settings_json = "{\"render\":\"4;0\"}";
    g_stub_nav_op = SH_CARRIER_PART_SET;
    g_stub_nav_json = "[{\"module\":\"a/b\",\"class\":\"monster48\",\"digest\":\"0123456789abcdef\","
                      "\"geom\":\"fedcba9876543210\",\"data\":[\"QUJD\"]}]";
    g_stub_nav_sets = 1;
    g_single_pass_assigns = 0;
    g_single_pass_buf[0] = 0;
    g_idstr_assign = single_pass_idstr_assign;
    g_ser_orig = fixture_serialize;

    CHECK(sh_ser_detour((void *)1, str, 1) == 1);
    CHECK(g_single_pass_assigns == 1);
    if (strcmp(g_single_pass_buf, WANT) != 0)
        fprintf(stderr, "  got:  %s\n  want: %s\n", g_single_pass_buf, WANT);
    CHECK(!strcmp(g_single_pass_buf, WANT));

    g_ser_orig = NULL;
    g_idstr_assign = NULL;
    g_stub_settings_op = SH_CARRIER_PART_KEEP;
    g_stub_settings_json = NULL;
    g_stub_nav_op = SH_CARRIER_PART_KEEP;
    g_stub_nav_json = NULL;
    g_stub_nav_sets = 0;
    sh_modmanifest_reset();
    clean_state();
}

/* A save never embeds a package: the serializer's bytes reach the caller unchanged. */
static void saves_carry_no_package_payload(void)
{
    unsigned char str[IDSTR_SIZE] = {0};
    printf("\n-- a save keeps the engine's own bytes\n");
    clean_state();
    g_ser_orig = fixture_serialize;
    CHECK(sh_ser_detour((void *)1, str, 1) == 1);
    CHECK(*(const char *const *)(str + IDSTR_DATA_OFF) == BODY);
    CHECK(*(const int *)(str + IDSTR_LEN_OFF) == (int)(sizeof BODY - 1));
    g_ser_orig = NULL;
    clean_state();
    saves_embed_all_parts_in_one_pass();
}

/* ---- the mods a rawmap names ------------------------------------------------------------------
 * The engine never parses a rawmap whose mods are missing: the swap falls back to the engine's own map, and the rawmap
 * hold (modpublished.c, linked for real) fetches its pinned rows' content or refuses a row that names no unit. The
 * store, dialog and worker are doubles behind sh_modpub_ops; the worker runs its job on the calling thread. */
#define HASH_A "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
#define MVAR(name, value) \
    "{\"info\":{\"name\":\"" name "\",\"~type\":\"snapVarInfo_t\"},\"initialValue\":\"" value "\"," \
    "\"~type\":\"snapVarString_t\"}"
#define MROW(salt, name, size) \
    "{\"mod\":\"" salt "\",\"name\":\"" name "\",\"size\":" size ",\"local\":true,\"roots\":[]}"
static const char MOD_MAP[] =
    "{\"~type\":\"idSnapMap\",\"entities\":[],\"variables\":{\"allocCount\":[0,0,0,0,1],\"string\":["
    MVAR("door_label", "RAWMAP_MARK") "]},"
    "\"snapmap-plus\":{\"format\":3,\"mods\":[" MROW("testalph", "test.alpha", "1048576") "]}}";
/* The same map with a pinned row: its content downloads with no question. */
static const char PIN_MAP[] =
    "{\"~type\":\"idSnapMap\",\"entities\":[],\"variables\":{\"allocCount\":[0,0,0,0,1],\"string\":["
    MVAR("door_label", "RAWMAP_MARK") "]},"
    "\"snapmap-plus\":{\"format\":3,\"mods\":[{\"mod\":\"testalph\",\"name\":\"test.alpha\",\"size\":1048576,"
    "\"units\":{\"entities/alpha\":\"" HASH_A "\"}}]}}";
static const char ENGINE_MAP[] = "{\"~type\":\"idSnapMap\",\"entities\":[],\"name\":\"ENGINE_MARK\"}";

extern unsigned long long g_mod_stub_export_result;
extern int g_mod_stub_export_calls;
extern char *g_mod_stub_export_path;
extern char g_mod_stub_import_cause[HO_TEXT];
extern const char *g_mod_stub_import_text;
extern int g_mod_stub_import_calls;

static struct {
    int installed, fetch_fails, asks, answer, answered, fetches, resumes, resume_hook, prints, toasts;
    int fault;                                   /* the mod check faults (an access violation) */
    char ask[256], print[1600], toast[1600], resume_note[256];
} R;

static int r_on_main(void *c) { (void)c; return 1; }
static int r_row_state(void *c, const sh_modmanifest_row *row, const char *subject, char **cause)
{
    (void)c; (void)subject;
    if (cause) *cause = NULL;
    if (R.fault) *(volatile int *)(uintptr_t)R.fault = 0;
    return (row->pinned || !row->build[0] || !strcmp(row->build, SH_MODMANIFEST_LOCAL_BUILD)) && R.installed ? SH_MODPUB_ROW_SERVED : SH_MODPUB_ROW_MISSING;
}
static int r_rescan(void *c) { (void)c; return 1; }
static int r_activate(void *c, const sh_modmanifest_list *rows) { (void)c; return (int)rows->count; }
static int r_can_ask(void *c) { (void)c; return 1; }
static int r_ask(void *c, unsigned gdm, unsigned set, const char *text)
{ (void)c; (void)gdm; (void)set; R.asks++; R.answered = 0; strcpy_s(R.ask, sizeof R.ask, text); return 10 + R.asks; }
static int r_poll(void *c, int ticket)
{ (void)c; (void)ticket; if (R.answered || !R.answer) return 0; R.answered = 1; return R.answer; }
static void r_release(void *c, int ticket) { (void)c; (void)ticket; }
static int r_worker_run(void *c, void (*job)(void *), void *ctx) { (void)c; job(ctx); return 1; }
static int r_fetch(void *c, const sh_modmanifest_row *row, sh_modpub_progress_fn progress,
                   volatile int *cancel)
{
    (void)c; (void)progress; (void)cancel;
    R.fetches++;
    if (R.fetch_fails) return -6;   /* MODNET_E_CANCELLED */
    if (!strcmp(row->salt, "testalph")) R.installed = 1;   /* the job's row carries the salt and build only */
    return 0;
}
static int r_resume(void *c, const sh_modpub_resume *r)
{
    (void)c;
    R.resumes++;
    R.resume_hook = r->hook;
    /* What the engine's resume does for a rawmap hold. */
    return HO(R.resume_note, sh_rawmap_reopen_after_mods(HO_P(0)));
}
static void r_print(void *c, const char *line) { (void)c; R.prints++; strcpy_s(R.print, sizeof R.print, line); }

static const sh_modpub_ops RAWMAP_OPS = {
    .on_main = r_on_main, .row_state = r_row_state, .rescan = r_rescan, .activate = r_activate,
    .can_ask = r_can_ask, .ask = r_ask, .poll = r_poll, .release = r_release,
    .worker_run = r_worker_run, .fetch_for = r_fetch, .resume = r_resume, .print = r_print
};

static void notify_toast(const char *title, const char *text)
{ (void)title; R.toasts++; strcpy_s(R.toast, sizeof R.toast, text); }
static void notify_print(const char *line) { R.prints++; strcpy_s(R.print, sizeof R.print, line); }

static void mods_begin(void)
{
    sh_modpub_test_reset();
    memset(&R, 0, sizeof R);
    sh_modpub_test_set_ops(&RAWMAP_OPS);
    sh_modmanifest_reset();
    sh_rawmap_set_notify(notify_toast, notify_print);
    sh_rawmap_set_branch_tag(0);                /* no IsBranchMap answer in this test */
    g_deser_orig = fixture_deser;
}

static void mods_end(void)
{
    g_deser_orig = NULL;
    sh_rawmap_set_branch_tag(1);
    sh_rawmap_set_notify(NULL, NULL);
    sh_modpub_test_reset();
    sh_modpub_test_set_ops(NULL);
    clean_state();
}

static void ticks(int n) { for (int i = 0; i < n; i++) sh_modpublished_poll(); }

/* Wait for the transport thread and let the main tick take its result. */
static void transport_settle(void)
{
    for (int i = 0; i < 5000 && InterlockedCompareExchange(&g_rt.state, 0, 0) == RT_RUNNING; i++) Sleep(1);
    sh_rawmap_poll_main();
}

/* A load of a ZIP: the import off the main thread, then the load again. */
static int prepare_zip(char *why, int cap)
{
    int rc = HOC(why, cap, sh_rawmap_prepare_reload(HO_P(0)));
    if (rc || !strstr(why, "it opens when that is done")) return rc;
    transport_settle();
    return HOC(why, cap, sh_rawmap_prepare_reload(HO_P(0)));
}

static void a_rawmap_without_its_mods_never_reaches_the_engine(void)
{
    char staged[MAX_PATH], why[256];
    unsigned long swaps;
    printf("\n-- a rawmap whose missing mod names no unit and places nothing is held, then opens without it\n");
    mods_begin();
    CHECK(write_file("rawmap_mods_missing.json", MOD_MAP, staged, sizeof staged));
    CHECK(sh_rawmap_swap_set_source(staged));
    swaps = sh_rawmap_swap_count();
    g_parses = 0;
    CHECK(HO(why, sh_rawmap_prepare_reload(HO_P(0))) == 0);
    CHECK(strstr(why, "rawmap_mods_missing.json needs 1 mod(s) you do not have") != NULL);
    CHECK(g_prepared == NULL && !g_in_reload && g_parses == 0 && sh_rawmap_swap_count() == swaps);
    CHECK(sh_modpub_test_state() == 1 && R.fetches == 0 && R.asks == 0);   /* held; the next tick lets it go on */
    ticks(4);
    /* No guard stops a map from loading: it opens without the mod, saying so once. */
    CHECK(!sh_modpublished_holding() && R.fetches == 0);
    CHECK(!strcmp(R.print, "This map is playing without test.alpha, which is not on this computer."));
    CHECK(R.asks == 1 && !strcmp(R.ask, R.print));
    DeleteFileA(staged);
    mods_end();
}

static void a_fault_in_the_mod_check_refuses_the_rawmap(void)
{
    char staged[MAX_PATH], why[256];
    unsigned long swaps;
    printf("\n-- a fault while checking a rawmap's mods refuses it: the engine never gets it\n");
    mods_begin();
    R.fault = 8;   /* an address no process maps */
    CHECK(write_file("rawmap_mods_fault.json", MOD_MAP, staged, sizeof staged));
    CHECK(sh_rawmap_swap_set_source(staged));
    swaps = sh_rawmap_swap_count();
    g_parses = 0;
    CHECK(HO(why, sh_rawmap_prepare_reload(HO_P(0))) == 0);
    CHECK(!strcmp(why, "rawmap_mods_fault.json was not opened: Snapmap+ could not check this map, so it was not "
                       "opened. Restart DOOM and open it again."));
    CHECK(g_prepared == NULL && !g_in_reload && g_parses == 0 && sh_rawmap_swap_count() == swaps);
    CHECK(!sh_modpublished_holding());
    R.fault = 0;
    DeleteFileA(staged);
    mods_end();
}

static void a_rawmap_whose_mods_the_store_has_is_offered_then_opens(void)
{
    char staged[MAX_PATH], why[256];
    printf("\n-- a rawmap with pinned rows: the content downloads with no question, then it opens\n");
    mods_begin();
    CHECK(write_file("rawmap_mods_offer.json", PIN_MAP, staged, sizeof staged));
    CHECK(sh_rawmap_swap_set_source(staged));
    CHECK(HO(why, sh_rawmap_prepare_reload(HO_P(0))) == 0);
    CHECK(strstr(why, "checking whether it can download them") != NULL);
    ticks(6);
    CHECK(R.asks == 0);
    CHECK(R.fetches == 1 && R.installed && R.resumes == 1 && R.resume_hook == SH_MODPUB_RAWMAP_LOAD);
    /* No editor in this test, so nothing opens and the note says how to load it again. */
    CHECK(!strcmp(R.resume_note, "The mods are installed. Open a map in the editor, then load "
                                 "rawmap_mods_offer.json again from File > Load Rawmap."));

    printf("-- with the mods installed the reload keeps the bytes it checked for the parse\n");
    CHECK(HO(why, sh_rawmap_prepare_reload(HO_P(0))) == 1 && g_prepared && g_in_reload);
    {
        char again[MAX_PATH];
        unsigned long swaps = sh_rawmap_swap_count();
        /* The file changes between the check and the parse: the checked bytes are parsed. */
        CHECK(write_file("rawmap_mods_offer.json", ENGINE_MAP, again, sizeof again));
        g_parses = 0;
        CHECK(sh_deser_detour("{\"~type\":\"idSnapMap\",\"name\":\"BORROWED\"}", (void *)1) == 1);
        CHECK(g_parses == 1 && strstr(g_parsed, "RAWMAP_MARK") != NULL && strstr(g_parsed, "snapmap-plus") == NULL);
        CHECK(sh_rawmap_swap_count() == swaps + 1 && g_prepared != NULL);
        sh_rawmap_reload_done(0, 0);
        CHECK(!g_in_reload && g_prepared == NULL);
    }
    DeleteFileA(staged);
    mods_end();
}

/* A held rawmap ZIP is imported once: the resume parses the bytes the hold
 * checked; a later load of the same file imports it again. */
static void a_held_zip_is_imported_once(void)
{
    char staged[MAX_PATH], why[256];
    printf("\n-- a rawmap ZIP held for its mods is imported once; the resumed load reuses that import\n");
    mods_begin();
    CHECK(write_file("rawmap_held_once.zip", "PK", staged, sizeof staged));
    CHECK(sh_rawmap_swap_set_source(staged));
    g_mod_stub_import_text = PIN_MAP;
    g_mod_stub_import_calls = 0;
    CHECK(HO(why, sh_rawmap_prepare_reload(HO_P(0))) == 0);
    CHECK(strstr(why, "Importing rawmap_held_once.zip and its mods; it opens when that is done.") != NULL);
    CHECK(sh_rawmap_transport_busy());
    transport_settle();
    CHECK(!sh_rawmap_transport_busy());
    CHECK(HO(why, sh_rawmap_prepare_reload(HO_P(0))) == 0);
    CHECK(strstr(why, "checking whether it can download them") != NULL);
    CHECK(g_mod_stub_import_calls == 1);
    ticks(6);
    CHECK(R.fetches == 1 && R.installed && R.resumes == 1);
    CHECK(g_mod_stub_import_calls == 1);   /* the resume itself reads nothing */
    /* The reopened load: the hold's bytes, not a second import. */
    CHECK(HO(why, sh_rawmap_prepare_reload(HO_P(0))) == 1 && g_prepared && strstr(g_prepared, "RAWMAP_MARK"));
    CHECK(g_mod_stub_import_calls == 1);
    sh_rawmap_reload_done(0, 0);
    /* The next load of the file is a new load: imported again. */
    CHECK(prepare_zip(why, (int)sizeof why) == 1 && g_mod_stub_import_calls == 2);
    sh_rawmap_reload_done(0, 0);

    printf("-- a hold that never resumed: the next load imports the file again\n");
    R.installed = 0;
    R.fetch_fails = 1;   /* the download is stopped: the hold is dropped, nothing resumes */
    R.fetches = R.resumes = 0;
    sh_modpub_test_reset();
    sh_modpub_test_set_ops(&RAWMAP_OPS);
    CHECK(prepare_zip(why, (int)sizeof why) == 0 && g_mod_stub_import_calls == 3);
    ticks(4);
    CHECK(R.resumes == 0);
    CHECK(prepare_zip(why, (int)sizeof why) == 0 && g_mod_stub_import_calls == 4);
    ticks(4);
    g_mod_stub_import_text = NULL;
    sh_rawmap_swap_set_source(NULL);
    mods_end();
}

static void a_resumed_load_is_never_held_again(void)
{
    char staged[MAX_PATH], why[256];
    printf("\n-- a resumed rawmap load that still misses its mods opens with what is here, never held again\n");
    mods_begin();
    CHECK(write_file("rawmap_resumed_once.json", PIN_MAP, staged, sizeof staged));
    CHECK(sh_rawmap_swap_set_source(staged));
    CHECK(HO(why, sh_rawmap_prepare_reload(HO_P(0))) == 0);
    CHECK(strstr(why, "checking whether it can download them") != NULL);
    ticks(6);
    CHECK(R.fetches == 1 && R.resumes == 1);
    /* The mod is still not served when the resumed load reads (a pinned row's units that could not be had). */
    R.installed = 0;
    CHECK(HO(why, sh_rawmap_prepare_reload(HO_P(0))) == 1 && g_prepared && R.fetches == 1);
    sh_rawmap_reload_done(0, 0);
    /* A new load of the file is a new hold. */
    CHECK(HO(why, sh_rawmap_prepare_reload(HO_P(0))) == 0);
    ticks(4);
    sh_rawmap_swap_set_source(NULL);
    mods_end();
}

static void a_rawmap_whose_mods_are_installed_loads(void)
{
    char staged[MAX_PATH];
    printf("\n-- a rawmap whose mods are installed opens\n");
    mods_begin();
    R.installed = 1;
    CHECK(write_file("rawmap_mods_ok.json", MOD_MAP, staged, sizeof staged));
    CHECK(sh_rawmap_swap_set_source(staged));
    g_parses = 0;
    CHECK(open_through_reload(ENGINE_MAP) == 1);
    CHECK(g_parses == 1 && strstr(g_parsed, "RAWMAP_MARK") != NULL);
    CHECK(!sh_modpublished_holding() && R.prints == 0 && R.asks == 0);
    DeleteFileA(staged);
    mods_end();
}

/* A rawmap opened over a map that pins a build takes the rawmap's
 * own rows, never the borrowed map's, and once its first save gave it its
 * own saved-map id the next Save writes that map instead of asking again. */
static char g_fake_edit_id[64];
static int fake_edit_id(char *out, size_t cap)
{
    if (!g_fake_edit_id[0]) return 0;
    strcpy_s(out, cap, g_fake_edit_id);
    return 1;
}

static void a_rawmap_open_takes_its_own_rows_and_then_its_own_id(void)
{
    static const char plain[] = "{\"~type\":\"idSnapMap\",\"entities\":[]}";
    unsigned char str[IDSTR_SIZE] = {0};
    char staged[MAX_PATH], name[MAX_PATH];
    sh_modmanifest_list cur;
    printf("\n-- a rawmap opened over a map with rows takes its own rows; after its first save Save writes it\n");
    mods_begin();
    R.installed = 1;
    sh_rawmap_set_edit_id_reader(fake_edit_id);
    /* The editor has a map open whose row pins a build. */
    CHECK(sh_deser_detour(MOD_MAP, (void *)1) == 1);
    CHECK(sh_modmanifest_current(&cur) == 1 && !cur.rows[0].build[0]);
    sh_modmanifest_list_free(&cur);
    /* A rawmap without rows opened over it: none of the borrowed map's rows stays. */
    CHECK(write_file("rawmap_own_rows.json", plain, staged, sizeof staged));
    CHECK(sh_rawmap_swap_set_source(staged));
    CHECK(open_through_reload(MOD_MAP) == 1 && !strcmp(g_parsed, plain));
    CHECK(sh_modmanifest_current(&cur) == 0);
    sh_modmanifest_list_free(&cur);
    CHECK(HO(name, sh_rawmap_open_unsaved(HO_P(0))) && !strcmp(name, "rawmap_own_rows.json"));
    /* While the edit holds the borrowed id, Save asks for a name. */
    sh_rawmap_set_branch_tag(1);
    strcpy_s(g_fake_edit_id, sizeof g_fake_edit_id, "BORROWED00000000000A");
    CHECK(sh_isbranch_detour(NULL) == 1 && sh_isbranch_detour(NULL) == 1);
    /* The first save names it: the edit holds its own id, and the second Save writes that map. */
    g_ser_orig = fixture_serialize;
    CHECK(sh_ser_detour((void *)1, str, 1) == 1);
    CHECK(!sh_rawmap_open_unsaved(NULL));
    strcpy_s(g_fake_edit_id, sizeof g_fake_edit_id, "OWNID000000000000000B");
    CHECK(sh_isbranch_detour(NULL) == 0 && sh_isbranch_detour(NULL) == 0);
    /* An edit whose id cannot be read keeps the safe answer. */
    sh_rawmap_set_branch_tag(0);
    DeleteFileA(staged);
    /* A rawmap with a row opened over a map: exactly its rows, and a fresh borrow. */
    CHECK(write_file("rawmap_own_rows2.json", MOD_MAP, staged, sizeof staged));
    CHECK(sh_rawmap_swap_set_source(staged));
    CHECK(open_through_reload(plain) == 1 && strstr(g_parsed, "RAWMAP_MARK") != NULL);
    CHECK(sh_modmanifest_current(&cur) == 1 && !cur.rows[0].build[0]);
    sh_modmanifest_list_free(&cur);
    sh_rawmap_set_branch_tag(1);
    g_fake_edit_id[0] = 0;
    CHECK(sh_isbranch_detour(NULL) == 1);
    strcpy_s(g_fake_edit_id, sizeof g_fake_edit_id, "BORROWED00000000000C");
    CHECK(sh_isbranch_detour(NULL) == 1);
    /* A browser load of another map: the engine's map, itself. */
    CHECK(sh_deser_detour(plain, (void *)1) == 1);
    CHECK(!sh_rawmap_open_unsaved(NULL) && sh_isbranch_detour(NULL) == 0);
    sh_rawmap_set_edit_id_reader(NULL);
    g_fake_edit_id[0] = 0;
    g_ser_orig = NULL;
    DeleteFileA(staged);
    mods_end();
}

static void a_refused_zip_tells_the_player_why(void)
{
    char staged[MAX_PATH], why[1280], cause[HO_TEXT], want[sizeof cause + 64];
    size_t n;
    printf("\n-- a ZIP the importer refuses: the player hears the importer's reason, whole, and nothing loads\n");
    mods_begin();
    CHECK(temp_path("shared-map.zip", staged, sizeof staged));
    CHECK(sh_rawmap_swap_set_source(staged));
    /* A reason longer than 320 bytes, ending in its next step. */
    strcpy_s(cause, sizeof cause, "test.alpha 1.0.0, a mod this map carries, does not install on this computer (");
    for (n = strlen(cause); n < 600; n++) cause[n] = 'x';
    cause[n] = 0;
    strcat_s(cause, sizeof cause, "); nothing was installed. Ask whoever shared it for a new export saved with this release");
    strcpy_s(g_mod_stub_import_cause, sizeof g_mod_stub_import_cause, cause);
    _snprintf_s(want, sizeof want, _TRUNCATE, "shared-map.zip was not opened: %s.", cause);
    CHECK(HO(why, sh_rawmap_prepare_reload(HO_P(0))) == 0);
    CHECK(!strcmp(why, "Importing shared-map.zip and its mods; it opens when that is done."));
    CHECK(g_prepared == NULL && !g_in_reload);
    sh_rawmap_poll_main();   /* the import note */
    transport_settle();      /* the refusal, whole */
    CHECK(R.prints == 2 && !strcmp(R.print, want) && strstr(R.print, "backend log") == NULL);
    CHECK(R.toasts == 1 && !strcmp(R.toast, want));   /* progress leaves the toast slot for the outcome */
    CHECK(g_prepared == NULL && !g_in_reload);

    printf("-- a .json that is missing: Windows' reason, worded\n");
    CHECK(temp_path("no-such-map.json", staged, sizeof staged));
    DeleteFileA(staged);
    CHECK(sh_rawmap_swap_set_source(staged));
    CHECK(HO(why, sh_rawmap_prepare_reload(HO_P(0))) == 0);
    CHECK(!strncmp(why, "no-such-map.json was not opened: ", 33) && strstr(why, "is missing") && strstr(why, "try again"));
    strcpy_s(g_mod_stub_import_cause, sizeof g_mod_stub_import_cause, "the rawmap export is not linked into this test");
    sh_rawmap_swap_set_source(NULL);
    mods_end();
}

static void a_save_with_mods_writes_the_zip_beside_the_json(void)
{
    char target[MAX_PATH], zip[MAX_PATH], status[4096];
    sh_rawmap_save_report last;
    sh_rawmap_status_fn status_fn = NULL;
    printf("\n-- a save of a map that uses mods writes <name>.zip beside the .json and says to share it\n");
    mods_begin();

    CHECK(HOS(zip, sh_rawmap_companion_zip_path("C:\\maps\\rawmap.json")) && !strcmp(zip, "C:\\maps\\rawmap.zip"));
    CHECK(HOS(zip, sh_rawmap_companion_zip_path("C:\\maps\\Arena.JSON")) && !strcmp(zip, "C:\\maps\\Arena.zip"));
    CHECK(HOS(zip, sh_rawmap_companion_zip_path("C:\\maps\\notes.txt")) && !strcmp(zip, "C:\\maps\\notes.txt.zip"));
    CHECK(!HOS(zip, sh_rawmap_companion_zip_path("C:\\maps\\shared.zip")) && !zip[0]);
    CHECK(!HOS(zip, sh_rawmap_companion_zip_path("")));

    CHECK(temp_path("rawmap_share.json", target, sizeof target));
    CHECK(sh_rawmap_set_save_target(target));
    g_mod_stub_export_calls = 0;
    g_mod_stub_export_result = 4321;
    CHECK(sh_rawmap_test_write(MOD_MAP, sizeof MOD_MAP - 1) == sizeof MOD_MAP - 1);
    CHECK(R.toasts == 0);                       /* never from inside the save itself */
    transport_settle();                         /* the export ran off the main thread */
    CHECK(g_mod_stub_export_calls == 1 && HOS(zip, sh_rawmap_companion_zip_path(target)) &&
          !_stricmp(g_mod_stub_export_path, zip));
    sh_rawmap_last_save(&last);
    CHECK(!_stricmp(last.json, target) && !_stricmp(last.zip, zip) && last.zip_bytes == 4321 && last.mods == 1);
    CHECK(R.toasts == 1 && R.prints == 1 &&
          !strcmp(R.toast, "This map uses 1 mod; share rawmap_share.zip, the .json alone will not load for others.") &&
          !strcmp(R.print, R.toast));
    sh_rawmap_poll_main();
    CHECK(R.toasts == 1);                       /* once */

    sh_rawmap_get_slots(&status_fn, NULL, NULL);
    CHECK(status_fn && HOIFS(status, status_fn(NULL)));
    CHECK(strstr(status, "\"lastZip\":\"") && strstr(status, "rawmap_share.zip\"") &&
          strstr(status, "\"lastZipBytes\":4321") && strstr(status, "\"lastMods\":1") &&
          strstr(status, "\"mapMods\":") && status[strlen(status) - 1] == '}');

    printf("-- an export that cannot be written says so, and the .json is still written\n");
    g_mod_stub_export_result = 0;
    CHECK(sh_rawmap_test_write(MOD_MAP, sizeof MOD_MAP - 1) == sizeof MOD_MAP - 1);
    transport_settle();
    CHECK(!strcmp(R.toast, "This map uses 1 mod, but rawmap_share.zip could not be written (the rawmap export is not "
                           "linked into this test). The .json alone will not load for others."));
    sh_rawmap_last_save(&last);
    CHECK(last.zip && last.zip_bytes == 0 && strstr(last.zip_error, "not linked") != NULL);

    printf("-- a map without mods writes only the .json, and says nothing\n");
    g_mod_stub_export_calls = 0;
    R.toasts = 0;
    CHECK(sh_rawmap_test_write(BODY, sizeof BODY - 1) == sizeof BODY - 1);
    sh_rawmap_poll_main();
    sh_rawmap_last_save(&last);
    CHECK(g_mod_stub_export_calls == 0 && R.toasts == 0 && !last.zip && last.mods == 0 && last.json);

    DeleteFileA(target);

    printf("-- every path is UTF-8 to the export: a non-ASCII folder saves and imports\n");
    {
        char dir[1024], json[1024], why[512];
        wchar_t *wdir;
        CHECK(temp_path("caf\xc3\xa9 \xe2\x80\x94 maps", dir, sizeof dir));
        CHECK((wdir = sh_rawmap_path_wide(dir)) != NULL);
        CreateDirectoryW(wdir, NULL);
        _snprintf_s(json, sizeof json, _TRUNCATE, "%s\\arena.json", dir);
        CHECK(sh_rawmap_set_save_target(json));
        g_mod_stub_export_calls = 0;
        g_mod_stub_export_result = 99;
        CHECK(sh_rawmap_test_write(MOD_MAP, sizeof MOD_MAP - 1) == sizeof MOD_MAP - 1);
        transport_settle();
        sh_rawmap_last_save(&last);
        CHECK(g_mod_stub_export_calls == 1 && last.zip_bytes == 99);   /* the stand-in found the folder by its UTF-8 name */
        _snprintf_s(zip, sizeof zip, _TRUNCATE, "%s\\arena.zip", dir);
        CHECK(!strcmp(g_mod_stub_export_path, zip));
        {
            wchar_t *wz = sh_rawmap_path_wide(zip);
            HANDLE h;
            CHECK(wz != NULL);
            h = CreateFileW(wz, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
            CHECK(h != INVALID_HANDLE_VALUE);
            if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
            g_mod_stub_import_text = ENGINE_MAP;
            CHECK(sh_rawmap_swap_set_source(zip));
            CHECK(prepare_zip(why, (int)sizeof why) == 1 && g_prepared && strstr(g_prepared, "ENGINE_MARK"));
            sh_rawmap_reload_done(0, 0);
            g_mod_stub_import_text = NULL;
            sh_rawmap_swap_set_source(NULL);
            DeleteFileW(wz);
            free(wz);
        }
        _snprintf_s(json, sizeof json, _TRUNCATE, "%s\\arena.json", dir);
        {
            wchar_t *wj = sh_rawmap_path_wide(json);
            if (wj) DeleteFileW(wj);
            free(wj);
        }
        RemoveDirectoryW(wdir);
        free(wdir);
        g_mod_stub_export_result = 0;
    }
    mods_end();
}

/* A rawmap in a folder 3,000 characters deep whose folder names are not ASCII: the save makes the
 * folders and writes the map, the export beside it gets the whole .zip path, the map opens from
 * there, and its .zip imports and opens. Every path is whole in the report and the status. */
static void a_long_unicode_path_saves_exports_loads_and_imports(void)
{
    /* A Cyrillic, Latin and CJK folder name in UTF-8: outside every ANSI code page. */
    static const char folder[] = "\xD0\x9A\xD0\xB0\xD1\x80\xD1\x82\xD1\x8B-\xC3\xBC-\xE5\x9C\xB0\xE5\x9B\xB3";
    wchar_t temp[MAX_PATH + 1];
    char *base, *deep = NULL, *json = NULL, *zip = NULL, *next, why[1280], *status;
    wchar_t *w;
    sh_rawmap_save_report last;
    sh_rawmap_status_fn status_fn = NULL;
    size_t depth = 0;
    int length, units;
    printf("\n-- a rawmap 3,000 characters deep under non-ASCII folders saves, exports, loads and imports\n");
    mods_begin();
    CHECK(GetTempPathW(MAX_PATH + 1, temp) != 0);
    base = sh_rawmap_path_utf8(temp);
    CHECK(base != NULL);
    if (!base) { mods_end(); return; }
    deep = sh_textf("%snl2-%lu", base, GetCurrentProcessId());
    free(base);
    for (;;) {
        units = MultiByteToWideChar(CP_UTF8, 0, deep, -1, NULL, 0);
        if (units > 2990) break;
        next = sh_textf("%s\\%s-%02u", deep, folder, (unsigned)depth++);
        free(deep);
        deep = next;
    }
    json = sh_textf("%s\\map.json", deep);
    zip = sh_textf("%s\\map.zip", deep);
    units = MultiByteToWideChar(CP_UTF8, 0, json, -1, NULL, 0) - 1;
    printf("   %d UTF-16 units, %u bytes of UTF-8, %u folders\n", units, (unsigned)strlen(json), (unsigned)depth);
    CHECK(units >= 3000 && strlen(json) > 3000);

    /* Save: the folders do not exist yet; the save makes them and writes the map whole. */
    CHECK(sh_rawmap_set_save_target(json));
    g_mod_stub_export_calls = 0;
    g_mod_stub_export_result = 77;
    CHECK(sh_rawmap_test_write(MOD_MAP, sizeof MOD_MAP - 1) == sizeof MOD_MAP - 1);
    w = sh_rawmap_path_wide(json);
    CHECK(w && !wcsncmp(w, L"\\\\?\\", 4) && GetFileAttributesW(w) != INVALID_FILE_ATTRIBUTES);
    free(w);

    /* Export: the .zip beside it, its path whole to the exporter and in the report. */
    transport_settle();
    CHECK(g_mod_stub_export_calls == 1 && g_mod_stub_export_path && !strcmp(g_mod_stub_export_path, zip));
    sh_rawmap_last_save(&last);
    CHECK(last.json && !strcmp(last.json, json) && last.zip && !strcmp(last.zip, zip) && last.zip_bytes == 77);
    sh_rawmap_save_report_free(&last);
    sh_rawmap_get_slots(&status_fn, NULL, NULL);
    status = status_fn ? status_fn(NULL) : NULL;
    CHECK(status != NULL);
    if (status) {
        char *escaped = json_escape(zip);
        length = (int)strlen(status);
        CHECK(escaped && length > 6000 && strstr(status, escaped) != NULL);
        free(escaped);
    }
    sh_iface_text_free(status);

    /* Load: a map without mods written to the same deep file opens from there. */
    CHECK(sh_rawmap_test_write(ENGINE_MAP, sizeof ENGINE_MAP - 1) == sizeof ENGINE_MAP - 1);
    CHECK(sh_rawmap_validate_source(json, NULL) == 1 && sh_rawmap_looks_like_rawmap(json) == 1);
    CHECK(sh_rawmap_swap_set_source(json));
    CHECK(HO(why, sh_rawmap_prepare_reload(HO_P(0))) == 1 && g_prepared && strstr(g_prepared, "ENGINE_MARK") &&
          g_prepared_path && !strcmp(g_prepared_path, json));
    sh_rawmap_reload_done(0, 0);

    /* Import: the .zip at the same depth imports and opens. */
    w = sh_rawmap_path_wide(zip);
    if (w) {
        HANDLE h = CreateFileW(w, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        CHECK(h != INVALID_HANDLE_VALUE);
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
    g_mod_stub_import_text = ENGINE_MAP;
    CHECK(sh_rawmap_swap_set_source(zip));
    CHECK(prepare_zip(why, (int)sizeof why) == 1 && g_prepared && strstr(g_prepared, "ENGINE_MARK"));
    sh_rawmap_reload_done(0, 0);
    g_mod_stub_import_text = NULL;
    g_mod_stub_export_result = 0;
    if (w) DeleteFileW(w);
    free(w);

    /* Remove the file and every folder the save made, deepest first. */
    w = sh_rawmap_path_wide(json);
    if (w) DeleteFileW(w);
    free(w);
    while (depth--) {
        char *cut = strrchr(deep, '\\');
        w = sh_rawmap_path_wide(deep);
        if (w) RemoveDirectoryW(w);
        free(w);
        if (cut) *cut = '\0';
    }
    w = sh_rawmap_path_wide(deep);
    if (w) RemoveDirectoryW(w);
    free(w);
    free(deep);
    free(json);
    free(zip);
    mods_end();
}

/* A load path is a file to open through the reload, never a replacement for another parse: a published read, a
 * lobby map or a My Maps map loads as itself. */
static void a_load_path_never_replaces_another_parse(const char *archive)
{
    static const char engine[] = "{\"~type\":\"idSnapMap\",\"entities\":[],\"name\":\"ENGINE_MARK\"}";
    sh_rawmap_configure_fn configure = NULL;
    char message[192];
    unsigned long swaps;
    printf("\n-- a load path never replaces another parse, and Load at the menu is refused at once\n");
    clean_state();
    sh_rawmap_set_branch_tag(0);
    g_deser_orig = fixture_deser;
    CHECK(sh_rawmap_swap_set_source(archive));
    swaps = sh_rawmap_swap_count();
    g_parses = 0;
    CHECK(sh_deser_detour(engine, (void *)1) == 1);
    CHECK(g_parses == 1 && !strcmp(g_parsed, engine) && sh_rawmap_swap_count() == swaps);
    /* Load Rawmap with no live editor is refused at once, the load path unchanged. */
    sh_rawmap_swap_set_source(NULL);
    sh_rawmap_get_slots(NULL, &configure, NULL);
    CHECK(!HOIF(message, configure(NULL, archive, NULL, 2, HO_P(0))));
    CHECK(strstr(message, "no editor") != NULL);
    {
        char load[MAX_PATH], dflt[MAX_PATH];
        HOS(load, sh_rawmap_load_path());
        HOS(dflt, sh_rawmap_default_path());
        CHECK(!_stricmp(load, dflt));
    }
    CHECK(!HO(message, sh_rawmap_open_now(archive, HO_P(0))));
    /* Inside a reload whose checked text is gone the borrowed map is never parsed. */
    InterlockedExchange(&g_in_reload, 1);
    g_parses = 0;
    CHECK(sh_deser_detour(engine, (void *)1) == 0 && g_parses == 0);
    InterlockedExchange(&g_in_reload, 0);
    g_deser_orig = NULL;
    sh_rawmap_set_branch_tag(1);
    clean_state();
}

/* A path outside the ANSI code page is read, validated and written: paths are UTF-8
 * with the wide file calls. */
static void a_unicode_path_is_read_and_written(void)
{
    /* "rawmap-" + U+00E9 + U+4E16 + ".json" in UTF-8 */
    static const char name[] = "rawmap-\xC3\xA9\xE4\xB8\x96.json";
    char dir[MAX_PATH], path[MAX_PATH], why[256], out[64] = {0};
    wchar_t *wpath;
    unsigned long long wrote;
    size_t len = 0;
    char *text;
    printf("\n-- a non-ASCII path reads and writes\n");
    clean_state();
    CHECK(GetTempPathA((DWORD)sizeof dir, dir) != 0);
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s%s", dir, name);
    CHECK(sh_rawmap_set_save_target(path) == 1);
    wrote = sh_rawmap_test_write(BODY, sizeof BODY - 1);
    CHECK(wrote == sizeof BODY - 1);
    CHECK((wpath = sh_rawmap_path_wide(path)) != NULL);
    CHECK(wpath && GetFileAttributesW(wpath) != INVALID_FILE_ATTRIBUTES);
    CHECK(HO(why, sh_rawmap_validate_source(path, HO_P(0))) == 1 && !why[0]);
    CHECK(sh_rawmap_swap_set_source(path));
    {
        int importing = 0;
        text = HOT(char *, why, read_source_file_why(&len, HO_P(0), &importing));
    }
    CHECK(text != NULL && len == sizeof BODY - 1);
    if (text) { memcpy(out, text, len < sizeof out - 1 ? len : sizeof out - 1); HeapFree(GetProcessHeap(), 0, text); }
    CHECK(!strcmp(out, BODY));
    if (wpath) DeleteFileW(wpath);
    free(wpath);
    clean_state();
}

static int vanilla_put(const char *file, const char *body)
{
    wchar_t *wide = sh_mb_wpath(file);
    FILE *f = wide ? _wfopen(wide, L"wb") : NULL;
    free(wide);
    if (!f) return 0;
    int ok = fwrite(body, 1, strlen(body), f) == strlen(body);
    return fclose(f) == 0 && ok;
}

static int rawmap_matches(const char *path, const char *body)
{
    size_t n = 0;
    unsigned char *data = sh_mb_read_file(path, 4096, &n);
    int ok = data && n == strlen(body) && !memcmp(data, body, n);
    free(data);
    return ok;
}

/* Run in the child with an isolated -snapmap-plus-bench profile. */
static void default_files(const char *root)
{
    const char *empty[] = {"{\"entities\":[]}", " { \"entities\" : [ ] } \n",
        "{\"~type\":\"idSnapMap\",\"entities\":[]}", "{\"instances\":[],\"entities\":[]}"};
    const char *map = "{\"entities\":[],\"snapmap-plus\":{}}";
    char *path = sh_rawmap_default_path(), *load = sh_rawmap_load_path(), *save = sh_rawmap_save_path();
    char *expected = sh_textf("%s\\rawmaps\\rawmap.json", root);
    char *json = sh_textf("%s\\rawmap.json", root), *zip = sh_textf("%s\\rawmap.zip", root);
    char *archive = sh_textf("%s\\rawmaps\\rawmap.zip", root);
    char *prev = sh_textf("%s\\rawmaps\\rawmap (previous).json", root);
    char *prevZip = sh_textf("%s\\rawmaps\\rawmap (previous).zip", root);
    CHECK(!strcmp(path, expected) && !strcmp(load, expected) && !strcmp(save, expected));
    CHECK(sh_rawmap_dest_path_is_usable(path, NULL) && sh_rawmap_dest_writable_now(path, NULL));
    CHECK(write_file_atomic("test", 4, path, NULL) == 4 && rawmap_matches(path, "test"));
    CHECK(DeleteFileA(path));
    {
        char *nested = sh_textf("%s\\rawmaps\\sub", root);
        char *target = sh_textf("%s\\direct.zip", nested);
        CHECK(sh_rawmap_set_save_target(target));
        g_mod_stub_export_calls = 0;
        g_mod_stub_export_result = 123;
        CHECK(sh_rawmap_test_write(BODY, sizeof BODY - 1) == sizeof BODY - 1);
        transport_settle();
        CHECK(g_mod_stub_export_calls == 1 && path_attributes(nested) != INVALID_FILE_ATTRIBUTES);
        CHECK(sh_rawmap_set_save_target(NULL));
        free(target);
        free(nested);
    }
    for (size_t i = 0; i < ARRAYSIZE(empty); ++i) {
        CHECK(vanilla_put(json, empty[i]));
        CHECK(sh_rawmap_migrate_default() && !file_exists(json) && !file_exists(path));
    }
    CHECK(vanilla_put(json, map) && sh_rawmap_migrate_default());
    CHECK(!file_exists(json) && rawmap_matches(path, map));
    CHECK(vanilla_put(json, map) && vanilla_put(zip, "PK-one"));
    CHECK(sh_rawmap_migrate_default() && !file_exists(json) && !file_exists(zip));
    CHECK(rawmap_matches(path, map) && rawmap_matches(archive, "PK-one"));
    CHECK(vanilla_put(json, map) && vanilla_put(zip, "PK-one"));
    CHECK(sh_rawmap_migrate_default() && !file_exists(json) && !file_exists(zip) && !file_exists(prev));
    CHECK(vanilla_put(json, map) && sh_rawmap_migrate_default());
    CHECK(!file_exists(json) && !file_exists(prev) && rawmap_matches(archive, "PK-one"));
    CHECK(vanilla_put(json, empty[0]) && vanilla_put(zip, "PK-two"));
    CHECK(sh_rawmap_migrate_default() && rawmap_matches(prev, empty[0]) && rawmap_matches(prevZip, "PK-two"));
    CHECK(rawmap_matches(path, map) && rawmap_matches(archive, "PK-one"));
    CHECK(vanilla_put(json, map) && vanilla_put(zip, "PK-three"));
    CHECK(sh_rawmap_migrate_default() && !file_exists(json) && !file_exists(zip));
    char *third = sh_textf("%s\\rawmaps\\rawmap (previous 2).zip", root);
    CHECK(rawmap_matches(third, "PK-three") && rawmap_matches(prevZip, "PK-two"));
    CHECK(sh_rawmap_migrate_default());
    free(third);
    free(path); free(load); free(save); free(expected);
    free(json); free(zip); free(archive); free(prev); free(prevZip);
}

static int boot_waits;
static void count_boot_wait(const char *text, size_t len)
{
    CHECK(text && len == strlen(text) && strstr(text, "legacy"));
    ++boot_waits;
}

static int vanilla_trial(const char *root)
{
    static const char id[] = "001122334455667788AB", account[] = "123";
    static const char old[] = "{\"~type\":\"idSnapMap\",\"snapmap-plus\":{\"format\":1,"
                               "\"mods\":[{\"id\":\"tiny\",\"version\":\"1.0\",\"bundle\":\"legacy\"}]}}\n";
    static const char clean[] = "{/* saved map */\"~type\":\"idSnapMap\"}\n";
    static const char *dirs[] = {"rawmaps\\Updated saves", "rawmaps\\Updated saves\\.local",
        "rawmaps\\Updated saves\\.local\\123", "rawmaps\\Updated saves\\.local\\123\\001122334455667788ab",
        "base", "base\\savegame.user", "base\\savegame.user\\123"};
    char h[65], result[65], file[2048], record[2048], json[512];
    unsigned char native[48] = {0}, sender[2] = {0};
    if (_stricmp(root, sh_mb_user_root()) || !CreateDirectoryA(root, NULL)) return 1;
    default_files(root);
    for (size_t i = 0; i < ARRAYSIZE(dirs); i++) {
        _snprintf_s(file, sizeof file, _TRUNCATE, "%s\\%s", root, dirs[i]);
        if (!CreateDirectoryA(file, NULL)) return 1;
    }
    bind_save_session(root, 123);
    sh_mb_sha256_hex(old, sizeof old - 1, h);
    sh_mb_sha256_hex(clean, sizeof clean - 1, result);
    _snprintf_s(file, sizeof file, _TRUNCATE, "%s\\rawmaps\\Updated saves\\Empty map.json", root);
    _snprintf_s(record, sizeof record, _TRUNCATE, "%s\\rawmaps\\Updated saves\\.local\\123\\001122334455667788ab\\%s.json", root, h);
    _snprintf_s(json, sizeof json, _TRUNCATE, "{\"source\":\"%s\",\"sha256\":\"%s\",\"format\":1,\"map\":\"Empty map.json\"}", h, result);
    CHECK(vanilla_put(record, json) && vanilla_put(file, clean));
    g_deser_orig = fixture_deser;
    *(int *)(native + 8) = (int)sizeof old - 1;
    *(const char **)(native + 16) = old;
    local_read_return = sender;
    local_parse_return = sender + 1;
    sh_rawmap_set_boot_wait(count_boot_wait);
    sh_rawmap_local_read(sender, id, native, 0);
    CHECK(boot_waits == 1);
    CHECK(rawmap_parse_from(old, (void *)1, sender + 1) && !strcmp(g_parsed, clean));
    CHECK(!g_open_is_rawmap && !g_open_unsaved);
    CHECK(!rawmap_parse_from(old, (void *)1, sender + 1)); /* consumed */
    sh_rawmap_local_read(sender + 1, id, native, 0);
    CHECK(!rawmap_parse_from(old, (void *)1, sender + 1)); /* cloud read */
    sh_rawmap_local_read(sender, id, native, 4);
    CHECK(!rawmap_parse_from(old, (void *)1, sender + 1)); /* native read failed */
    CHECK(boot_waits == 1); /* neither a cloud read nor a failed read needs the boot index */
    sh_rawmap_set_boot_wait(NULL);
    sh_rawmap_local_read(sender, id, native, 0);
    CHECK(!rawmap_parse_from(old, (void *)1, sender));     /* unrelated parse */
    sh_rawmap_local_read(sender, id, native, 0);
    CHECK(!take_local_read(sender + 1, old, SH_MODPUB_PARSE_PUBLISHED_ONLINE));
    sh_rawmap_local_read(sender, "001122334455667788FF", native, 0);
    CHECK(!rawmap_parse_from(old, (void *)1, sender + 1));
    bind_save_session(root, 456);
    sh_rawmap_local_read(sender, id, native, 0);
    CHECK(!rawmap_parse_from(old, (void *)1, sender + 1));
    bind_save_session(root, 123);
    *(int *)(native + 8) -= 1; /* trailing newline belongs to the source digest */
    sh_rawmap_local_read(sender, id, native, 0);
    CHECK(!rawmap_parse_from(old, (void *)1, sender + 1));
    CHECK(vanilla_put(file, "{}\n"));
    CHECK(!sh_local_map_copy(root, account, id, old, sizeof old - 1, NULL));
    CHECK(vanilla_put(record, "{"));
    CHECK(!sh_local_map_copy(root, account, id, old, sizeof old - 1, NULL));
    static const struct { const char *src, *dst; int wanted; } cases[] = {
#define PREVIOUS ",\"snapmap-plus\":{\"format\":1,\"mods\":[{\"id\":\"tiny\",\"bundle\":\"old\"}]}"
        {"{\"~ty\\u0070e\":\"idSnap\\u004dap\"" PREVIOUS "}",
         "{/* local */\"~ty\\u0070e\":\"idSnap\\u004dap\"}", 1},
        {"{\"version\":1,\"instances\":[],\"entities\":[],\"instanceEntities\":{}" PREVIOUS "}",
         "{\"version\":1,\"instances\":[],\"entities\":[],\"instanceEntities\":{}}", 1},
        {"{\"version\":1,\"instances\":[],\"entities\":[]" PREVIOUS "}", "{\"version\":1,\"instances\":[],\"entities\":[]}", 0},
        {"{\"~type\":\"idSnapMap\",\"entities\":[{\"name\":\"Stock\"}]}", "{\"~type\":\"idSnapMap\",\"entities\":[]}", 0},
        {"{\"~type\":\"idSnapMap\",\"snapmap-plus\":{\"format\":3,\"mods\":[]}}", "{\"~type\":\"idSnapMap\"}", 0},
        {old, "{\"~type\":\"idSnapEntityPrefab\"}", 0}, {old, "{\"~type\":\"idSnapMap\",\"snapmap-plus\":{}}", 0},
        {old, "{\"~type\":\"idSnapMap\",\"~type\":\"idSnapMap\"}", 0}, {old, "{\"~type\":\"idSnapMap\"}/*", 0},
        {old, "{\"~type\":\"idSnapMap\",\"entities\":[{\"name\":\"foreign\"}]}", 0},
        {"{\"~type\":\"idSnapMap\",\"version\":12" PREVIOUS "}", "{\"~type\":\"idSnapMap\",\"version\":1/*gap*/2}", 0},
        {"{\"~type\":\"idSnapMap\",\"entities\":[{\"uniqueId\":4}]" PREVIOUS "}",
         "{\"~type\":\"idSnapMap\",\"entities\":[{\"uniqueId\":9}]}", 0},
        {"{\"~type\":\"idSnapMap\",\"entities\":[{\"uniqueId\":4,\"customIcon\":{\"value\":\"mods/older/icon\"}}]" PREVIOUS "}",
         "{\"~type\":\"idSnapMap\",\"entities\":[{\"uniqueId\":4,\"customIcon\":{\"value\":null}}]}", 1},
        {"{\"~type\":\"idSnapMap\",\"instances\":[{\"moduleName\":\"room/a\",\"origin\":1}]" PREVIOUS "}",
         "{\"~type\":\"idSnapMap\",\"instances\":[{\"moduleName\":\"room/a\",\"origin\":2}]}", 0},
        {"{\"~type\":\"idSnapMap\",\"variables\":{\"string\":[{\"info\":{\"name\":\"smp.render.v1\",\"~type\":\"snapVarInfo_t\"},\"initialValue\":\"4;0\"}]}}",
         "{\"~type\":\"idSnapMap\",\"variables\":{\"string\":[]},\"snapmap-plus\":{\"format\":3,\"settings\":{\"render\":\"4;0\"}}}", 1},
        {"{\"~type\":\"idSnapMap\",\"instances\":[{\"moduleName\":\"maps/modules/mods/old_id/room\",\"origin\":1}]" PREVIOUS "}",
         "{\"~type\":\"idSnapMap\",\"instances\":[{\"moduleName\":\"maps/modules/mods/a1234567/room\",\"origin\":1}],\"snapmap-plus\":{\"format\":3,\"mods\":[{\"mod\":\"a1234567\",\"local\":true,\"roots\":[\"map\"],\"size\":0}]}}", 1},
        {"{\"~type\":\"idSnapMap\",\"instances\":[{\"moduleName\":\"room/a\",\"origin\":1}]" PREVIOUS "}",
         "{\"~type\":\"idSnapMap\",\"instances\":[{\"moduleName\":\"room/b\",\"origin\":1}],\"snapmap-plus\":{\"format\":3,\"mods\":[{\"mod\":\"a1234567\",\"local\":true,\"roots\":[\"map\"],\"size\":0}]}}", 0},
        {old, "{\"~type\":\"idSnapMap\",\"snapmap-plus\":{\"format\":1,\"mods\":[]}}", 0},
        {old, "{\"~type\":\"idSnapMap\",\"snapmap-plus\":{\"format\":3,\"mods\":[{\"id\":\"tiny\",\"bundle\":\"old\"}]}}", 0},
        {"{\"~type\":\"idSnapMap\",\"entities\":[{\"name\":\"Stock\"}]}",
         "{\"~type\":\"idSnapMap\",\"entities\":[{\"name\":\"Stock\"}],\"snapmap-plus\":{\"format\":3,\"mods\":[]}}", 0},
#undef PREVIOUS
    };
    for (size_t i = 0; i < ARRAYSIZE(cases); i++) {
        size_t length = strlen(cases[i].src), actual = 0;
        sh_mb_sha256_hex(cases[i].src, length, h);
        sh_mb_sha256_hex(cases[i].dst, strlen(cases[i].dst), result);
        _snprintf_s(record, sizeof record, _TRUNCATE, "%s\\rawmaps\\Updated saves\\.local\\123\\001122334455667788ab\\%s.json", root, h);
        _snprintf_s(json, sizeof json, _TRUNCATE, "{\"format\":1,\"source\":\"%s\",\"sha256\":\"%s\",\"map\":\"Empty map.json\"}", h, result);
        CHECK(vanilla_put(file, cases[i].dst) && vanilla_put(record, json));
        char *out = sh_local_map_copy(root, account, id, cases[i].src, length, &actual);
        CHECK(cases[i].wanted ? out && actual == strlen(cases[i].dst) && !memcmp(out, cases[i].dst, actual) : !out && actual == 0);
        free(out);
    }
    printf("Local vanilla maps: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}

static int synthetic_main(void)
{
    char archive[MAX_PATH];

    printf("rawmap_paths_test\n");
    {
        char dir[MAX_PATH], leaf[64], exe[MAX_PATH], quoted[MAX_PATH + 3];
        _snprintf_s(leaf, sizeof leaf, _TRUNCATE, "rawmap-vanilla-%lu", GetCurrentProcessId());
        CHECK(temp_path(leaf, dir, sizeof dir) && GetModuleFileNameA(NULL, exe, sizeof exe));
        _snprintf_s(quoted, sizeof quoted, _TRUNCATE, "\"%s\"", dir);
        CHECK(_spawnl(_P_WAIT, exe, exe, "--local-map-test", "-snapmap-plus-bench", quoted, NULL) == 0);
    }
    if (!make_json("rawmap_test_archive.json", archive, sizeof archive)) {
        fprintf(stderr, "could not create the temp fixture\n");
        return 1;
    }

    a_chosen_file_stays_chosen();
    a_failed_write_keeps_its_destination();
    opening_a_rawmap_never_aims_saves_at_it(archive);
    choosing_the_opened_rawmap_works(archive);
    a_different_map_drops_the_target();
    a_bare_word_is_refused();
    picking_the_usual_file_holds_nothing();
    picking_the_usual_file_releases_a_chosen_one();
    looks_like_rawmap_tells_them_apart();
    refused_menu_save_changes_nothing();
    missing_overwrite_protection_refuses_opening(archive);
    a_load_path_never_replaces_another_parse(archive);
    a_unicode_path_is_read_and_written();
    an_existing_scratch_file_survives();
    a_live_export_writes_once();
    a_live_export_is_pretty_when_asked();
    snapshots_visit_without_save_effects();
    large_sources_use_native_lengths();
    earlier_shape_maps_are_refused();
    a_staged_rawmap_in_an_earlier_shape_is_refused();
    a_reload_into_the_same_map_object_is_a_new_map();
    saves_carry_no_package_payload();
    a_rawmap_open_is_unsaved_until_its_first_save();
    a_fault_in_the_mod_check_refuses_the_rawmap();
    a_rawmap_without_its_mods_never_reaches_the_engine();
    a_rawmap_whose_mods_the_store_has_is_offered_then_opens();
    a_held_zip_is_imported_once();
    a_resumed_load_is_never_held_again();
    a_rawmap_whose_mods_are_installed_loads();
    a_rawmap_open_takes_its_own_rows_and_then_its_own_id();
    a_save_with_mods_writes_the_zip_beside_the_json();
    a_long_unicode_path_saves_exports_loads_and_imports();
    a_refused_zip_tells_the_player_why();

    DeleteFileA(archive);
    printf("\n%s -- %d checks, %d failed\n", g_failed ? "FAILED" : "ok", g_checks, g_failed);
    return g_failed ? 1 : 0;
}

/* The rawmap bind checks the DLL runs, on the shipped executable: the IsBranchMap signature (its pattern plus its check
 * that the callee names "map:branch", src/sdk/sigs/backend/engine.json) and the live-serialize bind, which decodes the idStr constructor and
 * destructor from the two CALLs in SnapMapAddBranchTag (decode_rel32_call at ADDTAG_CALL_IDSTR_CTOR/_DTOR). */
static void check_image(const char *path)
{
    const sh_build_identity *identity;
    uint8_t *base = image_open(path, &identity);
    sig_result *results;
    size_t n, cap = sig_db_count();
    if (!base) return;
    results = (sig_result *)calloc(cap, sizeof *results);
    if (!results) { g_image_fail = 1; free(base); return; }
    n = sig_resolve_all(base, results, cap);
    {
        const uint8_t *local = image_site(base, results, n, "LocalMapReadCall", identity->vulkan);
        const uint8_t *read = image_site(base, results, n, "ReadLocalSavedMapText", identity->vulkan);
        const uint8_t *parse = image_site(base, results, n, "DeserializeFromJson", identity->vulkan);
        const uint8_t *cloud = image_site(base, results, n, "CloudSaveSlotReadCall", identity->vulkan);
        IMG_CHECK(sh_rawmap_bind_local_reads(local, read, parse));
        IMG_CHECK(local_read_return == local + 5 && local_parse_return == local + 24);
        IMG_CHECK(!sh_rawmap_bind_local_reads(cloud, read, parse));
        IMG_CHECK(!sh_rawmap_bind_local_reads(local, read, cloud));
    }
    {
        uint32_t size = ((IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew))->OptionalHeader.SizeOfImage;
        const uint8_t *is_branch = image_site(base, results, n, "IsBranchMap", identity->vulkan);
        const uint8_t *to_json = image_site(base, results, n, "EditorMapToJson", identity->vulkan);
        const uint8_t *tag = image_site(base, results, n, "SnapMapAddBranchTag", identity->vulkan);
        const uint8_t *ctor = image_site(base, results, n, "IdStrCtor", identity->vulkan);
        const uint8_t *dtor = image_site(base, results, n, "IdStrDtor", identity->vulkan);
        printf("  IsBranchMap found at rva 0x%X\n", is_branch ? (unsigned)(is_branch - base) : 0u);
        IMG_CHECK(is_branch != NULL && is_branch > base && is_branch < base + size);
        if (to_json && tag && ctor && dtor) {
            IMG_CHECK(sh_rawmap_set_live_serialize((void *)to_json, (void *)tag) == 1);
            printf("  idStr ctor rva 0x%X, dtor rva 0x%X (live serialize %s)\n",
                   g_idstr_ctor ? (unsigned)((const uint8_t *)g_idstr_ctor - base) : 0u,
                   g_idstr_dtor ? (unsigned)((const uint8_t *)g_idstr_dtor - base) : 0u,
                   sh_rawmap_live_serialize_ready() ? "ready" : "unavailable");
            IMG_CHECK((const uint8_t *)g_idstr_ctor == ctor);
            IMG_CHECK((const uint8_t *)g_idstr_dtor == dtor);
        }
    }
    free(results);
    (void)sh_host_test_bind_image(NULL, NULL);
    free(base);
}

#define main rawmap_tests
IMAGE_TEST_MAIN("rawmap_paths_test", check_image, synthetic_main)
#undef main

int main(int argc, char **argv)
{
    if (argc == 4 && !strcmp(argv[1], "--local-map-test") && !strcmp(argv[2], "-snapmap-plus-bench"))
        return vanilla_trial(argv[3]);
    if (argc > 1 && !strcmp(argv[1], "--vanilla-copy")) {
        if (argc != 7) return 2;
        size_t n, m = 0, want = 0;
        char *source = (char *)sh_mb_read_file(argv[5], INT_MAX, &n);
        if (!source) return 2;
        char *got = sh_local_map_copy(argv[2], argv[3], argv[4], source, n, &m);
        int absent = !strcmp(argv[6], "-");
        char *expected = absent ? NULL : (char *)sh_mb_read_file(argv[6], INT_MAX, &want);
        int ok = absent ? !got : got && expected && m == want && !memcmp(got, expected, m);
        printf("Local vanilla copy: %s (%zu source bytes, %zu result bytes)\n", ok ? "pass" : "fail", n, m);
        free(source); free(got); free(expected);
        return !ok;
    }
    return rawmap_tests(argc, argv);
}
