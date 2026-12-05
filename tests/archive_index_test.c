/* archive_index_test.c -- verifies that modstock and imgpreview share one archive_index parse and
 * HANDLE pool in either load order, and that modbankinfo serves both decl bank resolution and the
 * imgpreview Wwise sound catalog from a single soundbanksinfo.xml parse. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/backend/archive_index.h"
#include "../src/backend/modbankinfo.h"
#include "../src/backend/modstock.h"
#include "../src/backend/imgpreview.h"
#include "../src/backend/preview.h"
#include "../src/backend/sha256.h"
#include "../src/common/snapmap_plus_iface.h"

static int g_failures;
static int g_checks;
static wchar_t g_host_w[MAX_PATH];

#define CHECK(expr) do {                                                            \
    g_checks++;                                                                     \
    if (!(expr)) {                                                                  \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);             \
        g_failures++;                                                               \
    }                                                                               \
} while (0)

void backend_log(const char *msg) { (void)msg; }
const wchar_t *sh_host_dir(void) { return g_host_w; }
const char *sh_megapreview_name_at(int index) { (void)index; return NULL; }
int sh_preview_publish(unsigned long generation, const unsigned char *rgba, unsigned w, unsigned h)
{ (void)generation; (void)rgba; (void)w; (void)h; return SH_PREVIEW_PUBLISHED; }

typedef struct { unsigned char *p; size_t n, cap; } buf_t;

static void b_put(buf_t *b, const void *s, size_t n)
{
    if (b->n + n > b->cap) {
        b->cap = (b->n + n) * 2u + 256u;
        b->p = (unsigned char *)realloc(b->p, b->cap);
    }
    if (n) memcpy(b->p + b->n, s, n);
    b->n += n;
}
static void b_be32(buf_t *b, unsigned v)
{
    unsigned char c[4] = { (unsigned char)(v >> 24), (unsigned char)(v >> 16),
                           (unsigned char)(v >> 8),  (unsigned char)v };
    b_put(b, c, 4);
}
static void b_le32(buf_t *b, unsigned v)
{
    unsigned char c[4] = { (unsigned char)v,         (unsigned char)(v >> 8),
                           (unsigned char)(v >> 16), (unsigned char)(v >> 24) };
    b_put(b, c, 4);
}
static void b_str(buf_t *b, const char *s)
{
    size_t n = strlen(s);
    b_le32(b, (unsigned)n);
    b_put(b, s, n);
}

static void mkdirs_for(const char *path)
{
    char tmp[MAX_PATH * 2];
    size_t i;
    strcpy_s(tmp, sizeof tmp, path);
    for (i = 3; tmp[i]; i++) {
        if (tmp[i] == '\\' || tmp[i] == '/') {
            char c = tmp[i];
            tmp[i] = 0;
            CreateDirectoryA(tmp, NULL);
            tmp[i] = c;
        }
    }
}

static void write_file(const char *path, const void *p, size_t n)
{
    FILE *f = NULL;
    mkdirs_for(path);
    if (fopen_s(&f, path, "wb") == 0 && f) {
        if (n) fwrite(p, 1, n, f);
        fclose(f);
    }
}

typedef struct {
    const char *type;
    const char *name;
    const char *path;
    const unsigned char *bytes;
    size_t len;
    int patch;
    int deflate;
} row_spec;

static void write_box(const char *dir, const char *stem, const row_spec *rows, int count)
{
    buf_t res = {0}, pat = {0}, body = {0}, pin = {0};
    char out[MAX_PATH * 2];
    int i;
    b_put(&res, "RES0", 4);
    b_put(&pat, "PAT0", 4);
    for (i = 0; i < count; i++) {
        buf_t *arch = rows[i].patch ? &pat : &res;
        unsigned off = (unsigned)arch->n;
        unsigned zsize = (unsigned)rows[i].len;
        unsigned char flags[5] = { 0, 0, 0, 0, (unsigned char)(rows[i].patch ? 1 : 0) };
        if (rows[i].deflate) {
            unsigned char hdr[5];
            hdr[0] = 1;
            hdr[1] = (unsigned char)rows[i].len;
            hdr[2] = (unsigned char)(rows[i].len >> 8);
            hdr[3] = (unsigned char)~hdr[1];
            hdr[4] = (unsigned char)~hdr[2];
            b_put(arch, hdr, 5);
            zsize += 5;
        }
        b_put(arch, rows[i].bytes, rows[i].len);
        b_le32(&body, (unsigned)i);
        b_str(&body, rows[i].type);
        b_str(&body, rows[i].name);
        b_str(&body, rows[i].path);
        b_be32(&body, 0);
        b_be32(&body, off);
        b_be32(&body, (unsigned)rows[i].len);
        b_be32(&body, zsize);
        b_put(&body, flags, 5);
    }
    {
        unsigned char head[0x20];
        memset(head, 0, sizeof head);
        head[0] = 5;
        memcpy(head + 1, "SER", 3);
        b_put(&pin, head, sizeof head);
        b_be32(&pin, (unsigned)count);
        b_put(&pin, body.p, body.n);
        {
            unsigned rest = (unsigned)(pin.n - 0x20u);
            pin.p[4] = (unsigned char)(rest >> 24);
            pin.p[5] = (unsigned char)(rest >> 16);
            pin.p[6] = (unsigned char)(rest >> 8);
            pin.p[7] = (unsigned char)rest;
        }
    }
    _snprintf_s(out, sizeof out, _TRUNCATE, "%s\\base\\%s.pindex", dir, stem);
    write_file(out, pin.p, pin.n);
    _snprintf_s(out, sizeof out, _TRUNCATE, "%s\\base\\%s.resources", dir, stem);
    write_file(out, res.p, res.n);
    _snprintf_s(out, sizeof out, _TRUNCATE, "%s\\base\\%s.patch", dir, stem);
    write_file(out, pat.p, pat.n);
    free(res.p);
    free(pat.p);
    free(body.p);
    free(pin.p);
}

static void sha256_hex(const void *p, size_t n, char out[65])
{
    sh_sha256 s;
    sh_sha256_init(&s);
    sh_sha256_update(&s, p, n);
    sh_sha256_hex(&s, out, 64);
}

static void rm_tree(const char *dir)
{
    char pat[MAX_PATH * 2];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    _snprintf_s(pat, sizeof pat, _TRUNCATE, "%s\\*", dir);
    h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            char child[MAX_PATH * 2];
            if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
            _snprintf_s(child, sizeof child, _TRUNCATE, "%s\\%s", dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) rm_tree(child);
            else DeleteFileA(child);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryA(dir);
}

int main(void)
{
    static const char MAT_SNAP[] = "{\n  diffuse = \"textures/brick\";\n}\n";
    static const char MAT_CAMP[] = "{\n  diffuse = \"textures/pillar\";\n}\n";
    static const char SND_DECL[] = "{\n  edit = { playEvent = \"Play_Existing\"; }\n}\n";
    static const char XML[] =
        "<SoundBanksInfo><SoundBanks>"
        "<SoundBank Id=\"1\"><ShortName>doom_initial</ShortName><IncludedEvents>"
        "<Event Id=\"1\" Name=\"Play_Existing\"/>"
        "<Event Id=\"2\" Name=\"Play_Multi\"/>"
        "<Event Id=\"3\" Name=\"Play_OnlyInitial\"/>"
        "</IncludedEvents></SoundBank>"
        "<SoundBank Id=\"2\"><ShortName>doom_monsters</ShortName><Path>doom_monsters.bnk</Path><IncludedEvents>"
        "<Event Id=\"4\" Name=\"play_multi\"/>"
        "<Event Id=\"5\" Name=\"Play_ImpRoar\"/>"
        "</IncludedEvents></SoundBank>"
        "<SoundBank Id=\"77\"><ShortName>doom_weapon_sp</ShortName><Path>doom_weapon_sp.bnk</Path><IncludedEvents>"
        "<Event Id=\"6\" Name=\"Play_Bfg_Fire\"/>"
        "</IncludedEvents></SoundBank>"
        "</SoundBanks></SoundBanksInfo>";

    char tmp[MAX_PATH], root[MAX_PATH], xml_path[MAX_PATH * 2];
    char h_snap[65], h_camp[65];

    CHECK(GetTempPathA(sizeof tmp, tmp) > 0);
    _snprintf_s(root, sizeof root, _TRUNCATE, "%sarchidx-%lu", tmp, (unsigned long)GetCurrentProcessId());
    CreateDirectoryA(root, NULL);
    _snwprintf_s(g_host_w, sizeof g_host_w / sizeof g_host_w[0], _TRUNCATE, L"%hs", root);

    {
        row_spec snap_rows[] = {
            { "material", "materials/shared/brick", "generated/decls/material/shared/brick.decl",
              (const unsigned char *)MAT_SNAP, sizeof MAT_SNAP - 1u, 1, 1 },
            { "sound", "play_existing", "generated/decls/sound/play_existing.decl",
              (const unsigned char *)SND_DECL, sizeof SND_DECL - 1u, 0, 0 }
        };
        row_spec camp_rows[] = {
            { "material", "materials/campaign/pillar", "generated/decls/material/campaign/pillar.decl",
              (const unsigned char *)MAT_CAMP, sizeof MAT_CAMP - 1u, 0, 1 }
        };
        write_box(root, "snap_gameresources", snap_rows, 2);
        write_box(root, "gameresources", camp_rows, 1);
    }
    _snprintf_s(xml_path, sizeof xml_path, _TRUNCATE,
                "%s\\base\\sound\\soundbanks\\pc\\soundbanksinfo.xml", root);
    write_file(xml_path, XML, sizeof XML - 1u);

    sha256_hex(MAT_SNAP, sizeof MAT_SNAP - 1u, h_snap);
    sha256_hex(MAT_CAMP, sizeof MAT_CAMP - 1u, h_camp);

    /* 1. modstock loads first, then imgpreview: archive_index parses ONCE and shares handles. */
    {
        unsigned char *ms_bytes = NULL, *ip_bytes = NULL;
        size_t ms_len = 0, ip_len = 0;
        sh_imgpreview_record rec;
        uint32_t parses_before = sh_archive_parse_count();
        uint32_t parses_after_modstock;
        HANDLE h_snap_patch, h_camp_res;

        sh_modstock_set_install(root);
        CHECK(sh_modstock_read("generated/decls/material/shared/brick.decl", h_snap, &ms_bytes, &ms_len) == SH_MB_STOCK_OK);
        CHECK(ms_len == sizeof MAT_SNAP - 1u && ms_bytes && memcmp(ms_bytes, MAT_SNAP, ms_len) == 0);
        if (ms_bytes) HeapFree(GetProcessHeap(), 0, ms_bytes);
        ms_bytes = NULL;

        parses_after_modstock = sh_archive_parse_count();
        CHECK(parses_after_modstock == parses_before + 1u);
        h_snap_patch = sh_archive_handle(SH_ARCHIVE_SNAP, 1);
        h_camp_res = sh_archive_handle(SH_ARCHIVE_CAMPAIGN, 0);
        CHECK(h_snap_patch != INVALID_HANDLE_VALUE && h_camp_res != INVALID_HANDLE_VALUE);

        CHECK(sh_imgpreview_read_record(SH_ASSET_MATERIAL, "materials/shared/brick", 4096, &rec, &ip_bytes, &ip_len)
              == SH_IMGPREVIEW_READ_OK);
        CHECK(ip_len == sizeof MAT_SNAP - 1u && ip_bytes && memcmp(ip_bytes, MAT_SNAP, ip_len) == 0);
        CHECK(rec.patched == 1 && rec.box == SH_ARCHIVE_SNAP);
        free(ip_bytes); ip_bytes = NULL;

        CHECK(sh_imgpreview_read_record(SH_ASSET_MATERIAL, "materials/campaign/pillar", 4096, &rec, &ip_bytes, &ip_len)
              == SH_IMGPREVIEW_READ_OK);
        CHECK(ip_len == sizeof MAT_CAMP - 1u && ip_bytes && memcmp(ip_bytes, MAT_CAMP, ip_len) == 0);
        CHECK(rec.patched == 0 && rec.box == SH_ARCHIVE_CAMPAIGN);
        free(ip_bytes); ip_bytes = NULL;

        CHECK(sh_archive_parse_count() == parses_after_modstock);
        CHECK(sh_archive_handle(SH_ARCHIVE_SNAP, 1) == h_snap_patch);
        CHECK(sh_archive_handle(SH_ARCHIVE_CAMPAIGN, 0) == h_camp_res);
    }

    /* 2. Reverse order: imgpreview loads first, then modstock reuses the same parse & handles. */
    {
        unsigned char *ms_bytes = NULL, *ip_bytes = NULL;
        size_t ms_len = 0, ip_len = 0;
        sh_imgpreview_record rec;
        uint32_t parses_before, parses_after_imgpreview;
        HANDLE h_snap_patch;

        sh_imgpreview_shutdown();
        parses_before = sh_archive_parse_count();

        CHECK(sh_imgpreview_read_record(SH_ASSET_MATERIAL, "materials/shared/brick", 4096, &rec, &ip_bytes, &ip_len)
              == SH_IMGPREVIEW_READ_OK);
        CHECK(ip_len == sizeof MAT_SNAP - 1u && ip_bytes && memcmp(ip_bytes, MAT_SNAP, ip_len) == 0);
        free(ip_bytes); ip_bytes = NULL;

        parses_after_imgpreview = sh_archive_parse_count();
        CHECK(parses_after_imgpreview == parses_before + 1u);
        h_snap_patch = sh_archive_handle(SH_ARCHIVE_SNAP, 1);
        CHECK(h_snap_patch != INVALID_HANDLE_VALUE);

        CHECK(sh_modstock_read("generated/decls/material/campaign/pillar.decl", h_camp, &ms_bytes, &ms_len) == SH_MB_STOCK_OK);
        CHECK(ms_len == sizeof MAT_CAMP - 1u && ms_bytes && memcmp(ms_bytes, MAT_CAMP, ms_len) == 0);
        if (ms_bytes) HeapFree(GetProcessHeap(), 0, ms_bytes);

        CHECK(sh_archive_parse_count() == parses_after_imgpreview);
        CHECK(sh_archive_handle(SH_ARCHIVE_SNAP, 1) == h_snap_patch);
    }

    /* 3. Centralized soundbanksinfo.xml in modbankinfo serves both imgpreview and sh_mbi_decl_needs. */
    {
        char *snd = sh_imgpreview_list(SH_ASSET_SOUND);
        char *banks = sh_imgpreview_list(SH_ASSET_SNDBANK);
        CHECK(snd != NULL && banks != NULL);
        if (snd) {
            CHECK(strstr(snd, "play_existing\n") != NULL);
            CHECK(strstr(snd, "Play_ImpRoar\n") != NULL);
            CHECK(strstr(snd, "Play_OnlyInitial\n") != NULL);
        }
        if (banks) {
            CHECK(strstr(banks, "Play_Existing|doom_initial\n") != NULL);
            CHECK(strstr(banks, "Play_OnlyInitial|doom_initial\n") != NULL);
            CHECK(strstr(banks, "Play_ImpRoar|doom_monsters\n") != NULL);
            CHECK(strstr(banks, "Play_Bfg_Fire|doom_weapon_sp\n") != NULL);
            CHECK(strstr(banks, "play_multi|doom_monsters\n") != NULL ||
                  strstr(banks, "Play_Multi|doom_monsters\n") != NULL);
        }
        sh_iface_text_free(snd);
        sh_iface_text_free(banks);
        CHECK(sh_mbi_source_bytes() == sizeof XML - 1u);

        {
            char ev[SH_MBI_EVENT_MAX], bank[SH_MBI_LEAF_MAX];
            uint32_t bid = 0;
            CHECK(sh_mbi_decl_needs("weapons/bfg_fire", ev, sizeof ev, bank, sizeof bank, &bid) == 1);
            CHECK(strcmp(ev, "play_bfg_fire") == 0);
            CHECK(strcmp(bank, "doom_weapon_sp.bnk") == 0);
            CHECK(bid == 77u);
            CHECK(sh_mbi_decl_event("monsters/improar", ev, sizeof ev) == 1);
            CHECK(strcmp(ev, "play_improar") == 0);
            CHECK(sh_mbi_decl_needs("monsters/improar", NULL, 0, NULL, 0, NULL) == 0);
            CHECK(sh_mbi_decl_needs("Play_OnlyInitial", NULL, 0, NULL, 0, NULL) == 0);
        }
    }

    /* 4. A .pindex without a companion .patch loads selector-0 rows and rejects selector-1 rows. */
    {
        char pat[MAX_PATH * 2];
        unsigned char *ms_bytes = NULL;
        size_t ms_len = 0;

        sh_imgpreview_shutdown();
        _snprintf_s(pat, sizeof pat, _TRUNCATE, "%s\\base\\gameresources.patch", root);
        DeleteFileA(pat);
        _snprintf_s(pat, sizeof pat, _TRUNCATE, "%s\\base\\snap_gameresources.patch", root);
        DeleteFileA(pat);

        sh_modstock_set_install(root);
        CHECK(sh_modstock_read("generated/decls/material/campaign/pillar.decl", h_camp, &ms_bytes, &ms_len) == SH_MB_STOCK_OK);
        CHECK(ms_len == sizeof MAT_CAMP - 1u && ms_bytes && memcmp(ms_bytes, MAT_CAMP, ms_len) == 0);
        if (ms_bytes) HeapFree(GetProcessHeap(), 0, ms_bytes);
        CHECK(sh_archive_box_loaded(SH_ARCHIVE_CAMPAIGN) == 1);
        CHECK(sh_archive_box_loaded(SH_ARCHIVE_SNAP) == 0);
    }

    sh_imgpreview_shutdown();
    rm_tree(root);

    if (g_failures) {
        fprintf(stderr, "archive_index_test: %d failure(s) in %d check(s)\n", g_failures, g_checks);
        return 1;
    }
    printf("archive_index_test: OK (%d checks)\n", g_checks);
    return 0;
}
