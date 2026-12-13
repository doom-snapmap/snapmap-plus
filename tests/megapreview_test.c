/* megapreview_test.c -- compact VMTR metadata, selected-entry Mega2 reads, and the page
 * preparation every decoder call shares. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/backend/megapreview.h"
#include "../src/backend/imgpreview.h"
#include "../src/backend/preview.h"

static int failures;
static int material_image_calls, direct_image_calls;
static unsigned long direct_image_generation;
static char direct_image_name[128];

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        failures++; \
    } \
} while (0)

void backend_log(const char *msg) { (void)msg; }
uintptr_t sig_addr_by_name(const sig_result *results, size_t n, const char *name)
{ (void)results; (void)n; (void)name; return 0; }
const wchar_t *sh_host_dir(void) { return L""; }
int sh_preview_fail(unsigned long generation, const char *reason)
{ (void)generation; (void)reason; return SH_PREVIEW_FAILED; }
int sh_imgpreview_produce(const char *name, unsigned long generation, const char **why)
{ (void)name; (void)generation; material_image_calls++; if (why) *why = "none"; return SH_PREVIEW_FAILED; }
int sh_imgpreview_produce_image(const char *name, unsigned long generation, const char **why)
{
    (void)why;
    direct_image_calls++;
    direct_image_generation = generation;
    _snprintf_s(direct_image_name, sizeof direct_image_name, _TRUNCATE, "%s", name);
    return SH_PREVIEW_PUBLISHED;
}
char *sh_preview_take_request(unsigned long *generation, int *kind)
{ (void)generation; (void)kind; return NULL; }
int sh_preview_publish(unsigned long generation, const unsigned char *rgba, unsigned w, unsigned h)
{ (void)generation; (void)rgba; (void)w; (void)h; return SH_PREVIEW_PUBLISHED; }
int sh_imgpreview_read_record(int kind, const char *name, size_t max_bytes, sh_imgpreview_record *rec,
                              unsigned char **out_bytes, size_t *out_len)
{ (void)kind; (void)name; (void)max_bytes; (void)rec; (void)out_bytes; (void)out_len; return SH_IMGPREVIEW_READ_MISSING; }
/* The worker lends the exporter its virtual-texture reader once the atlas is open (asset_export.c). */
#include "../src/backend/asset_export.h"
#include "../src/backend/vt_channel.h"
static sh_export_vt_fn registered_vt_reader;
void sh_asset_export_set_vt_reader(sh_export_vt_fn fn) { registered_vt_reader = fn; }
static sh_pages_read_fn registered_pages_reader;
void sh_asset_model_set_pages_reader(sh_pages_read_fn fn) { registered_pages_reader = fn; }
static sh_vt_channel_fn registered_vt_channel_reader;
void sh_vt_channel_set_reader(sh_vt_channel_fn fn) { registered_vt_channel_reader = fn; }

#include "../src/backend/bcn.c"
#include "../src/backend/megapreview.c"

static void put_u32(unsigned char *p, unsigned v)
{
    p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16); p[3] = (unsigned char)(v >> 24);
}

static void put_u64(unsigned char *p, unsigned long long v)
{
    for (int i = 0; i < 8; ++i) { p[i] = (unsigned char)v; v >>= 8; }
}

static int write_bytes(const char *path, const void *data, size_t size)
{
    FILE *f = NULL;
    if (fopen_s(&f, path, "wb") != 0 || !f) return 0;
    int ok = fwrite(data, 1, size, f) == size && fclose(f) == 0;
    return ok;
}

static void cleanup_rects(void)
{
    if (g_rectNames) free(g_rectNames);
    else for (int i = 0; i < g_rectCount; ++i) free((void *)g_rects[i].name);
    free(g_rects);
    g_rects = NULL; g_rectNames = NULL;
    g_rectCount = g_rectCap = 0; g_rectNameBytes = 0;
}

