/* modsound_test.c -- tests for mod sound banks (modsound.c) and the builder's bank and sound-decl rules
 * (modbundle.c): file-name resolution, the Wwise open replacement, bank submission, stock banks on demand,
 * and, with build 13954591 executables as arguments, the engine signatures. Run via run-tests.ps1. */
#include "heap_out.h"
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <shlobj.h>
#include "modsound.h"
#include "modsound_view.h"
#include "modbankinfo.h"
#include "modbundle.h"
#include "signatures.h"
#include "host_image.h"

/* The record layer (modbundle.c) logs through the backend log. */
void backend_log(const char *message) { (void)message; }

/* A temporary file of this process, %TEMP%\sh_modsound_test_<pid>_<what>.bnk. Some tests delete a file and write it
 * again; a name from GetTempFileNameA could be handed to another modsound_test running at the same time (another
 * checkout's suite) in between, and the two would then write, read and delete each other's file. */
static int temp_path(const char *what, char path[MAX_PATH])
{
    char tmp[MAX_PATH];
    if (!GetTempPathA(sizeof tmp, tmp)) return 0;
    return _snprintf_s(path, MAX_PATH, _TRUNCATE, "%ssh_modsound_test_%lu_%s.bnk", tmp, GetCurrentProcessId(), what) > 0;
}

static int g_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

static void view_callback(uint32_t id, const void *p, int32_t result, int32_t pool, void *cookie)
{
    CHECK(id == 123 && p && result == 1 && pool == -1 && cookie == &g_fail);
}

static int view_queue(void *self, const sh_sound_request *q)
{
    CHECK(self && q->op <= 1 && q->source == 2 && q->length == 73 && q->id == 123 && q->pool == -1);
    q->callback(q->id, q->bytes, 1, q->pool, q->cookie);
    return 1;
}

static void test_view(void)
{
    char path[MAX_PATH];
    unsigned char bank[57] = {0};
    sh_sound_view view;
    FILE *f;
    void *vt[] = {NULL,NULL,NULL,view_queue}, **manager = vt;
    memcpy(bank, "BKHD", 4); bank[4] = 20; bank[8] = 113; bank[12] = 123;
    memcpy(bank + 28, "DATA", 4); bank[32] = 4;
    memcpy(bank + 36, "wave", 4);
    memcpy(bank + 40, "HIRC", 4); bank[44] = 9; bank[48] = 1; bank[52] = 4;
    /* Complete HIRC object with a single event id. */
    {
        unsigned char all[61];
        memcpy(all, bank, sizeof bank); all[44] = 13; all[53] = 4;
        all[57] = 89; all[58] = all[59] = all[60] = 0;
        CHECK(temp_path("view", path));
        CHECK(!fopen_s(&f,path,"wb"));
        if (!f) return;
        CHECK(fwrite(all, 1, sizeof all, f) == sizeof all); fclose(f);
        CHECK(sh_sound_bank_has_event(path, sizeof all, 89) && !sh_sound_bank_has_event(path, sizeof all, 80));
        CHECK(sh_sound_view_open(path, sizeof all, &view));
        if (view.bytes) {
            unsigned char *bytes = view.bytes;
            CHECK(view.size == 73 && view.padded && !memcmp(bytes + 48, "wave", 4) &&
                  (((uintptr_t)bytes + 48) & 15) == 0 && bytes[4] == 32);
            CHECK(sh_sound_view_queue(&manager, &view, 0, view_callback, &g_fail) == 1);
            CHECK(DeleteFileA(path));
            CHECK(sh_sound_view_queue(&manager, &view, 1, view_callback, &g_fail) == 1);
            sh_sound_view_close(&view);
        }
        all[44] = 31;
        CHECK(!fopen_s(&f, path, "wb"));
        if (f) { fwrite(all, 1, sizeof all, f); fclose(f); }
        CHECK(!sh_sound_view_open(path, sizeof all, &view));
    }
    DeleteFileA(path);
}

static void test_names(void)
{
    char leaf[SH_MODSOUND_LEAF_MAX];
    CHECK(sh_modsound_leaf("sound/soundbanks/pc/p6probe_sfx.bnk", leaf, sizeof leaf) && !strcmp(leaf, "p6probe_sfx.bnk"));
    CHECK(sh_modsound_leaf("Sound\\SoundBanks\\PC\\P6probe_SFX.BNK", leaf, sizeof leaf) && !strcmp(leaf, "p6probe_sfx.bnk"));
    CHECK(!sh_modsound_leaf("sound/soundbanks/pc/english(us)/p6probe_vo.bnk", leaf, sizeof leaf));
    CHECK(!sh_modsound_leaf("sound/soundbanks/pc/.bnk", leaf, sizeof leaf));
    CHECK(!sh_modsound_leaf("sound/soundbanks/pc/p6probe_sfx.pck", leaf, sizeof leaf));
    CHECK(!sh_modsound_leaf("generated/decls/sound/mods/p6probe/p6probe_far.decl", leaf, sizeof leaf));
    CHECK(!sh_modsound_leaf("sound/soundbanks/pc/p6probe_sfx.bnk", leaf, 8));
    {
        /* The longest stem the builder admits, as the index serves it (<stem>.<16 hex>.bnk): the leaf fits whole. */
        char req[400], want[300];
        size_t k;
        strcpy_s(want, sizeof want, "");
        for (k = 0; k < SH_MB_BANK_STEM_MAX; k++) want[k] = (char)('a' + (char)(k % 26));
        want[SH_MB_BANK_STEM_MAX] = 0;
        strcat_s(want, sizeof want, ".0123456789abcdef.bnk");
        _snprintf_s(req, sizeof req, _TRUNCATE, "sound/soundbanks/pc/%s", want);
        CHECK(strlen(want) == 255);
        CHECK(sh_modsound_leaf(req, leaf, sizeof leaf) && !strcmp(leaf, want));
    }

    CHECK(sh_modsound_name_matches(L"p6probe_sfx.bnk", "p6probe_sfx.bnk"));
    CHECK(sh_modsound_name_matches(L"P6Probe_SFX.bnk", "p6probe_sfx.bnk"));
    CHECK(!sh_modsound_name_matches(L"p6probe_sfx.bnk2", "p6probe_sfx.bnk"));
    CHECK(!sh_modsound_name_matches(L"p6probe_sfx", "p6probe_sfx.bnk"));
    CHECK(!sh_modsound_name_matches(L"English(US)\\p6probe_sfx.bnk", "p6probe_sfx.bnk"));
    CHECK(!sh_modsound_name_matches(L"p6probe_sf\x00e9.bnk", "p6probe_sfx.bnk"));
    CHECK(!sh_modsound_name_matches(NULL, "p6probe_sfx.bnk"));
}

static void test_decode(void)
{
    /* The Vulkan body, relocated into a buffer: displacements are relative. */
    uint8_t c[40] = { 0x48, 0x83, 0xEC, 0x28, 0x48, 0x8D, 0x0D, 0x00, 0x01, 0x00, 0x00, 0xE8, 0, 0, 0, 0,
                      0x48, 0x8B, 0x0D, 0x34, 0x02, 0x00, 0x00, 0x48, 0x8B, 0x01, 0x48, 0x83, 0xC4, 0x28,
                      0x48, 0xFF, 0x60, 0x30 };
    uintptr_t ss = 0, slot = 0;
    /* LEA target = c+11+0x100; MOV target = c+23+0x234 = the LEA target + 0x140. */
    CHECK(sh_modsound_decode_cmd(c, &ss, &slot));
    CHECK(ss == (uintptr_t)c + 11 + 0x100 && slot == ss + 0x140);
    c[19] = 0x35;   /* the slot is not soundSystem+0x140 */
    CHECK(!sh_modsound_decode_cmd(c, &ss, &slot));
    c[19] = 0x34;
    c[33] = 0x28;   /* JMP [RAX+0x28]: another vtable slot */
    CHECK(!sh_modsound_decode_cmd(c, &ss, &slot));
    CHECK(!sh_modsound_decode_cmd(NULL, &ss, &slot));
}

static void test_table(void)
{
    sh_modsound_table t;
    wchar_t w[] = L"p6probe_sfx.bnk";
    int i;
    memset(&t, 0, sizeof t);
    CHECK(sh_modsound_table_add(&t, "sound/soundbanks/pc/p6probe_sfx.bnk", "C:\\m\\a.bnk", 82080, "p6probe", 0) == 1);
    CHECK(sh_modsound_table_add(&t, "generated/decls/sound/mods/p6probe/x.decl", "C:\\m\\x.decl", 10, "p6probe", 0) == 0);
    CHECK(sh_modsound_table_add(&t, "sound/soundbanks/pc/P6PROBE_SFX.bnk", "C:\\m\\b.bnk", 1, "other", 0) == -1);
    CHECK(sh_modsound_table_add(&t, "sound/soundbanks/pc/stocky_x.bnk", NULL, 1, "stocky", 1) == -1);
    CHECK(t.count == 1 && t.skipped == 2);
    CHECK(sh_modsound_lookup(&t, w, 0) == &t.banks[0]);
    CHECK(sh_modsound_lookup(&t, w, 1) == NULL);   /* write opens are never answered */
    CHECK(sh_modsound_lookup(&t, L"doom_ui.bnk", 0) == NULL);
    /* The table grows: the mods in use carry as many banks as they have. */
    for (i = 1; i < 1000; i++) {
        char r[64];
        _snprintf_s(r, sizeof r, _TRUNCATE, "sound/soundbanks/pc/p6probe_%d.bnk", i);
        CHECK(sh_modsound_table_add(&t, r, "C:\\m\\n.bnk", 1, "p6probe", 0) == 1);
    }
    CHECK(t.count == 1000 && t.skipped == 2 && !strcmp(t.banks[999].leaf, "p6probe_999.bnk"));
    CHECK(sh_modsound_lookup(&t, w, 0) == &t.banks[0]);
    sh_modsound_table_free(&t);
    CHECK(t.count == 0);
}

static int n_orig_open, n_orig_lb, n_submit;
static char last_submit[128];
static void *last_submit_hw;
static int submit_result = 1;
static int heap_depth, heap_refuse, lb_depth, submit_depth;
static int fake_enter(void) { if (heap_refuse) return 0; heap_depth++; return 1; }
static void fake_leave(void) { heap_depth--; }

static int32_t fake_open(void *self, const wchar_t *name, int32_t mode, const void *flags, uint8_t *sync,
                         sh_modsound_file_desc *desc)
{
    (void)self; (void)name; (void)mode; (void)flags; (void)sync; (void)desc;
    n_orig_open++;
    return 0x42;   /* AK_FileNotFound */
}
static void fake_loadbanks(void *hw) { (void)hw; n_orig_lb++; lb_depth = heap_depth; }
static int fake_submit(void *hw, const char *name)
{
    n_submit++;
    submit_depth = heap_depth;
    last_submit_hw = hw;
    strcpy_s(last_submit, sizeof last_submit, name);
    return submit_result;
}

static int g_log_lines;
static char g_log_last[512];
static void log_sink(const char *line)
{
    g_log_lines++;
    strncpy_s(g_log_last, sizeof g_log_last, line, _TRUNCATE);
}

static char g_restart_seen[160];
static void restart_seen(void *context, const char *bank, const char *owner)
{
    (void)context;
    _snprintf_s(g_restart_seen, sizeof g_restart_seen, _TRUNCATE, "%s from %s", bank, owner);
}

static void test_routes(void)

{
    char tmp[MAX_PATH], path[MAX_PATH];
    uint8_t bytes[300], back[300], sync = 0;
    uint8_t resolver[0x640];
    uint8_t hardware[0x20];
    sh_modsound_table t;
    sh_modsound_file_desc d;
    DWORD got = 0;
    FILE *f;
    int i;
    for (i = 0; i < (int)sizeof bytes; i++) bytes[i] = (uint8_t)(i * 7);
    GetTempPathA(sizeof tmp, tmp);
    _snprintf_s(path, sizeof path, _TRUNCATE, "%ssh_modsound_test_%lu.bnk", tmp, GetCurrentProcessId());
    f = fopen(path, "wb");
    fwrite(bytes, 1, sizeof bytes, f);
    fclose(f);
    memset(resolver, 0, sizeof resolver);
    *(uint32_t *)(resolver + SH_MODSOUND_DEVICE_OFF) = 0x1234;
    memset(hardware, 0, sizeof hardware);

    memset(&t, 0, sizeof t);
    CHECK(sh_modsound_table_add(&t, "sound/soundbanks/pc/p6probe_sfx.bnk", path, sizeof bytes, "p6probe", 0) == 1);
    sh_modsound_test_bind(fake_open, fake_loadbanks, fake_submit, hardware, &t);
    sh_modsound_test_heap(fake_enter, fake_leave);

    /* The bank's name: the bundle file, as the default hook would open it. */
    memset(&d, 0xCC, sizeof d);
    CHECK(sh_modsound_test_open(resolver, L"P6PROBE_SFX.bnk", 0, NULL, &sync, &d) == 1);
    CHECK(n_orig_open == 0 && sync == 1);
    CHECK(d.file_size == sizeof bytes && d.sector == 0 && d.custom_param_size == 0 && d.custom_param == NULL &&
          d.device_id == 0x1234 && d.reserved == 0 && d.handle && d.handle != INVALID_HANDLE_VALUE);
    if (d.handle && d.handle != INVALID_HANDLE_VALUE) {
        CHECK(ReadFile((HANDLE)d.handle, back, sizeof back, &got, NULL) && got == sizeof back && !memcmp(back, bytes, sizeof back));
        CHECK(CloseHandle((HANDLE)d.handle));
    }
    /* Other names, a write open and a missing descriptor go to the engine. */
    CHECK(sh_modsound_test_open(resolver, L"doom_ui.bnk", 0, NULL, &sync, &d) == 0x42 && n_orig_open == 1);
    CHECK(sh_modsound_test_open(resolver, L"p6probe_sfx.bnk", 1, NULL, &sync, &d) == 0x42 && n_orig_open == 2);
    CHECK(sh_modsound_test_open(resolver, L"p6probe_sfx.bnk", 0, NULL, &sync, NULL) == 0x42 && n_orig_open == 3);

    /* A pass before Wwise is up submits nothing. */
    CHECK(sh_modsound_test_pass() == 0 && n_submit == 0);
    hardware[8] = 2;   /* Init's "Wwise initialised" bit */
    CHECK(sh_modsound_test_pass() == 1 && n_submit == 1 && !strcmp(last_submit, "p6probe_sfx.bnk") &&
          last_submit_hw == hardware);
    /* Once per sound-system lifetime. */
    CHECK(sh_modsound_test_pass() == 0 && n_submit == 1);
    CHECK(submit_depth == 1 && heap_depth == 0);
    /* s_loadBanks / s_restart: the engine's LoadBanks inside process heap 0
     * (the stream packages it loads must outlive the open map), then every
     * bank again, each submit in its own scope. */
    sh_modsound_test_loadbanks(hardware);
    CHECK(n_orig_lb == 1 && n_submit == 2);
    CHECK(lb_depth == 1 && submit_depth == 1 && heap_depth == 0);
    /* A scope that cannot be entered still runs the engine's LoadBanks
     * (s_restart must rebuild Wwise) but submits nothing outside heap 0. */
    heap_refuse = 1;
    sh_modsound_test_loadbanks(hardware);
    CHECK(n_orig_lb == 2 && lb_depth == 0 && n_submit == 2 && heap_depth == 0);
    heap_refuse = 0;
    CHECK(sh_modsound_test_pass() == 1 && n_submit == 3);
    CHECK(sh_modsound_test_pass() == 0 && n_submit == 3);
    /* A refused submit is not retried in the same lifetime. */
    submit_result = 2;
    sh_modsound_test_loadbanks(hardware);
    CHECK(n_orig_lb == 3 && n_submit == 4 && sh_modsound_test_pass() == 0);
    submit_result = 1;

    /* A rebuilt table keeps what was already submitted under the same name; a new bank is submitted at the
     * next pass. */
    CHECK(sh_modsound_table_add(&t, "sound/soundbanks/pc/p6probe_more.bnk", path, sizeof bytes, "p6probe", 0) == 1);
    sh_modsound_test_bind(fake_open, fake_loadbanks, fake_submit, hardware, &t);
    CHECK(sh_modsound_test_pass() == 1 && n_submit == 5 && !strcmp(last_submit, "p6probe_more.bnk"));

    /* A submitted bank whose file changed keeps the bytes Wwise loaded first: the Mods tab says a
     * restart brings in the new ones, once per bank, naming the mod serving them. */
    CHECK(sh_modsound_restart_banks(NULL, NULL) == 0);
    CHECK(!strcmp(t.banks[0].leaf, "p6probe_sfx.bnk"));
    t.banks[0].size = sizeof bytes + 7;
    sh_modsound_test_bind(fake_open, fake_loadbanks, fake_submit, hardware, &t);
    g_restart_seen[0] = 0;
    CHECK(sh_modsound_restart_banks(restart_seen, NULL) == 1 && !strcmp(g_restart_seen, "p6probe_sfx.bnk from p6probe"));
    t.banks[0].size = sizeof bytes;
    sh_modsound_test_bind(fake_open, fake_loadbanks, fake_submit, hardware, &t);
    CHECK(sh_modsound_restart_banks(NULL, NULL) == 1);
    CHECK(sh_modsound_test_pass() == 0 && n_submit == 5);   /* nothing is given to Wwise again */

    /* The file no longer has the indexed size, so the engine answers. */
    f = fopen(path, "ab");
    fputc(0, f);
    fclose(f);
    CHECK(sh_modsound_test_open(resolver, L"p6probe_sfx.bnk", 0, NULL, &sync, &d) == 0x42 && n_orig_open == 4);

    /* A map pass rebuilds the table in the open map's context. The same banks
     * change nothing; a map that serves another build of a loaded bank is told
     * plainly that the new bytes need a restart, and nothing is submitted again. */
    {
        char path2[MAX_PATH];
        sh_modsound_table u;
        int before = n_submit;
        _snprintf_s(path2, sizeof path2, _TRUNCATE, "%ssh_modsound_test_%lu_b.bnk", tmp, GetCurrentProcessId());
        f = fopen(path2, "wb");
        fwrite(bytes, 1, sizeof bytes, f);
        fclose(f);
        g_log_lines = 0;
        g_log_last[0] = 0;
        sh_modsound_test_log(log_sink);
        sh_modsound_test_bind(fake_open, fake_loadbanks, fake_submit, hardware, &t);
        CHECK(g_log_lines == 0 && sh_modsound_test_pass() == 0 && n_submit == before);
        memset(&u, 0, sizeof u);
        CHECK(sh_modsound_table_add(&u, "sound/soundbanks/pc/p6probe_sfx.bnk", path2, sizeof bytes, "p6probe", 0) == 1);
        CHECK(sh_modsound_table_add(&u, "sound/soundbanks/pc/p6probe_more.bnk", path, sizeof bytes + 1, "p6probe", 0) == 1);
        /* An audio open may be using the previous publication while the
         * main thread changes scope. Only its reader owns it after swap. */
        sh_modsound_table *pinned = sh_modsound_test_acquire();
        CHECK(pinned && pinned->references == 2);
        sh_modsound_test_bind(fake_open, fake_loadbanks, fake_submit, hardware, &u);
        CHECK(pinned && pinned->references == 1);
        CHECK(sh_modsound_lookup(pinned, L"p6probe_sfx.bnk", 0) != NULL);
        sh_modsound_test_release(pinned);
        CHECK(strstr(g_log_last, "Restart DOOM to hear the new p6probe_") != NULL);
        CHECK(sh_modsound_test_pass() == 0 && n_submit == before);
        sh_modsound_test_log(NULL);
        sh_modsound_table_free(&u);
        DeleteFileA(path2);
    }
    sh_modsound_table_free(&t);
    DeleteFileA(path);
}