static void check_virtualtextures_root(const char *root)
{
    memset(g_shard, 0, sizeof g_shard);
    _snwprintf_s(g_vtDir, sizeof g_vtDir / sizeof g_vtDir[0], _TRUNCATE, L"%hs", root);
    CHECK(megapreview_load_rects() == 1);
    unsigned long long tableBytes = 0;
    int opened = 0;
    for (int n = 1; n <= 16; ++n) {
        shard_t *s = megapreview_shard(n);
        CHECK(s != NULL);
        if (!s) continue;
        opened++;
        tableBytes += (unsigned long long)s->idxCount * 4u +
                      (unsigned long long)s->pageCount * 16u;
    }
    printf("Mega2 metadata stays on disk: %llu table/index bytes across %d shards; "
           "%d VMTR rects retain %llu name bytes plus %llu rect bytes\n",
        tableBytes, opened, g_rectCount, (unsigned long long)g_rectNameBytes,
        (unsigned long long)((size_t)g_rectCap * sizeof *g_rects));
    for (int n = 1; n <= 16; ++n)
        if (g_shard[n].f) { fclose(g_shard[n].f); g_shard[n].f = NULL; }
    cleanup_rects();
}

/* A stand-in for Mega2PageDecode that records what it was handed. */
static unsigned char seen_header[16];
static int seen_tail_zero, seen_out_zero, decoder_calls;
static void fake_decode(const unsigned char *hdr, const unsigned char *payload, void *unused,
                        unsigned char *out)
{
    (void)unused;
    decoder_calls++;
    memcpy(seen_header, hdr, sizeof seen_header);
    seen_tail_zero = payload[32 - 16] == 0 && payload[32 - 16 + PAGE_SLACK - 1] == 0;
    seen_out_zero = out[0] == 0 && out[OUT_SIZE - 1] == 0;
    out[0] = 0xAB;
}
static void faulting_decode(const unsigned char *hdr, const unsigned char *payload, void *unused,
                            unsigned char *out)
{
    (void)hdr; (void)payload; (void)unused; (void)out;
    *(volatile int *)0 = 1;
}

/* Simulates Mega2PageDecode for both:
 *   - hdr[0x0E] & 0x80 (e.g. 0xF3 on DOOM 2016 .pages): writes 1024 Mode-11 BC6H_UF16 bright-red blocks
 *     into out + 0x40000 and leaves planes 0..3 all zero;
 *   - standard VMTR pages: writes distinct PBR channels across physical planes 0, 1, 2. */
static void fake_decode_pbr_and_bc6h(const unsigned char *hdr, const unsigned char *payload, void *unused,
                                     unsigned char *out)
{
    (void)payload; (void)unused;
    decoder_calls++;
    if ((hdr[0x0E] & 0x80u) != 0u) {
        /* Mode 11 (00011) BC6H_UF16: ep0=(1023, 0, 0) bright red HDR, all indices 0.
         * Bits [0..4] = 3, bits [5..14] = 0x3FF -> byte0 = 0xE3, byte1 = 0x7F, rest 0. */
        static const unsigned char red_bc6h[16] = { 0xE3, 0x7F, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
        for (unsigned b = 0; b < 1024u; ++b)
            memcpy(out + 0x40000u + (size_t)b * 16u, red_bc6h, 16u);
        return;
    }
    for (unsigned p = 0; p < 128u * 128u; ++p) {
        out[0x00000u + p * 4u + 0] = 100; /* albedo R */
        out[0x00000u + p * 4u + 1] = 120; /* albedo G */
        out[0x00000u + p * 4u + 2] = 140; /* albedo B */
        out[0x00000u + p * 4u + 3] = 192; /* normal X */

        out[0x10000u + p * 4u + 0] = 50;  /* specular R */
        out[0x10000u + p * 4u + 1] = 60;  /* specular G */
        out[0x10000u + p * 4u + 2] = 70;  /* specular B */
        out[0x10000u + p * 4u + 3] = 64;  /* normal Y */

        out[0x20000u + p * 4u + 0] = 210; /* emissive mask */
        out[0x20000u + p * 4u + 1] = 0;
        out[0x20000u + p * 4u + 2] = 255;
        out[0x20000u + p * 4u + 3] = 180; /* smoothness */
    }
}

static void check_page_preparation(void)
{
    unsigned char *page = (unsigned char *)malloc(PAGE_MAX + PAGE_SLACK);
    unsigned char *out = (unsigned char *)malloc(OUT_SIZE);
    unsigned long fault = 0;
    CHECK(page && out);
    if (!page || !out) { free(page); free(out); return; }

    /* The stored header carries its five stream lengths big-endian; the decoder reads them
     * native, as the engine's page job hands them over. */
    static const unsigned char stored[16] = { 0x1E, 0x1E, 0x1E, 0x0C, 0x2A, 0xE5, 0x24, 0x43,
                                              0x2B, 0x06, 0x04, 0xE6, 0x00, 0x10, 0x60, 0x00 };
    unsigned char h[16];
    memcpy(h, stored, sizeof h);
    sh_mega2_swap_page_header(h);
    CHECK(h[4] == 0xE5 && h[5] == 0x2A && h[0xC] == 0x10 && h[0xD] == 0x00);
    CHECK(h[0] == 0x1E && h[3] == 0x0C && h[0xE] == 0x60 && h[0xF] == 0x00);
    sh_mega2_swap_page_header(h);
    CHECK(memcmp(h, stored, sizeof h) == 0);

    g_decode = NULL;
    memcpy(page, stored, sizeof stored);
    CHECK(sh_mega2_decode_page(page, 32, out, &fault) == 0);

    g_decode = fake_decode;
    memset(page, 0xCC, PAGE_MAX + PAGE_SLACK);
    memset(out, 0xCC, OUT_SIZE);
    memcpy(page, stored, sizeof stored);
    CHECK(sh_mega2_decode_page(page, 16, out, &fault) == 0);       /* no payload at all */
    CHECK(sh_mega2_decode_page(page, PAGE_MAX + 1, out, &fault) == 0);
    CHECK(decoder_calls == 0);
    CHECK(sh_mega2_decode_page(page, 32, out, &fault) == 1);
    CHECK(decoder_calls == 1);
    CHECK(seen_header[4] == 0xE5 && seen_header[5] == 0x2A);
    CHECK(seen_tail_zero && seen_out_zero && out[0] == 0xAB);

    g_decode = faulting_decode;
    memcpy(page, stored, sizeof stored);
    CHECK(sh_mega2_decode_page(page, 32, out, &fault) == -1);
    CHECK(fault == EXCEPTION_ACCESS_VIOLATION);
    g_decode = NULL;
    free(page);
    free(out);
}

int main(int argc, char **argv)
{
    check_page_preparation();
    char tempPath[MAX_PATH], tempDir[MAX_PATH], vmtr[MAX_PATH], shardPath[MAX_PATH];
    CHECK(megapreview_service_request("textures/overlap", 77, SH_ASSET_IMAGE, NULL) ==
          SH_PREVIEW_PUBLISHED);
    CHECK(direct_image_calls == 1 && material_image_calls == 0);
    CHECK(direct_image_generation == 77);
    CHECK(strcmp(direct_image_name, "textures/overlap") == 0);
    CHECK(g_rects == NULL && g_out == NULL && g_page == NULL);

    /* The exporter's reader: lent only by an installed worker with an atlas; without one a material answers "not
     * an atlas material" (0) and nothing is allocated. */
    {
        unsigned char *rgba = (unsigned char *)1;
        unsigned w = 9, h = 9;
        CHECK(registered_vt_reader == NULL);
        CHECK(megapreview_extract("materials/none", 0, &rgba, &w, &h) == 0);
        CHECK(rgba == NULL && w == 0 && h == 0);
        CHECK(g_out == NULL && g_page == NULL);
    }

    CHECK(GetTempPathA(MAX_PATH, tempPath) > 0);
    /* A folder of this process's own: a temp file name deleted and made a folder can be taken by a suite running
     * beside this one between the delete and the create. */
    {
        int made = 0;
        for (unsigned attempt = 0; attempt < 64u && !made; ++attempt) {
            _snprintf_s(tempDir, sizeof tempDir, _TRUNCATE, "%ssmp_megapreview_%lu_%lu_%u", tempPath,
                        (unsigned long)GetCurrentProcessId(), (unsigned long)GetTickCount(), attempt);
            made = CreateDirectoryA(tempDir, NULL) != 0;
        }
        CHECK(made);
        if (!made) return 1;   /* nothing below can run without its folder */
    }
    _snwprintf_s(g_vtDir, sizeof g_vtDir / sizeof g_vtDir[0], _TRUNCATE, L"%hs", tempDir);

    _snprintf_s(vmtr, sizeof vmtr, _TRUNCATE, "%s\\catalog.vmtr", tempDir);
    static const char rows[] =
        "1 2 120 240 0 0 0 \"materials/one\"\r\n"
        "3 4 360 480 0 0 0 \"materials/a_name_that_uses_only_its_real_bytes\"\r\n";
    CHECK(write_bytes(vmtr, rows, sizeof rows - 1u));
    CHECK(megapreview_load_rects() == 1);
    CHECK(g_rectCount == 2 && g_rectCap == 2);
    CHECK(g_rectNames != NULL);
    CHECK(g_rectNameBytes == strlen("materials/one") + 1u +
                             strlen("materials/a_name_that_uses_only_its_real_bytes") + 1u);
    CHECK(g_rectNameBytes < (size_t)g_rectCount * 192u);
    CHECK(strcmp(g_rects[0].name, "materials/one") == 0);
    CHECK(g_rects[1].x == 3 && g_rects[1].y == 4 &&
          g_rects[1].w == 360 && g_rects[1].h == 480);
    CHECK(g_out == NULL && g_page == NULL);
    CHECK(megapreview_alloc_scratch() == 1);
    CHECK(g_out != NULL && g_page != NULL);
    for (int L = 0; L < MAX_LEVELS; ++L) CHECK(g_levelTmp[L] != NULL);
    megapreview_free_scratch();
    CHECK(g_out == NULL && g_page == NULL);

    unsigned char file[0x220] = {0};
    const unsigned tableOff = 0x180, indexOff = 0x1A0, payloadOff = 0x1C0;
    put_u32(file + 0x00, 0xA63FBB21u);
    put_u32(file + 0x04, 2u);
    put_u64(file + 0x38, tableOff);
    put_u64(file + 0x40, indexOff);
    put_u32(file + 0x48, 2u);
    put_u32(file + 0x4C, 3u);
    put_u64(file + tableOff, payloadOff);
    put_u64(file + tableOff + 8, 32u);
    put_u32(file + indexOff, 0u);
    put_u32(file + indexOff + 4, 0xFFFFFFFFu);
    put_u32(file + indexOff + 8, 5u);
    memset(file + payloadOff, 0x5A, 32u);
    _snprintf_s(shardPath, sizeof shardPath, _TRUNCATE, "%s\\_vmtr_sq1.mega2", tempDir);
    CHECK(write_bytes(shardPath, file, sizeof file));

    shard_t *s = megapreview_shard(1);
    CHECK(s != NULL && s->f != NULL);
    CHECK(sizeof *s <= 64u);
    if (s) {
        unsigned long long off = 0, size = 0;
        CHECK(s->indexOff == indexOff && s->tableOff == tableOff);
        CHECK(s->idxCount == 3 && s->pageCount == 2);
        CHECK(megapreview_page_entry(s, 0, &off, &size) == 1);
        CHECK(off == payloadOff && size == 32u);
        CHECK(megapreview_page_entry(s, 1, &off, &size) == 0);
        CHECK(megapreview_page_entry(s, 2, &off, &size) == 0);
        CHECK(megapreview_page_entry(s, 3, &off, &size) == 0);
        fclose(s->f); s->f = NULL;
    }

    /* Synthetic .pages v3 quadtree: 4x4 pages (numLevels=3, diskOffsetScale=5). */
    {
        char stem[128] = "";
        static const char good_decl[] = "{\n\tlandPageFile \"maps/modules/palettes/mega_blessed/mega\"\n}\n";
        static const char bad_decl[] = "{\n\tlandPageFile \"../escape\"\n}\n";
        CHECK(sh_megapreview_decl_pages_stem(good_decl, sizeof good_decl - 1u, stem, sizeof stem) == 1);
        CHECK(strcmp(stem, "maps/modules/palettes/mega_blessed/mega") == 0);
        CHECK(sh_megapreview_decl_pages_stem(bad_decl, sizeof bad_decl - 1u, stem, sizeof stem) == 0);

        /* Layout with diskOffsetScale = 8 (0x50 = 10*8; raw node 0x50028 = 40965*8 fits in u16). */
        const unsigned sc = 8u;
        const unsigned off_root = 0x50u;
        const unsigned sz_comp  = 0x50u;     /* 0x28 node hdr + 0x28 payload = 80 = 10*8 */
        const unsigned off_l1_0 = off_root + sz_comp;      /* 0xA0 */
        const unsigned off_l1_3 = off_l1_0 + sz_comp;      /* 0xF0 */
        const unsigned sz_raw   = 0x50028u;                /* 0x28 node hdr + 0x50000 raw = 40965*8 */
        const unsigned off_l0_2 = off_l1_3 + sz_raw;       /* 0x50118 */
        const unsigned total_sz = off_l0_2 + sz_comp;
        unsigned char *pbuf = (unsigned char *)calloc(total_sz, 1);
        CHECK(pbuf != NULL);
        if (pbuf) {
            put_u32(pbuf + 0x00, 0x77339906u);
            put_u32(pbuf + 0x04, 3u);
            put_u32(pbuf + 0x0C, 4u);
            pbuf[0x14] = 3; /* numLevels = 3 */
            put_u32(pbuf + 0x18, 21u);
            put_u32(pbuf + 0x1C, sc);
            put_u64(pbuf + 0x20, total_sz);
            /* dummyRoot at 0x28 */
            put_u32(pbuf + 0x28 + 0x00, 0xCABFED06u);
            put_u32(pbuf + 0x28 + 0x08, off_root / sc);
            pbuf[0x28 + 0x18] = (unsigned char)(sz_comp / sc);

            /* L2 root (0,0) */
            unsigned char *n = pbuf + off_root;
            put_u32(n + 0x00, 0xCABFED06u); put_u32(n + 0x04, 4u);
            put_u32(n + 0x08 + 0, off_l1_0 / sc);
            put_u32(n + 0x08 + 12, off_l1_3 / sc);
            n[0x18 + 0] = (unsigned char)(sz_comp / sc);
            n[0x18 + 6] = (unsigned char)((sz_raw / sc) & 0xFF);
            n[0x18 + 7] = (unsigned char)((sz_raw / sc) >> 8);
            n[0x24] = 2;
            n[0x28 + 4] = 0x12; n[0x28 + 5] = 0x34; /* big-endian u16 */

            /* L1 (0,0) -> child[2] = L0(0,1) */
            n = pbuf + off_l1_0;
            put_u32(n + 0x00, 0xCABFED06u); put_u32(n + 0x04, 4u);
            put_u32(n + 0x08 + 8, off_l0_2 / sc);
            n[0x18 + 4] = (unsigned char)(sz_comp / sc);
            n[0x24] = 1;
            n[0x28 + 4] = 0xAA; n[0x28 + 5] = 0xBB;

            /* L1 (1,1) raw uncompressed plane 0 filled with 0x77 */
            n = pbuf + off_l1_3;
            put_u32(n + 0x00, 0xCABFED06u); put_u32(n + 0x04, 1u);
            n[0x20] = 1; n[0x22] = 1; n[0x24] = 1;
            memset(n + 0x28, 0x77, 0x10000u);

            /* L0 (0,1) compressed */
            n = pbuf + off_l0_2;
            put_u32(n + 0x00, 0xCABFED06u); put_u32(n + 0x04, 4u);
            n[0x20] = 0; n[0x22] = 1; n[0x24] = 0;
            n[0x28 + 4] = 0x55; n[0x28 + 5] = 0x66;

            char ppath[MAX_PATH];
            _snprintf_s(ppath, sizeof ppath, _TRUNCATE, "%s\\test_map.pages", tempDir);
            CHECK(write_bytes(ppath, pbuf, total_sz));
            free(pbuf);

            g_decode = fake_decode;
            g_atlas = 1;
            sh_pages_info pi = {0, 0};
            CHECK(megapreview_read_pages("test_map", 0, NULL, 0, 0, NULL, &pi) == 1);
            CHECK(pi.pages_wide == 4u && pi.num_levels == 3u);

            unsigned char *tiles = (unsigned char *)calloc(3, 128u * 128u * 4u);
            CHECK(tiles != NULL);
            if (tiles) {
                /* 1) exact L0 (0,1) compressed, 2) missing L0 (0,0) -> ancestor L1 (0,0), 3) exact L1 (1,1) raw */
                uint32_t pairs0[4] = { 0, 1,  0, 0 };
                decoder_calls = 0;
                CHECK(megapreview_read_pages("test_map", 0, pairs0, 2, 0, tiles, &pi) == 2);
                CHECK(decoder_calls == 2);
                sh_pages_tile *batch = calloc(2, sizeof *batch);
                decoder_calls = 0;
                CHECK(megapreview_read_pages("test_map", 0, pairs0, 2, SH_PAGES_SURFACE, (unsigned char *)batch, &pi) == 2);
                CHECK(decoder_calls == 2 && pi.has_pbr && batch && batch[0].plane[0][0] == 0xAB);
                free(batch);
                CHECK(tiles[0] == 0xAB && tiles[3] == 0xFF);
                /* Ancestor fallback also sets alpha 0xFF */
                CHECK(tiles[128u * 128u * 4u + 3] == 0xFF);

                uint32_t pair1[2] = { 1, 1 };
                decoder_calls = 0;
                CHECK(megapreview_read_pages("test_map", 1, pair1, 1, 0, tiles, &pi) == 1);
                CHECK(decoder_calls == 0); /* raw format=1 skips Mega2PageDecode */
                CHECK(tiles[0] == 0x77 && tiles[3] == 0xFF);
                free(tiles);
            }

            AcquireSRWLockExclusive(&g_lock);
            CHECK(megapreview_alloc_scratch() == 1);
            CHECK(megapreview_produce_pages("maps/test/mega.decl", "test_map", 42) == SH_PREVIEW_PUBLISHED);
            pages_close_all_locked();
            megapreview_free_scratch();
            ReleaseSRWLockExclusive(&g_lock);
            g_decode = NULL;
            g_atlas = 0;
            CHECK(DeleteFileA(ppath) != 0);
        }

        /* Real DOOM 2016 .pages format: page[0x0E] == 0xF3 (bit 7 set) stores 0x4000 bytes of 128x128
         * BC6H_UF16 at out + 0x40000 while leaving planes 0..3 zero. Verify pages_decode_tile_ex_locked,
         * megapreview_read_pages, megapreview_produce_pages, and megapreview_read_vt_channel decode
         * non-black BC6H pixels instead of zeros. */
        {
            const unsigned sc = 8u;
            const unsigned off_root = 0x50u;
            const unsigned sz_comp  = 0x50u;
            const unsigned total_sz = off_root + sz_comp;
            unsigned char *pbuf = (unsigned char *)calloc(total_sz, 1);
            CHECK(pbuf != NULL);
            if (pbuf) {
                put_u32(pbuf + 0x00, 0x77339906u);
                put_u32(pbuf + 0x04, 3u);
                put_u32(pbuf + 0x0C, 1u);
                pbuf[0x14] = 1; /* 1x1 page at L0 */
                put_u32(pbuf + 0x18, 1u);
                put_u32(pbuf + 0x1C, sc);
                put_u64(pbuf + 0x20, total_sz);
                put_u32(pbuf + 0x28 + 0x00, 0xCABFED06u);
                put_u32(pbuf + 0x28 + 0x08, off_root / sc);
                pbuf[0x28 + 0x18] = (unsigned char)(sz_comp / sc);

                unsigned char *n = pbuf + off_root;
                put_u32(n + 0x00, 0xCABFED06u);
                put_u32(n + 0x04, 4u);
                n[0x24] = 0;
                n[0x28 + 0x0E] = 0xF3u; /* bit 7 set: BC6H_UF16 in plane 4 */

                char ppath[MAX_PATH];
                _snprintf_s(ppath, sizeof ppath, _TRUNCATE, "%s\\test_bc6h.pages", tempDir);
                CHECK(write_bytes(ppath, pbuf, total_sz));
                free(pbuf);

                g_decode = fake_decode_pbr_and_bc6h;
                g_atlas = 1;
                unsigned char *tile = (unsigned char *)calloc(1, 128u * 128u * 4u);
                CHECK(tile != NULL);
                if (tile) {
                    uint32_t pair[2] = { 0, 0 };
                    sh_pages_info pi = {0, 0};
                    CHECK(megapreview_read_pages("test_bc6h", 0, pair, 1, 0, tile, &pi) == 1);
                    sh_pages_tile *batch = calloc(1, sizeof *batch);
                    CHECK(megapreview_read_pages("test_bc6h", 0, pair, 1, SH_PAGES_SURFACE, (unsigned char *)batch, &pi) == 1);
                    CHECK(!pi.has_pbr && batch && batch->plane[0][0] >= 250 && batch->plane[0][3] == 128 && batch->plane[1][3] == 128);
                    free(batch);
                    CHECK(tile[0] >= 250 && tile[1] == 0 && tile[2] == 0 && tile[3] == 255);
                    free(tile);
                }

                sh_vt_channel_info vti;
                CHECK(megapreview_read_vt_channel(NULL, "test_bc6h", SH_VT_PLANE_ALBEDO, 0, NULL, NULL, NULL, &vti) == 1);
                CHECK(vti.available == 1 && vti.is_pages == 1 && vti.rect[2] == 120 && vti.rect[3] == 120);
                unsigned char *rgba = NULL;
                unsigned vw = 0, vh = 0;
                CHECK(megapreview_read_vt_channel(NULL, "test_bc6h", SH_VT_PLANE_ALBEDO, 128, &rgba, &vw, &vh, &vti) == 1);
                CHECK(rgba != NULL && vw == 120 && vh == 120);
                if (rgba) {
                    CHECK(rgba[0] >= 250 && rgba[1] == 0 && rgba[2] == 0 && rgba[3] == 255);
                    free(rgba);
                }

                CHECK(megapreview_read_vt_channel(NULL, "test_bc6h", SH_VT_PLANE_NORMAL, 128, &rgba, &vw, &vh, &vti) == 0);
                CHECK(!rgba);
                AcquireSRWLockExclusive(&g_lock);
                pages_close_all_locked();
                megapreview_free_scratch();
                ReleaseSRWLockExclusive(&g_lock);
                g_decode = NULL;
                g_atlas = 0;
                CHECK(DeleteFileA(ppath) != 0);
            }
        }
    }

    /* Multi-plane VMTR PBR channel decoding via megapreview_read_vt_channel (planes 0..4). */
    {
        memset(g_shard, 0, sizeof g_shard);
        g_decode = fake_decode_pbr_and_bc6h;
        g_atlas = 1;
        sh_vt_channel_info vti;
        CHECK(megapreview_read_vt_channel("materials/one", NULL, SH_VT_PLANE_ALBEDO, 0, NULL, NULL, NULL, &vti) == 1);
        CHECK(vti.available == 1 && vti.is_pages == 0 && vti.rect[0] == 1 && vti.rect[1] == 2 &&
              vti.rect[2] == 120 && vti.rect[3] == 240);

        unsigned char *rgba = NULL;
        unsigned vw = 0, vh = 0;
        /* Plane 0: albedo */
        CHECK(megapreview_read_vt_channel("materials/one", NULL, SH_VT_PLANE_ALBEDO, 256, &rgba, &vw, &vh, &vti) == 1);
        CHECK(rgba && vw == 120 && vh == 240 && rgba[0] == 100 && rgba[1] == 120 && rgba[2] == 140 && rgba[3] == 255);
        free(rgba); rgba = NULL;
        /* Plane 1: normal (nx from p0.A=192, ny from p1.A=64, nz reconstructed ~217) */
        CHECK(megapreview_read_vt_channel("materials/one", NULL, SH_VT_PLANE_NORMAL, 256, &rgba, &vw, &vh, &vti) == 1);
        CHECK(rgba && rgba[0] == 192 && rgba[1] == 64 && rgba[2] >= 214 && rgba[2] <= 220 && rgba[3] == 255);
        free(rgba); rgba = NULL;
        /* Plane 2: specular */
        CHECK(megapreview_read_vt_channel("materials/one", NULL, SH_VT_PLANE_SPECULAR, 256, &rgba, &vw, &vh, &vti) == 1);
        CHECK(rgba && rgba[0] == 50 && rgba[1] == 60 && rgba[2] == 70 && rgba[3] == 255);
        free(rgba); rgba = NULL;
        /* Plane 3: smoothness (grayscale from p2.A=180) */
        CHECK(megapreview_read_vt_channel("materials/one", NULL, SH_VT_PLANE_SMOOTHNESS, 256, &rgba, &vw, &vh, &vti) == 1);
        CHECK(rgba && rgba[0] == 180 && rgba[1] == 180 && rgba[2] == 180 && rgba[3] == 255);
        free(rgba); rgba = NULL;
        /* Plane 4: emissive (grayscale from p2.R=210) */
        CHECK(megapreview_read_vt_channel("materials/one", NULL, SH_VT_PLANE_EMISSIVE, 256, &rgba, &vw, &vh, &vti) == 1);
        CHECK(rgba && rgba[0] == 210 && rgba[1] == 210 && rgba[2] == 210 && rgba[3] == 255);
        free(rgba); rgba = NULL;

        AcquireSRWLockExclusive(&g_lock);
        for (int n = 1; n <= 16; ++n) if (g_shard[n].f) { fclose(g_shard[n].f); g_shard[n].f = NULL; }
        megapreview_free_scratch();
        ReleaseSRWLockExclusive(&g_lock);
        g_decode = NULL;
        g_atlas = 0;
    }

    cleanup_rects();
    CHECK(DeleteFileA(shardPath) != 0);
    CHECK(DeleteFileA(vmtr) != 0);
    CHECK(RemoveDirectoryA(tempDir) != 0);

    for (int i = 1; i < argc; ++i)
        if (strcmp(argv[i], "--virtualtextures-root") == 0 && i + 1 < argc)
            check_virtualtextures_root(argv[++i]);

    if (failures) {
        fprintf(stderr, "%d megatexture IO test(s) failed\n", failures);
        return 1;
    }
    puts("megapreview tests passed");
    return 0;
}