/* The shape of the installed soundbanksinfo.xml (13954591), cut down. */
static const char XML[] =
    "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<SoundBanksInfo Platform=\"Windows\">\n\t<StreamedFiles>\n"
    "\t\t<File Id=\"1\" Language=\"SFX\">\n\t\t\t<ShortName>x.wav</ShortName>\n\t\t\t<Path>SFX\\x.wem</Path>\n\t\t</File>\n"
    "\t</StreamedFiles>\n\t<SoundBanks>\n"
    "\t\t<SoundBank Id=\"332520835\" Language=\"SFX\">\n\t\t\t<ShortName>doom_weapon_mp</ShortName>\n"
    "\t\t\t<Path>doom_weapon_mp.bnk</Path>\n\t\t\t<IncludedEvents>\n"
    "\t\t\t\t<Event Id=\"10\" Name=\"Play_wpn_sp_shotgun_shelldrops\" DurationType=\"OneShot\"/>\n"
    "\t\t\t\t<Event Id=\"11\" Name=\"Play_wpn_mp_plasma_flyby_lp\" MaxAttenuation=\"1600.000000\"/>\n"
    "\t\t\t</IncludedEvents>\n\t\t</SoundBank>\n"
    "\t\t<SoundBank Id=\"835849565\" Language=\"SFX\">\n\t\t\t<ShortName>doom_weapon_sp</ShortName>\n"
    "\t\t\t<Path>doom_weapon_sp.bnk</Path>\n\t\t\t<IncludedEvents>\n"
    "\t\t\t\t<Event Id=\"10\" Name=\"Play_wpn_sp_shotgun_shelldrops\" DurationType=\"OneShot\"/>\n"
    "\t\t\t\t<Event Id=\"961946992\" Name=\"Play_wpn_sp_plasma_flyBy_LP\" DurationType=\"Infinite\"/>\n"
    "\t\t\t\t<Event Id=\"14\" Name=\"Play_gauss_charge_mechanism\" DurationType=\"OneShot\"/>\n"
    "\t\t\t</IncludedEvents>\n\t\t</SoundBank>\n"
    "\t\t<SoundBank Id=\"2191464771\" Language=\"SFX\">\n\t\t\t<ShortName>doom_initial</ShortName>\n"
    "\t\t\t<Path>doom_initial.bnk</Path>\n\t\t\t<IncludedEvents>\n"
    "\t\t\t\t<Event Id=\"12\" Name=\"play_sfx_spidermastermind_plasmaball_impact\"/>\n"
    "\t\t\t\t<Event Id=\"14\" Name=\"Play_gauss_charge_mechanism\"/>\n"
    "\t\t\t\t<Event Id=\"10\" Name=\"Play_wpn_sp_shotgun_shelldrops\"/>\n"
    "\t\t\t</IncludedEvents>\n\t\t</SoundBank>\n"
    "\t\t<SoundBank Id=\"836159848\" Language=\"English(US)\">\n\t\t\t<ShortName>doom_vo_sp</ShortName>\n"
    "\t\t\t<Path>English(US)\\doom_vo_sp.bnk</Path>\n\t\t\t<IncludedEvents>\n"
    "\t\t\t\t<Event Id=\"13\" Name=\"play_vo_line\"/>\n\t\t\t</IncludedEvents>\n\t\t</SoundBank>\n"
    "\t\t<SoundBank Id=\"836159848\" Language=\"French(France)\">\n\t\t\t<ShortName>doom_vo_sp</ShortName>\n"
    "\t\t\t<Path>French(France)\\doom_vo_sp.bnk</Path>\n\t\t\t<IncludedEvents>\n"
    "\t\t\t\t<Event Id=\"13\" Name=\"play_vo_line\"/>\n\t\t\t</IncludedEvents>\n\t\t</SoundBank>\n"
    "\t</SoundBanks>\n</SoundBanksInfo>\n";

#define H_SPIDER "aa00000000000000000000000000000000000000000000000000000000000001"
#define H_OTHER  "bb00000000000000000000000000000000000000000000000000000000000002"
#define H_SERVED "cc00000000000000000000000000000000000000000000000000000000000003"

static void test_bankinfo(void)
{
    char event[SH_MBI_EVENT_MAX], bank[SH_MBI_LEAF_MAX];
    uint32_t id = 0;
    sh_mbi_stats st;
    sh_mbi_reset();
    CHECK(sh_mbi_snapmap_loads("Init.bnk") && sh_mbi_snapmap_loads("doom_initial.bnk") && sh_mbi_snapmap_loads("doom_mp.bnk"));
    CHECK(sh_mbi_snapmap_loads("doom_snapmaps.bnk"));
    CHECK(!sh_mbi_snapmap_loads("doom_weapon_sp.bnk") && !sh_mbi_snapmap_loads("DOOM_WEAPON_SP.BNK"));
    CHECK(!sh_mbi_snapmap_loads("English(US)\\doom_vo_sp.bnk") && !sh_mbi_snapmap_loads("x_initial.bnk"));

    /* Not an index: unavailable, with a cause. */
    CHECK(sh_mbi_load_text("<SoundBanksInfo/>", 17) == 0 && !sh_mbi_ready());
    CHECK(sh_mbi_decl_needs("play_wpn_sp_plasma_flyby_lp", NULL, 0, NULL, 0, NULL) == -1);
    sh_mbi_get_stats(&st);
    CHECK(st.loaded == -1 && st.cause[0]);

    CHECK(sh_mbi_load_text(XML, sizeof XML - 1) == 1 && sh_mbi_ready());
    sh_mbi_get_stats(&st);
    CHECK(st.loaded == 1 && st.banks == 4 && st.skipped == 2 && st.events == 6 && st.only_skipped == 3);

    /* An event only in an _sp bank: needed, with the bank's id. */
    bank[0] = 0;
    CHECK(sh_mbi_decl_needs("play_wpn_sp_plasma_flyby_lp", event, sizeof event, bank, sizeof bank, &id) == 1);
    CHECK(!strcmp(event, "play_wpn_sp_plasma_flyby_lp") && !strcmp(bank, "doom_weapon_sp.bnk") && id == 835849565u);
    /* In both doom_initial (PrepareBank only, no media) and doom_weapon_sp: still needs doom_weapon_sp. */
    bank[0] = 0; id = 0;
    CHECK(sh_mbi_decl_needs("play_gauss_charge_mechanism", event, sizeof event, bank, sizeof bank, &id) == 1);
    CHECK(!strcmp(event, "play_gauss_charge_mechanism") && !strcmp(bank, "doom_weapon_sp.bnk") && id == 835849565u);
    CHECK(sh_mbi_skipped_bank("doom_initial.bnk", NULL) == 0);
    /* In both a genuinely loaded bank (doom_weapon_mp) and the _sp bank (+ doom_initial): nothing. */
    CHECK(sh_mbi_decl_needs("Play_WPN_sp_shotgun_shelldrops", event, sizeof event, bank, sizeof bank, NULL) == 0);
    /* Only in a loaded bank: nothing. */
    CHECK(sh_mbi_decl_needs("play_wpn_mp_plasma_flyby_lp", NULL, 0, NULL, 0, NULL) == 0);
    CHECK(sh_mbi_decl_needs("play_sfx_spidermastermind_plasmaball_impact", NULL, 0, NULL, 0, NULL) == 0);
    /* Not an event: nothing. */
    CHECK(sh_mbi_decl_needs("play_shield_off", NULL, 0, NULL, 0, NULL) == 0);
    CHECK(sh_mbi_decl_event("play_shield_off", event, sizeof event) == 0);
    /* The engine's alias: "play_" + the last path component (C1f, V2c). */
    CHECK(sh_mbi_decl_needs("mods/p6probe/wpn_sp_plasma_flyby_lp", event, sizeof event, bank, sizeof bank, NULL) == 1 &&
          !strcmp(event, "play_wpn_sp_plasma_flyby_lp"));
    CHECK(sh_mbi_decl_event("mods/local.x/play_wpn_mp_plasma_flyby_lp", event, sizeof event) == 0);
    /* A language bank SnapMap skips is one bank, whatever its folder. */
    CHECK(sh_mbi_decl_needs("play_vo_line", NULL, 0, bank, sizeof bank, &id) == 1 && !strcmp(bank, "doom_vo_sp.bnk") &&
          id == 836159848u);
    CHECK(sh_mbi_skipped_bank("DOOM_weapon_sp.bnk", &id) == 1 && id == 835849565u);
    CHECK(sh_mbi_skipped_bank("doom_weapon_mp.bnk", NULL) == 0 && sh_mbi_skipped_bank("p6probe_sfx.bnk", NULL) == 0);
    CHECK(sh_mbi_bundle_need("play_wpn_sp_plasma_flyby_lp", bank, sizeof bank) == 1);
    CHECK(sh_mbi_bundle_need("play_wpn_mp_plasma_flyby_lp", bank, sizeof bank) == 0);

    /* The per-process states. */
    CHECK(sh_mbi_state_get("doom_weapon_sp.bnk", NULL, NULL, NULL, 0) == SH_MBI_ST_NONE);
    CHECK(!strcmp(sh_mbi_state_word(SH_MBI_ST_NONE), "not loaded") && !strcmp(sh_mbi_state_word(SH_MBI_ST_LOADED), "loaded"));
}

static void test_needs(void)
{
    sh_modsound_needs *t = (sh_modsound_needs *)calloc(1, sizeof *t);
    const sh_modsound_need *n;
    CHECK(t != NULL);
    if (!t) return;
    CHECK(sh_modsound_needs_add(t, H_SPIDER, "local.spider-mastermind", "doom_weapon_sp.bnk") == 1);
    CHECK(sh_modsound_needs_add(t, H_SPIDER, "local.spider-mastermind", "DOOM_WEAPON_SP.BNK") == 0);
    /* A bank SnapMap loads, or one the game does not have: refused. */
    CHECK(sh_modsound_needs_add(t, H_SPIDER, "local.spider-mastermind", "doom_weapon_mp.bnk") == -1);
    CHECK(sh_modsound_needs_add(t, H_SPIDER, "local.spider-mastermind", "evil_sp.bnk") == -1);
    CHECK(sh_modsound_needs_add_registries(t, H_OTHER, "local.other",
                                           "{\"banks\":[\"doom_weapon_sp.bnk\",\"evil_sp.bnk\",\"doom_vo_sp.bnk\"],\"conductor\":[\"x\"]}") == 2);
    CHECK(sh_modsound_needs_add_registries(t, H_OTHER, "local.other", "{\"conductor\":[\"x\"]}") == 0);
    /* Pretty-printed .build/manifest.json registries slice (2-space indent and newlines). */
    CHECK(sh_modsound_needs_add_registries(t, H_SERVED, "zzstock0",
                                           "{\n    \"note\": \"banks\",\n    \"banks\": [\n      \"doom_weapon_sp.bnk\",\n      \"doom_vo_sp.bnk\"\n    ]\n  }") == 2);
    n = sh_modsound_needs_find(t, H_SERVED);
    CHECK(n && n->count == 2 && !strcmp(n->banks[0], "doom_weapon_sp.bnk") &&
          !strcmp(n->banks[1], "doom_vo_sp.bnk") && !strcmp(n->key, "zzstock0"));
    n = sh_modsound_needs_find(t, H_SPIDER);
    CHECK(n && n->count == 1 && !strcmp(n->banks[0], "doom_weapon_sp.bnk") && !strcmp(n->key, "local.spider-mastermind"));
    n = sh_modsound_needs_find(t, H_OTHER);
    CHECK(n && n->count == 2 && !strcmp(n->banks[1], "doom_vo_sp.bnk"));
    CHECK(t->count == 3 && !sh_modsound_needs_find(t, "dd"));
    /* Any number of builds may need stock banks: the list grows. */
    {
        int i;
        for (i = 0; i < 500; i++) {
            char h[65];
            _snprintf_s(h, sizeof h, _TRUNCATE, "%064d", i + 1);
            CHECK(sh_modsound_needs_add(t, h, "many", "doom_vo_sp.bnk") == 1);
        }
        CHECK(t->count == 503 && sh_modsound_needs_find(t, "0000000000000000000000000000000000000000000000000000000000000500"));
    }
    free(t->bundles);
    free(t);
}

/* Fake engine calls. */
static uint8_t g_cookie_mem[SH_MODSOUND_COOKIE_SIZE];
static int n_new, n_ctor, n_lb, n_ecb, lb_heap, lb_mode, lb_result_cb = 1;
static char ctor_name[96], lb_name[96];
static void *ecb_cookie;
static sh_modsound_bank_cb_fn lb_cb;
static void *lb_cookie;
static HANDLE lb_thread;   /* lb_mode 1's stand-in for Wwise's bank thread, joined by the test */
static char g_lines[16][768];
static int g_nlines;
static void sink(const char *line) { if (g_nlines < 16) strcpy_s(g_lines[g_nlines++], sizeof g_lines[0], line); }
static int saw(const char *part)
{
    int i;
    for (i = 0; i < g_nlines; i++) if (strstr(g_lines[i], part)) return 1;
    return 0;
}
static void *fake_new(size_t size) { n_new++; CHECK(size == SH_MODSOUND_COOKIE_SIZE); return g_cookie_mem; }
static void *fake_ctor(void *self, const char *name) { n_ctor++; strcpy_s(ctor_name, sizeof ctor_name, name); return self; }
static void fake_ecb(uint32_t id, const void *mem, int32_t result, int32_t pool, void *cookie)
{
    (void)id; (void)mem; (void)result; (void)pool;
    n_ecb++;
    ecb_cookie = cookie;
}
static DWORD WINAPI late_cb(void *arg)
{
    (void)arg;
    Sleep(30);
    lb_cb(835849565u, NULL, lb_result_cb, -1, lb_cookie);
    return 0;
}
/* lb_mode: 0 calls back at once, 1 from another thread, 2 refuses (AK_Fail), 3 never calls back. */
static int32_t fake_lb(const char *name, sh_modsound_bank_cb_fn cb, void *cookie, int32_t pool, uint32_t *id)
{
    n_lb++;
    lb_heap = heap_depth;
    strcpy_s(lb_name, sizeof lb_name, name);
    CHECK(pool == -1 && cookie == g_cookie_mem && cb != NULL);
    lb_cb = cb;
    lb_cookie = cookie;
    if (lb_mode == 2) return 2;
    *id = strstr(name, "_vo_") ? 836159848u : 835849565u;
    if (lb_mode == 0) cb(*id, NULL, lb_result_cb, -1, cookie);
    else if (lb_mode == 1) {
        lb_thread = CreateThread(NULL, 0, late_cb, NULL, 0, NULL);
        if (!lb_thread) return 2;
    }
    return 1;
}

static void test_stock(void)
{
    static uint8_t hardware[0x20];
    static const char *const declared[] = { H_SPIDER };
    static const char *const both[] = { H_OTHER, H_SPIDER };
    static const char *const undeclared[] = { H_SERVED };
    sh_modsound_needs *t = (sh_modsound_needs *)calloc(1, sizeof *t);
    sh_modsound_table empty;
    double ms = 0;
    int result = 0;
    char key[96];
    if (!t) { CHECK(0); return; }
    sh_mbi_reset();
    CHECK(sh_mbi_load_text(XML, sizeof XML - 1) == 1);
    CHECK(sh_modsound_needs_add(t, H_SPIDER, "local.spider-mastermind", "doom_weapon_sp.bnk") == 1);
    CHECK(sh_modsound_needs_add(t, H_OTHER, "local.other", "doom_weapon_sp.bnk") == 1);
    CHECK(sh_modsound_needs_add(t, H_OTHER, "local.other", "doom_vo_sp.bnk") == 1);
    memset(&empty, 0, sizeof empty);
    memset(hardware, 0, sizeof hardware);
    sh_modsound_test_bind(fake_open, fake_loadbanks, fake_submit, hardware, &empty);
    sh_modsound_test_heap(fake_enter, fake_leave);
    sh_modsound_test_log(sink);
    sh_modsound_test_stock_reset();
    sh_modsound_test_bind_stock(fake_new, fake_ctor, fake_lb, fake_ecb, t, 2000);

    /* Wwise not up: nothing asked; the bank waits for the next map load. */
    CHECK(sh_modsound_test_stock(declared, 1) == 0 && n_lb == 0 && saw("waits: the sound system is not up yet"));
    CHECK(sh_mbi_state_get("doom_weapon_sp.bnk", NULL, NULL, NULL, 0) == SH_MBI_ST_NONE);
    hardware[8] = 2;
    /* An undeclared bundle's bank is not loaded. */
    CHECK(sh_modsound_test_stock(undeclared, 1) == 0 && n_lb == 0);
    /* The declared one: operator new, the ctor with the name, LoadBank in heap 0 (waiting there for the
     * callback from Wwise's thread), the engine's callback gets the cookie, one log line. The pass waits for
     * Wwise's answer, not for the engine's callback: ms_bank_cb records the answer and releases the pass, then
     * hands the cookie on to the engine's callback, which prints its line and deletes the cookie on Wwise's
     * thread, as it does for the engine's own loads. Join that thread before reading what it did. */
    g_nlines = 0;
    lb_mode = 1;
    lb_thread = NULL;
    CHECK(sh_modsound_test_stock(declared, 1) == 1);
    CHECK(lb_thread && WaitForSingleObject(lb_thread, INFINITE) == WAIT_OBJECT_0);
    if (lb_thread) { CloseHandle(lb_thread); lb_thread = NULL; }
    CHECK(n_new == 1 && n_ctor == 1 && n_lb == 1 && !strcmp(ctor_name, "doom_weapon_sp.bnk") && !strcmp(lb_name, "doom_weapon_sp.bnk"));
    CHECK(lb_heap == 1 && heap_depth == 0);
    CHECK(n_ecb == 1 && ecb_cookie == g_cookie_mem);
    CHECK(saw("MODS: sound: loaded stock bank doom_weapon_sp.bnk (") && saw(" ms) for local.spider-mastermind"));
    if (!saw("loaded stock bank")) { int i; for (i = 0; i < g_nlines; i++) printf("  line: %s\n", g_lines[i]); }
    else printf("  %s\n", g_lines[0]);
    CHECK(sh_mbi_state_get("doom_weapon_sp.bnk", &result, &ms, key, sizeof key) == SH_MBI_ST_LOADED && result == 1 &&
          ms >= 20 && !strcmp(key, "local.spider-mastermind"));
    /* Once per process: the same bank for another map, or for another bundle, is not asked again; the other
     * bundle's second bank is (Wwise answers at once this time). */
    lb_mode = 0;
    g_nlines = 0;
    CHECK(sh_modsound_test_stock(declared, 1) == 0 && n_lb == 1);
    CHECK(sh_modsound_test_stock(both, 2) == 1 && n_lb == 2 && !strcmp(lb_name, "doom_vo_sp.bnk") && n_ecb == 2);
    CHECK(saw("loaded stock bank doom_vo_sp.bnk (") && saw("for local.other"));
    if (!saw("loaded stock bank doom_vo_sp")) { int i; printf("  n_lb %d n_ecb %d lb %s\n", n_lb, n_ecb, lb_name); for (i = 0; i < g_nlines; i++) printf("  line: %s\n", g_lines[i]); }
    CHECK(sh_modsound_test_stock(both, 2) == 0 && n_lb == 2);

    /* A refusal, on fresh state: not retried. */
    sh_mbi_reset();
    CHECK(sh_mbi_load_text(XML, sizeof XML - 1) == 1);
    sh_modsound_test_stock_reset();
    lb_mode = 2;
    g_nlines = 0;
    CHECK(sh_modsound_test_stock(declared, 1) == 0 && n_lb == 3 && saw("refused by Wwise (AKRESULT 2)"));
    CHECK(sh_mbi_state_get("doom_weapon_sp.bnk", &result, NULL, NULL, 0) == SH_MBI_ST_FAILED && result == 2);
    CHECK(sh_modsound_test_stock(declared, 1) == 0 && n_lb == 3);
    /* A callback after the pass stopped waiting. */
    sh_mbi_reset();
    CHECK(sh_mbi_load_text(XML, sizeof XML - 1) == 1);
    sh_modsound_test_stock_reset();
    sh_modsound_test_bind_stock(fake_new, fake_ctor, fake_lb, fake_ecb, t, 40);
    lb_mode = 3;
    g_nlines = 0;
    CHECK(sh_modsound_test_stock(declared, 1) == 0 && n_lb == 4 && saw("is still loading after 40 ms"));
    CHECK(sh_mbi_state_get("doom_weapon_sp.bnk", NULL, NULL, NULL, 0) == SH_MBI_ST_LOADING);
    sh_modsound_test_bank_callback(835849565u, NULL, 1, -1, lb_cookie);
    CHECK(sh_mbi_state_get("doom_weapon_sp.bnk", NULL, NULL, NULL, 0) == SH_MBI_ST_LOADED);
    CHECK(saw("after the map pass stopped waiting") && n_ecb == 3);
    /* A failed callback answer (69 is Wwise's answer for a bank already loaded). */
    sh_mbi_reset();
    CHECK(sh_mbi_load_text(XML, sizeof XML - 1) == 1);
    sh_modsound_test_stock_reset();
    sh_modsound_test_bind_stock(fake_new, fake_ctor, fake_lb, fake_ecb, t, 2000);
    lb_mode = 0;
    lb_result_cb = 69;
    g_nlines = 0;
    CHECK(sh_modsound_test_stock(declared, 1) == 0 && saw("did not load (AKRESULT 69)"));
    CHECK(sh_mbi_state_get("doom_weapon_sp.bnk", &result, NULL, NULL, 0) == SH_MBI_ST_FAILED && result == 69);
    lb_result_cb = 1;
    /* No route: nothing. */
    sh_modsound_test_bind_stock(NULL, NULL, NULL, NULL, t, 2000);
    CHECK(sh_modsound_test_stock(both, 2) == 0);
    sh_modsound_test_log(NULL);
    sh_modsound_test_stock_reset();
    free(t);
}

static sh_sound_request view_jobs[12];
static unsigned n_view_jobs;
static int answer_loads;

static int queue_view_later(void *self, const sh_sound_request *q)
{
    (void)self;
    CHECK(heap_depth == 1);
    if (n_view_jobs >= sizeof view_jobs / sizeof *view_jobs) return 2;
    view_jobs[n_view_jobs++] = *q;
    if (answer_loads && !q->op) q->callback(q->id, q->bytes, 1, q->pool, q->cookie);
    return 1;
}

static void answer_view(unsigned n, int result)
{
    const sh_sound_request *q = &view_jobs[n];
    q->callback(q->id, q->bytes, result, q->pool, q->cookie);
}

/* Same bank id, same length and path, different bytes. A new table must
 * retire the original address before submitting the replacement. */
static void test_live_view_replacement(void)
{
    unsigned char data[49] = {0}, hw[16] = {0};
    char path[MAX_PATH];
    void *vt[] = {NULL,NULL,NULL,queue_view_later}, **manager = vt, *object = &manager;
    sh_modsound_table t = {0};
    FILE *f;
    int restarts = sh_modsound_restart_banks(NULL, NULL);
    uint32_t id = sh_mb_fnv1_lower("live_view", 9);
    memcpy(data, "BKHD", 4); data[4] = 24; data[8] = 113; memcpy(data + 12, &id, 4);
    memcpy(data + 32, "DATA", 4); data[36] = 9; memcpy(data + 40, "old media", 9);
    CHECK(temp_path("replacement", path));
    CHECK(sh_modsound_table_add(&t, "sound/soundbanks/pc/live_view.bnk", path, sizeof data, "live", 0) == 1);
    hw[8] = 2;
    n_view_jobs = 0;
    sh_modsound_test_bind_stock(fake_new, fake_ctor, fake_lb, fake_ecb, NULL, 0);
    sh_modsound_test_manager(&object);
    for (int i = 0; i < 2; ++i) {
        if (i) memcpy(data + 40, "new media", 9);
        CHECK(!fopen_s(&f, path, "wb"));
        if (!f) return;
        fwrite(data, 1, sizeof data, f); fclose(f);
        sh_mb_sha256_hex(data, sizeof data, t.banks[0].file_hash);
        sh_modsound_test_bind(fake_open, fake_loadbanks, fake_submit, hw, &t);
        CHECK(sh_modsound_test_pass() == 1 && n_view_jobs == 1 + i * 2);
        CHECK(!sh_modsound_test_pass());
    }
    CHECK(n_view_jobs == 3);
    if (n_view_jobs == 3) {
        CHECK(view_jobs[1].op == 1 && view_jobs[0].bytes == view_jobs[1].bytes);
        CHECK(!view_jobs[2].op && view_jobs[2].bytes != view_jobs[0].bytes);
        CHECK(!memcmp((char *)view_jobs[0].bytes + 48, "old media", 9));
        CHECK(!memcmp((char *)view_jobs[2].bytes + 48, "new media", 9));
        answer_view(1, 1);
        answer_view(0, 2); /* A late failure cannot clear the replacement. */
        CHECK(!sh_modsound_test_pass() && n_view_jobs == 3);
        sh_modsound_test_select(NULL);
        CHECK(!sh_modsound_test_pass() && n_view_jobs == 4);
        if (n_view_jobs == 4) answer_view(3, 2);
        sh_modsound_test_select("live");
        CHECK(!sh_modsound_test_pass() && n_view_jobs == 4); /* original size, despite alignment padding */
        sh_modsound_test_select(NULL);
        CHECK(!sh_modsound_test_pass() && n_view_jobs == 5);
        if (n_view_jobs == 5) answer_view(4, 1);
        sh_modsound_test_select("live");
        CHECK(sh_modsound_test_pass() == 1 && n_view_jobs == 6);
        if (n_view_jobs == 6) {
            answer_view(5, 1);
            answer_view(2, 2); /* Even an identical source is a new view after an unload. */
            CHECK(!sh_modsound_test_pass() && n_view_jobs == 6);
            sh_modsound_test_select(NULL);
            CHECK(!sh_modsound_test_pass() && n_view_jobs == 7);
            if (n_view_jobs == 7) answer_view(6, 1);
        }
    }
    CHECK(sh_modsound_restart_banks(NULL, NULL) == restarts);
    sh_modsound_test_manager(NULL);
    sh_modsound_table_free(&t);
    DeleteFileA(path);
}

static void test_scoped_view_lifetime(void)
{
    static const char stem[] = "hx_view";
    unsigned char data[56] = {0}, hardware[16] = {0};
    char path[MAX_PATH];
    void *vt[] = {NULL,NULL,NULL,queue_view_later}, **manager = vt, *object = &manager;
    sh_modsound_table t = {0}, empty = {0};
    FILE *f;
    uint32_t id = sh_mb_fnv1_lower(stem, strlen(stem));
    memcpy(data, "BKHD", 4); data[4] = 32; data[8] = 113; memcpy(data + 12, &id, 4);
    memcpy(data + 40, "DATA", 4); data[44] = 8; memcpy(data + 48, "old data", 8);
    CHECK(temp_path("scoped", path));
    CHECK(!fopen_s(&f, path, "wb"));
    if (!f) return;
    fwrite(data, 1, sizeof data, f); fclose(f);
    CHECK(sh_modsound_table_add(&t, "sound/soundbanks/pc/hx_view.bnk", path, sizeof data, "hx", 0) == 1);
    hardware[8] = 2;
    sh_modsound_test_bind_stock(fake_new, fake_ctor, fake_lb, fake_ecb, NULL, 0);
    sh_modsound_test_manager(&object);
    sh_modsound_test_bind(fake_open, fake_loadbanks, fake_submit, hardware, &t);
    CHECK(sh_modsound_test_pass() == 1 && n_view_jobs == 1);
    CHECK(sh_modsound_test_pass() == 0 && n_view_jobs == 1);
    CHECK(DeleteFileA(path));
    sh_modsound_test_bind(fake_open, fake_loadbanks, fake_submit, hardware, &empty);
    CHECK(sh_modsound_test_pass() == 0 && n_view_jobs == 2);
    if (n_view_jobs != 2) return;
    CHECK(view_jobs[1].op == 1 && view_jobs[1].id == id && view_jobs[1].bytes == view_jobs[0].bytes);
    CHECK(!memcmp((const char *)view_jobs[1].bytes + 48, "old data", 8));
    answer_view(1, 1);
    /* A late load notification also holds the allocation until its callback returns. */
    CHECK(!memcmp((const char *)view_jobs[0].bytes + 48, "old data", 8));
    answer_view(0, 1);
    memcpy(data + 48, "new data", 8);
    CHECK(!fopen_s(&f, path, "wb"));
    if (!f) return;
    fwrite(data, 1, sizeof data, f); fclose(f);
    sh_modsound_test_bind(fake_open, fake_loadbanks, fake_submit, hardware, &t);
    CHECK(sh_modsound_test_pass() == 1 && n_view_jobs == 3);
    if (n_view_jobs != 3) return;
    CHECK(!memcmp((const char *)view_jobs[2].bytes + 48, "new data", 8)); answer_view(2, 1);
    sh_modsound_test_loadbanks(hardware);
    CHECK(n_view_jobs == 4 && view_jobs[2].bytes == view_jobs[3].bytes);
    if (n_view_jobs != 4) return;
    answer_view(3, 69);
    sh_modsound_test_bind(fake_open, fake_loadbanks, fake_submit, hardware, &empty);
    sh_modsound_test_pass();
    CHECK(n_view_jobs == 5);
    if (n_view_jobs != 5) return;
    answer_view(4, 2); /* Unconfirmed unload keeps its bytes, then retries. */
    sh_modsound_test_pass();
    CHECK(n_view_jobs == 6 && view_jobs[5].bytes == view_jobs[4].bytes);
    if (n_view_jobs == 6) answer_view(5, 54);
    sh_modsound_test_manager(NULL);
    sh_modsound_table_free(&t);
    DeleteFileA(path);
}

static int make_event_bank(sh_modsound_table *t, const char *salt, char path[MAX_PATH])
{
    unsigned char data[77] = {0};
    char request[96], event[64];
    uint32_t id = sh_mb_fnv1_lower(salt, strlen(salt)), eid;
    FILE *f;
    snprintf(event, sizeof event, "play_%s_bell", salt);
    eid = sh_mb_fnv1_lower(event, strlen(event));
    memcpy(data, "BKHD", 4); data[4] = 32; data[8] = 113; memcpy(data + 12, &id, 4);
    memcpy(data + 40, "DATA", 4); data[44] = 8;
    memcpy(data + 56, "HIRC", 4); data[60] = 13; data[64] = 1;
    data[68] = data[69] = 4; memcpy(data + 73, &eid, 4);
    if (!temp_path(salt, path) || fopen_s(&f, path, "wb")) return 0;
    fwrite(data, 1, sizeof data, f); fclose(f);
    snprintf(request, sizeof request, "sound/soundbanks/pc/%s.bnk", salt);
    return sh_modsound_table_add(t, request, path, sizeof data, salt, 0) == 1;
}

static void test_reselection_and_audition(void)
{
    unsigned char hw[16] = {0}; char a[MAX_PATH], b[MAX_PATH];
    sh_modsound_table t = {0};
    void *vt[] = {NULL, NULL, NULL, queue_view_later}, **manager = vt, *object = &manager;
    hw[8] = 2; n_view_jobs = 0; answer_loads = 1;
    CHECK(make_event_bank(&t, "firstmod", a) && make_event_bank(&t, "nextmod", b));
    sh_modsound_test_manager(&object);
    sh_modsound_test_bind(fake_open, fake_loadbanks, fake_submit, hw, &t);
    sh_modsound_test_prepare(1);
    CHECK(sh_modsound_test_staged(0) && !sh_modsound_test_staged(1) && !n_view_jobs);
    sh_modsound_test_prepare(0);
    CHECK(!sh_modsound_test_staged(0) && !n_view_jobs);
    sh_modsound_test_prepare(2);
    const void *prepared = sh_modsound_test_staged(0), *second = sh_modsound_test_staged(1);
    CHECK(prepared && second && !n_view_jobs);
    sh_modsound_test_select("firstmod"); CHECK(sh_modsound_test_pass() == 1);
    CHECK(view_jobs[0].bytes == prepared && !sh_modsound_test_staged(0));
    sh_modsound_test_select("nextmod"); CHECK(sh_modsound_test_pass() == 1);
    CHECK(view_jobs[2].bytes == second && !sh_modsound_test_staged(1));
    sh_modsound_test_prepare(0);
    sh_modsound_test_select("firstmod"); CHECK(sh_modsound_test_pass() == 1);
    CHECK(n_view_jobs == 5 && view_jobs[1].op && view_jobs[3].op);
    if (n_view_jobs != 5) return;
    CHECK(view_jobs[0].id == view_jobs[4].id && view_jobs[0].bytes != view_jobs[4].bytes);
    answer_view(1, 1); answer_view(3, 1);
    CHECK(!sh_modsound_test_pass());
    sh_modsound_preview("mods/nextmod/nextmod_bell");
    CHECK(n_view_jobs == 6 && view_jobs[5].id == view_jobs[2].id && !view_jobs[5].op);
    CHECK(!sh_modsound_test_pass() && n_view_jobs == 6);
    sh_modsound_preview(NULL);
    CHECK(n_view_jobs == 7 && view_jobs[6].op && view_jobs[6].id == view_jobs[5].id);
    if (n_view_jobs != 7) return;
    answer_view(6, 1);
    sh_modsound_preview("mods/firstmod/firstmod_bell"); sh_modsound_preview(NULL);
    CHECK(n_view_jobs == 7); /* Closing the browser preserves the placed actor's bank. */
    sh_modsound_test_select(NULL); CHECK(!sh_modsound_test_pass());
    CHECK(n_view_jobs == 8 && view_jobs[7].op && view_jobs[7].bytes == view_jobs[4].bytes);
    if (n_view_jobs == 8) answer_view(7, 1);
    sh_modsound_test_select("firstmod"); CHECK(sh_modsound_test_pass() == 1 && n_view_jobs == 9);
    sh_modsound_test_select(NULL); sh_modsound_test_pass();
    if (n_view_jobs == 10) answer_view(9, 1);
    CHECK(n_view_jobs == 10); answer_loads = 0;
    sh_modsound_test_manager(NULL); sh_modsound_table_free(&t);
    DeleteFileA(a); DeleteFileA(b);
}

/* The ms_submit_one refusal wording for a filtered name (G4's side note):
 * the wrapper answers 1 and loads nothing. */
static void test_filtered_submit(void)
{
    static uint8_t hardware[0x20];
    sh_modsound_table t;
    memset(&t, 0, sizeof t);
    memset(hardware, 0, sizeof hardware);
    hardware[8] = 2;
    CHECK(sh_modsound_table_add(&t, "sound/soundbanks/pc/p6probe_sp.bnk", "C:\\nowhere.bnk", 24, "p6probe", 0) == 1);
    sh_modsound_test_bind(fake_open, fake_loadbanks, fake_submit, hardware, &t);
    sh_modsound_test_log(sink);
    g_nlines = 0;
    submit_result = 1;
    CHECK(sh_modsound_test_pass() == 1);
    CHECK(saw("refused: the engine's listed-bank filter excludes the name") && !saw("queued"));
    sh_modsound_test_log(NULL);
    sh_modsound_table_free(&t);
}

static char g_dir[MAX_PATH];
static void put_bytes(const char *rel, const void *data, size_t n)
{
    char path[MAX_PATH], dir[MAX_PATH];
    FILE *f;
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\%s", g_dir, rel);
    for (char *p = path; *p; p++) if (*p == '/') *p = '\\';
    strcpy_s(dir, sizeof dir, path);
    *strrchr(dir, '\\') = 0;
    SHCreateDirectoryExA(NULL, dir, NULL);
    f = fopen(path, "wb");
    fwrite(data, 1, n, f);
    fclose(f);
}
static void put(const char *rel, const char *text) { put_bytes(rel, text, strlen(text)); }
static void drop(const char *rel)
{
    char path[MAX_PATH];
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\%s", g_dir, rel);
    for (char *p = path; *p; p++) if (*p == '/') *p = '\\';
    DeleteFileA(path);
}

/* A minimal bank: BKHD (version, id, two more fields) only. */
static void put_bank(const char *rel, const char *stem, uint32_t version, int wrong_id)
{
    uint8_t b[24];
    uint32_t size = 16, id = sh_mb_fnv1_lower(stem, strlen(stem)) + (wrong_id ? 1 : 0), z = 0;
    memcpy(b, "BKHD", 4);
    memcpy(b + 4, &size, 4);
    memcpy(b + 8, &version, 4);
    memcpy(b + 12, &id, 4);
    memcpy(b + 16, &z, 4);
    memcpy(b + 20, &z, 4);
    put_bytes(rel, b, sizeof b);
}

static const sh_mb_file *find_file(const sh_mb_bundle *b, const char *request)
{
    size_t i;
    for (i = 0; i < b->file_count; i++) if (!strcmp(b->files[i].request, request)) return &b->files[i];
    return NULL;
}

static int has_need(const sh_mb_file *f, const char *type, const char *name)
{
    size_t i;
    for (i = 0; f && i < f->need_count; i++)
        if (!strcmp(f->needs[i].type, type) && !_stricmp(f->needs[i].name, name)) return 1;
    return 0;
}

#define BANK "sounds/sfx.bnk"   /* served as sound/soundbanks/pc/p6probes_sfx.bnk */
#define SND  "sounds/far.decl"
#define SNDSP "entities/sp_speaker.decl"   /* names DOOM's event, filed only by the _sp bank */
#define ENT  "entities/speaker_far.decl"
#define DESC "{\"version\": \"1.0.0\", \"name\": \"Sound probe\"}"
#define SALT "p6probes"   /* the salt every build here is given */

static void build_expect(int ok, const char *cause_part)
{
    static const sh_mb_resolver resolver = { NULL, NULL };
    sh_mb_bundle b;
    int r = sh_mb_build(g_dir, SALT, &resolver, &b);
    CHECK(r == ok);
    if (!ok) {
        CHECK(strstr(sh_mb_first_cause(&b), cause_part) != NULL);
        if (!strstr(sh_mb_first_cause(&b), cause_part)) printf("  cause: %s\n", sh_mb_first_cause(&b));
    } else if (!r) printf("  build: %s\n", sh_mb_first_cause(&b));
    sh_mb_free(&b);
}

static void test_builder(void)
{
    static const sh_mb_resolver resolver = { NULL, NULL };
    char tmp[MAX_PATH], cause[HO_TEXT], t[64], n[512];
    const sh_mb_file *f;
    sh_mb_bundle b;
    uint8_t head[16];

    /* FNV-1 is Wwise's GetIDFromString: the shipped banks' ids. */
    CHECK(sh_mb_fnv1_lower("doom_initial", 12) == 2191464771u);
    CHECK(sh_mb_fnv1_lower("DOOM_UI", 7) == 3132051923u);
    CHECK(sh_mb_fnv1_lower("p6probe_sfx", 11) == 3604064235u);

    CHECK(sh_mb_extension_allowed("sound/soundbanks/pc/p6probes_sfx.bnk"));
    CHECK(HO(n, sh_mb_logical_name("sound/soundbanks/pc/p6probes_sfx.bnk", t, HO_P(0))) &&
          !strcmp(t, "soundBank") && !strcmp(n, "sound/soundbanks/pc/p6probes_sfx.bnk"));
    CHECK(HO(n, sh_mb_logical_name("generated/decls/sound/mods/p6probes/far_p6probes.decl", t, HO_P(0))) &&
          !strcmp(t, "sound") && !strcmp(n, "mods/p6probes/far_p6probes"));

    CHECK(HO(cause, sh_mb_bank_rule("sound/soundbanks/pc/p6probes_sfx.bnk", "p6probes", HO_P(0))));
    CHECK(!HO(cause, sh_mb_bank_rule("sound/soundbanks/pc/p6probes.x_growls.bnk", "p6probes", HO_P(0))) &&
          strstr(cause, "letters, digits"));
    CHECK(!HO(cause, sh_mb_bank_rule("sound/soundbanks/pc/doom_ui.bnk", "p6probes", HO_P(0))) && strstr(cause, "must start with this mod folder's name and _"));
    CHECK(!HO(cause, sh_mb_bank_rule("sound/soundbanks/pc/p6probes_.bnk", "p6probes", HO_P(0))));
    CHECK(!HO(cause, sh_mb_bank_rule("sound/soundbanks/pc/p6probes_spider.bnk", "p6probes", HO_P(0))) && strstr(cause, "_sp"));
    CHECK(!HO(cause, sh_mb_bank_rule("sound/soundbanks/pc/p6probes_x_snapmaps.bnk", "p6probes", HO_P(0))));
    CHECK(!HO(cause, sh_mb_bank_rule("sound/soundbanks/pc/p6probes_initial.bnk", "p6probes", HO_P(0))));
    CHECK(!HO(cause, sh_mb_bank_rule("sound/soundbanks/pc/english(us)/p6probes_vo.bnk", "p6probes", HO_P(0))) &&
          strstr(cause, "a sound bank goes in sound/soundbanks/pc/"));
    CHECK(!HO(cause, sh_mb_bank_rule("sound/mods/p6probes/p6probes_sfx.bnk", "p6probes", HO_P(0))));

    memcpy(head, "BKHD", 4);
    { uint32_t v = 16; memcpy(head + 4, &v, 4); v = 0x71; memcpy(head + 8, &v, 4); v = 3604064235u; memcpy(head + 12, &v, 4); }
    CHECK(!HO(cause, sh_mb_bank_header_ok(head, 16, "p6probe_sfx", HO_P(0))) && strstr(cause, "cut short"));
    {
        uint8_t full[24];
        memcpy(full, head, 16);
        memset(full + 16, 0, 8);
        CHECK(HO(cause, sh_mb_bank_header_ok(full, sizeof full, "p6probe_sfx", HO_P(0))));
        /* the id in the header is not checked: the serving index gives the bank its stem's id */
        CHECK(HO(cause, sh_mb_bank_header_ok(full, sizeof full, "p6probe_sfx2", HO_P(0))));
        full[8] = 0x78;
        CHECK(!HO(cause, sh_mb_bank_header_ok(full, sizeof full, "p6probe_sfx", HO_P(0))) && strstr(cause, "version 120"));
        full[0] = 'X';
        CHECK(!HO(cause, sh_mb_bank_header_ok(full, sizeof full, "p6probe_sfx", HO_P(0))) && strstr(cause, "is not a Wwise sound bank"));
    }

    GetTempPathA(sizeof tmp, tmp);
    _snprintf_s(g_dir, sizeof g_dir, _TRUNCATE, "%ssh_modsound_test_%lu\\p6probes", tmp, GetCurrentProcessId());
    put("mod.json", DESC);
    put_bank(BANK, "p6probes_sfx", 0x71, 0);
    put(SND, "{\n\tinherit = \"default\";\n}\n");
    put(ENT, "{\n\tinherit = \"speaker\";\n\tedit = {\n\t\tsoundShader = \"mods/p6probes/far_p6probes\";\n"
             "\t\twaitForTrigger = false;\n\t}\n}\n");
    CHECK(sh_mb_build(g_dir, SALT, &resolver, &b));
    if (b.errors) printf("  build: %s\n", sh_mb_first_cause(&b));
    f = find_file(&b, "sound/soundbanks/pc/p6probes_sfx.bnk");
    CHECK(f && !strcmp(f->ptype, "soundBank") && f->size == 24 && !f->stock);
    f = find_file(&b, "generated/decls/sound/mods/p6probes/far_p6probes.decl");
    CHECK(f && !strcmp(f->ptype, "sound") && !strcmp(f->pname, "mods/p6probes/far_p6probes"));
    f = find_file(&b, "generated/decls/entitydef/mods/p6probes/speaker_far.decl");
    CHECK(f && has_need(f, "sound", "mods/p6probes/far_p6probes"));
    CHECK(b.registries && !strstr(b.registries, "\"banks\""));
    sh_mb_free(&b);

    /* registries "banks": a text that names DOOM's event (every event is a sound decl of its own name) that only
     * the _sp bank files. A mod's own sound decl cannot alias it: its leaf takes the namespace. */
    sh_mbi_reset();
    CHECK(sh_mbi_load_text(XML, sizeof XML - 1) == 1);
    sh_mb_set_bank_need(sh_mbi_bundle_need);
    put(SNDSP, "{\n\tinherit = \"speaker\";\n\tedit = {\n\t\tsoundShader = \"play_wpn_sp_plasma_flyby_lp\";\n\t}\n}\n");
    CHECK(sh_mb_build(g_dir, SALT, &resolver, &b));
    if (b.errors) printf("  build: %s\n", sh_mb_first_cause(&b));
    CHECK(b.registries && !strncmp(b.registries, "{\"banks\":[\"doom_weapon_sp.bnk\"]", 31));
    if (b.registries) printf("  registries: %s\n", b.registries);
    {
        size_t i;
        int noted = 0;
        for (i = 0; i < b.note_count; i++) noted |= strstr(b.notes[i], "doom_weapon_sp.bnk") != NULL;
        CHECK(noted);
    }
    sh_mb_free(&b);
    sh_mb_set_bank_need(NULL);
    /* Without the _sp sound decl, the build records no bank. */
    drop(SNDSP);
    sh_mb_set_bank_need(sh_mbi_bundle_need);
    CHECK(sh_mb_build(g_dir, SALT, &resolver, &b));
    CHECK(b.registries == NULL || !strstr(b.registries, "\"banks\""));
    sh_mb_free(&b);
    sh_mb_set_bank_need(NULL);

    /* A stock sound name is not a need; a mods/ one nobody provides is an error. */
    put(ENT, "{\n\tinherit = \"speaker\";\n\tedit = {\n\t\tsoundShader = \"play_arcade_ui_17\";\n\t}\n}\n");
    CHECK(sh_mb_build(g_dir, SALT, &resolver, &b));
    f = find_file(&b, "generated/decls/entitydef/mods/p6probes/speaker_far.decl");
    CHECK(f && f->need_count == 0);
    sh_mb_free(&b);
    put(ENT, "{\n\tinherit = \"speaker\";\n\tedit = {\n\t\tsoundShader = \"mods/p6probes/missing\";\n\t}\n}\n");
    build_expect(0, "mods/p6probes/missing");
    put(ENT, "{\n\tinherit = \"speaker\";\n}\n");

    /* Bank refusals. */
    put_bank(BANK, "p6probes_sfx", 0x71, 1);
    build_expect(1, "");   /* a header id that is not the stem's builds: the serving index patches it */
    put_bank(BANK, "p6probes_sfx", 0x78, 0);
    build_expect(0, "version 120");
    put_bank(BANK, "p6probes_sfx", 0x71, 0);
    put_bank("sounds/spider.bnk", "p6probes_spider", 0x71, 0);
    build_expect(0, "contains _sp, _snapmaps or initial");
    drop("sounds/spider.bnk");
    put_bank("native/sound/soundbanks/pc/other_sfx.bnk", "other_sfx", 0x71, 0);
    build_expect(0, "must start with this mod folder's name and _");
    drop("native/sound/soundbanks/pc/other_sfx.bnk");
    put_bank("sounds/sub/x.bnk", "p6probes_x", 0x71, 0);
    build_expect(0, "a sound bank goes in sounds/ itself");
    drop("sounds/sub/x.bnk");
    /* The "shadows" key refuses the folder (a stock bank's refusal: modbundle_test). */
    put("mod.json", "{\"version\": \"1.0.0\", \"name\": \"Sound probe\", "
                    "\"shadows\": [\"sound/soundbanks/pc/p6probes_sfx.bnk\"]}");
    build_expect(0, SH_MB_EARLIER);
    put("mod.json", DESC);
    build_expect(1, "");

    drop(BANK); drop(SND); drop(ENT); drop("mod.json");
    {
        static const char *const dirs[] = {
            "sounds\\sub", "sounds", "entities", "native\\sound\\soundbanks\\pc", "native\\sound\\soundbanks",
            "native\\sound", "native", "", NULL };
        char path[MAX_PATH];
        size_t i;
        for (i = 0; dirs[i]; i++) { _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\%s", g_dir, dirs[i]); RemoveDirectoryA(path); }
        *strrchr(g_dir, '\\') = 0;
        RemoveDirectoryA(g_dir);
    }
}

/* SH_MODSOUND_FIXTURE names a source mod folder: build it and print what each file provides and needs, with
 * stock names taken as installed. */
static int any_stock(void *ctx, const char *request) { (void)ctx; return strstr(request, "/mods/") == NULL; }
static void test_fixture(const char *folder)
{
    static const sh_mb_resolver resolver = { any_stock, NULL };
    sh_mb_bundle b;
    size_t i, k, banks = 0, sounds = 0;
    int ok = sh_mb_build(folder, NULL, &resolver, &b);
    CHECK(ok);
    if (!ok) printf("  fixture: %s\n", sh_mb_first_cause(&b));
    for (i = 0; i < b.file_count; i++) {
        const sh_mb_file *f = &b.files[i];
        printf("  %-11s %-44s %8llu", f->ptype, f->pname, f->size);
        for (k = 0; k < f->need_count; k++) printf(" %s%s:%s", k ? "" : "needs ", f->needs[k].type, f->needs[k].name);
        printf("\n");
        if (!strcmp(f->ptype, "soundBank")) banks++;
        if (!strcmp(f->ptype, "sound")) sounds++;
    }
    printf("  fixture %s: %zu files, %zu bank(s), %zu sound decl(s), bundle %s\n", b.id, b.file_count, banks, sounds,
           ok ? b.hash : "(refused)");
    CHECK(banks >= 1 && sounds >= 1);
    sh_mb_free(&b);
}

#include "image_map.h"

typedef struct expect {
    uint32_t loadbanks, submit, open, cmd, sound_system, lb_slot, open_slot_a, open_slot_b;
} expect;
static const expect VK = { 0x19F6340u, 0x19F6A20u, 0x19F6D60u, 0x1689010u, 0x65DAC90u, 0x28DC540u, 0x28DC5A8u, 0x28DC638u };
static const expect GL = { 0x1A123F0u, 0x1A12AD0u, 0x1A12E10u, 0x16895F0u, 0x4EE0250u, 0x290BB20u, 0x290BB88u, 0x290BC18u };

static uint32_t resolve(const uint8_t *base, const char *name, int vulkan)
{
    sh_sig_id id = sh_sig_find(name);
    const sig_entry *e = id != SH_SIG_NONE ? &SH_SIGNATURES[id] : NULL;
    sig_result r;
    if (!e) { printf("  %s is not in the signature table\n", name); return 0; }
    if (sig_resolve_one(base, e, &r) != SIG_OK) { printf("  %s did not resolve uniquely\n", name); return 0; }
    CHECK(r.rva == (vulkan ? e->rva_vk : e->rva_gl));
    return r.rva;
}

static void test_image(const char *path)
{
    size_t size = 0;
    uint8_t *base = test_image_read(path, &size, NULL);
    wchar_t wide[MAX_PATH];
    const sh_build_identity *id;
    const expect *x;
    uint64_t preferred;
    uintptr_t ss = 0, slot = 0;
    void **slots[4];
    int n;
    CHECK(base != NULL);
    if (!base) return;
    MultiByteToWideChar(CP_ACP, 0, path, -1, wide, MAX_PATH);
    id = sh_host_test_bind_image(base, wide);
    CHECK(id != NULL);
    if (!id) { free(base); return; }
    x = id->vulkan ? &VK : &GL;
    CHECK(resolve(base, "AudioLoadBanks", id->vulkan) == x->loadbanks);
    CHECK(resolve(base, "AudioBankSubmit", id->vulkan) == x->submit);
    CHECK(resolve(base, "AudioFileOpenName", id->vulkan) == x->open);
    CHECK(resolve(base, "SoundLoadBanksCmd", id->vulkan) == x->cmd);
    CHECK(sh_modsound_decode_cmd(base + x->cmd, &ss, &slot));
    CHECK(ss - (uintptr_t)base == x->sound_system && slot - ss == 0x140);
    preferred = ((IMAGE_NT_HEADERS64 *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew))->OptionalHeader.ImageBase;
    n = sh_modsound_find_slots(base, preferred + x->open, slots, 4);
    CHECK(n == 2 && (uint8_t *)slots[0] - base == x->open_slot_a && (uint8_t *)slots[1] - base == x->open_slot_b);
    n = sh_modsound_find_slots(base, preferred + x->loadbanks, slots, 4);
    CHECK(n == 1 && (uint8_t *)slots[0] - base == x->lb_slot);
    /* The per-bank wrapper is called, never held in a vtable. */
    CHECK(sh_modsound_find_slots(base, preferred + x->submit, slots, 4) == 0);
    /* Stock banks (L8): the wrapper's post-filter site decodes to the three
     * signatures and to the cookie ctor (VK 0x2AF680 / GL 0x2AF840). */
    {
        uint32_t lbk = resolve(base, "AudioLoadBankAsync", id->vulkan), nw = resolve(base, "AudioCookieNew", id->vulkan);
        uint32_t cb = resolve(base, "AudioBankLoadCallback", id->vulkan), site = resolve(base, "AudioBankCookieSite", id->vulkan);
        uintptr_t d_new = 0, d_ctor = 0, d_cb = 0, d_lb = 0;
        CHECK(lbk == (id->vulkan ? 0x1D28A60u : 0x1D42FE0u) && nw == (id->vulkan ? 0x1B2BD1Cu : 0x1B4623Cu));
        CHECK(cb == (id->vulkan ? 0x19F5B50u : 0x1A11C00u) && site == x->submit + 0xBFu);
        CHECK(site && sh_modsound_decode_cookie_site(base + site, &d_new, &d_ctor, &d_cb, &d_lb));
        CHECK(d_new - (uintptr_t)base == nw && d_cb - (uintptr_t)base == cb && d_lb - (uintptr_t)base == lbk);
        CHECK(d_ctor - (uintptr_t)base == (id->vulkan ? 0x2AF680u : 0x2AF840u));
        CHECK((uintptr_t)sh_sound_view_manager(base + lbk) - (uintptr_t)base ==
              (id->vulkan ? 0x7277340u : 0x5b86870u));
        printf("%s %s: stock banks: LoadBank 0x%x, operator new 0x%x, cookie ctor 0x%llx, callback 0x%x, site 0x%x\n",
               g_fail ? "BAD" : "OK ", id->vulkan ? "Vulkan" : "OpenGL", lbk, nw,
               (unsigned long long)(d_ctor - (uintptr_t)base), cb, site);
    }
    /* The installed bank index beside the executable: of 7,649 events, 166
     * need doom_weapon_sp.bnk (4 exclusively in doom_weapon_sp.bnk plus 162
     * shared only with PrepareBank-only doom_initial.bnk). */
    {
        char root[MAX_PATH], bank[SH_MBI_LEAF_MAX];
        uint32_t bid = 0;
        sh_mbi_stats st;
        strcpy_s(root, sizeof root, path);
        if (strrchr(root, '\\')) *strrchr(root, '\\') = 0;
        sh_mbi_reset();
        sh_mbi_set_install(root);
        CHECK(sh_mbi_ready());
        sh_mbi_get_stats(&st);
        CHECK(st.events == 7649 && st.only_skipped == 166 && st.skipped == 1);
        CHECK(sh_mbi_decl_needs("play_wpn_sp_plasma_flyby_lp", NULL, 0, bank, sizeof bank, &bid) == 1 &&
              !strcmp(bank, "doom_weapon_sp.bnk") && bid == 835849565u);
        CHECK(sh_mbi_decl_needs("play_wpn_sp_plasma_hs_tracers", NULL, 0, NULL, 0, NULL) == 1);
        CHECK(sh_mbi_decl_needs("play_gauss_charge_mechanism", NULL, 0, bank, sizeof bank, &bid) == 1 &&
              !strcmp(bank, "doom_weapon_sp.bnk") && bid == 835849565u);
        CHECK(sh_mbi_decl_needs("play_wpn_sp_shotgun_shelldrops", NULL, 0, NULL, 0, NULL) == 0);
        CHECK(sh_mbi_decl_needs("play_wpn_mp_plasma_flyby_lp", NULL, 0, NULL, 0, NULL) == 0);
        printf("%s installed soundbanksinfo.xml: %u banks (%u skipped), %u events, %u only in skipped banks, read in %.0f ms\n",
               g_fail ? "BAD" : "OK ", st.banks, st.skipped, st.events, st.only_skipped, st.load_ms);
        sh_mbi_reset();
    }
    printf("%s %s: LoadBanks 0x%x (slot 0x%x), submit 0x%x, open-by-name 0x%x (slots 0x%x, 0x%x), soundSystem 0x%x\n",
           g_fail ? "BAD" : "OK ", id->vulkan ? "Vulkan" : "OpenGL", x->loadbanks, x->lb_slot, x->submit, x->open,
           x->open_slot_a, x->open_slot_b, x->sound_system);
    free(base);
}

static int g_fail_opnew;

static void *fake_new_fallible(size_t sz)
{
    if (g_fail_opnew) return NULL;
    return fake_new(sz);
}

static void test_audit_107_sound(void)
{
    unsigned char hw[16] = {0};
    char a[MAX_PATH];
    sh_modsound_table t = {0};
    void *vt[] = {NULL, NULL, NULL, queue_view_later}, **manager = vt, *object = &manager;
    hw[8] = 2; n_view_jobs = 0; answer_loads = 0; g_fail_opnew = 0;
    CHECK(make_event_bank(&t, "aud107s", a));
    sh_modsound_test_bind_stock(fake_new_fallible, fake_ctor, fake_lb, fake_ecb, NULL, 0);
    sh_modsound_test_manager(&object);
    sh_modsound_test_bind(fake_open, fake_loadbanks, fake_submit, hw, &t);

    /* #14(c): g_opnew failure must not link an unready view into g_views or poison submitted_gen. */
    g_fail_opnew = 1;
    sh_modsound_test_select("aud107s");
    CHECK(sh_modsound_test_pass() == 0 && n_view_jobs == 0);
    /* Unselecting after alloc failure must not try to unload an unloaded view. */
    sh_modsound_test_select(NULL);
    CHECK(sh_modsound_test_pass() == 0 && n_view_jobs == 0);
    g_fail_opnew = 0;

    /* #14(b): failed load on a fresh view (result != 1) clears v->generation and submitted_gen so next pass retries. */
    sh_modsound_test_select("aud107s");
    CHECK(sh_modsound_test_pass() == 1 && n_view_jobs == 1 && !view_jobs[0].op);
    answer_view(0, 69); /* AK_BankAlreadyLoaded on a never-loaded view must clear generation */
    CHECK(sh_modsound_test_pass() == 1 && n_view_jobs == 2 && !view_jobs[1].op);
    answer_view(1, 2); /* AK_Fail must also clear generation */
    CHECK(sh_modsound_test_pass() == 1 && n_view_jobs == 3 && !view_jobs[2].op);
    answer_view(2, 1); /* succeeds */
    CHECK(sh_modsound_test_pass() == 0 && n_view_jobs == 3);

    /* #14(a): failed unload moves v1 to g_unload_retry; re-selecting before retry succeeds reclaims v1 cleanly
     * with no duplicate LoadBank and no destructive UnloadBank. */
    sh_modsound_test_select(NULL);
    CHECK(sh_modsound_test_pass() == 0 && n_view_jobs == 4 && view_jobs[3].op);
    answer_view(3, 2); /* active voice rejects unload -> v1 moves to g_unload_retry */
    sh_modsound_test_select("aud107s");
    CHECK(sh_modsound_test_pass() == 0 && n_view_jobs == 4); /* v1 reclaimed, still loaded at g_gen! */
    /* Cleanly unload v1 at the end. */
    sh_modsound_test_select(NULL);
    CHECK(sh_modsound_test_pass() == 0 && n_view_jobs == 5 && view_jobs[4].op &&
          view_jobs[4].bytes == view_jobs[2].bytes);
    answer_view(4, 1);

    sh_modsound_test_manager(NULL);
    sh_modsound_table_free(&t);
    DeleteFileA(a);
}

int main(int argc, char **argv)
{
    test_view();
    test_names();
    test_decode();
    test_table();
    test_routes();
    test_bankinfo();
    test_needs();
    test_stock();
    test_filtered_submit();
    test_scoped_view_lifetime();
    test_reselection_and_audition();
    test_audit_107_sound();
    test_live_view_replacement();
    test_builder();
    for (int i = 1; i < argc; i++) test_image(argv[i]);
    if (getenv("SH_MODSOUND_FIXTURE")) test_fixture(getenv("SH_MODSOUND_FIXTURE"));
    printf(g_fail ? "modsound_test: FAILED\n" : "modsound_test: all passed\n");
    return g_fail;
}
