/* modvt_test.c -- a mod's own lit virtual-texture board (modvt.c, pure half).
 *
 *   modvt_test.exe [<DOOMx64vk.exe> [<DOOMx64.exe>]]
 *
 * Bundles are built by the real builder and admitted by the real serving
 * index; the engine is a fake 32-slot record table with record memory, a fake
 * material-format cache and a fake parameter set. Checked: the member path
 * rule, which boards register (one record per board, several per mod), each
 * pointed at the material-format cache, rescan idempotence, release only at
 * the frame boundary (pending before), a changed build, a full table (stock
 * records and record 31 untouched, one line, one player notice), a name
 * another record holds, a record the engine took back, a cache that cannot be
 * adopted, the lookup returning a board for its own name only, the binder
 * addition on board materials (two boards at once), a stock material's
 * parameters and record 1 byte-identical with and without boards, and earlier
 * materials bound again when a board returns. With executables: the four
 * signatures resolve at their recorded RVAs on each, and everything modvt.c
 * decodes from them matches the recorded addresses and the signatures it is
 * checked against. */
#define WIN32_LEAN_AND_MEAN
#include "cache_paths.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/backend/modbundle.h"
#include "../src/backend/modserve.h"
#include "../src/backend/modvt.h"
#include "../src/backend/modmaterial.h"
#include "../src/backend/modvt_header.h"
#include "../src/backend/modvt_resident.h"
#include "../src/backend/signatures.h"
#include "../src/backend/host_image.h"
#include "mod_test_util.h"

static int g_failed, g_checks;
#define CHECK(expr) do {                                                         \
    g_checks++;                                                                  \
    if (!(expr)) {                                                               \
        fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
        g_failed++;                                                              \
    }                                                                            \
} while (0)

/* ------------------------------------------------------------------ log capture */

static char g_log[64][1024];
static int g_nlog;
static int g_echo_log;

void backend_log(const char *line)
{
    if (g_nlog < 64) strncpy_s(g_log[g_nlog++], sizeof g_log[0], line, _TRUNCATE);
    if (g_echo_log) printf("    | %s\n", line);
}

static int log_count(const char *needle)
{
    int i, n = 0;
    for (i = 0; i < g_nlog; ++i) n += strstr(g_log[i], needle) != NULL;
    return n;
}

/* ------------------------------------------------------------------ fake engine */

#define REC_BYTES 0x420

typedef struct fake {
    int ready;
    char name[SH_MODVT_SLOTS][HO_TEXT];
    char path[SH_MODVT_SLOTS][HO_TEXT];
    uint8_t rec[SH_MODVT_SLOTS][REC_BYTES];
    int cache_vmtr[4], cache_unique_vmtrs[4];     /* first int: the cache's flavor */
    uint8_t ptimage[SH_MODVT_SLOTS][8];           /* stands for each record's page-table image */
    int sets, releases, refuse_set, adopts, refuse_adopt, rebinds, notices;
    char notice[256];
} fake;

static int f_ready(void *c) { return ((fake *)c)->ready; }
static int f_find(void *c, const char *name)
{
    fake *f = (fake *)c;
    int k;
    for (k = 1; k < SH_MODVT_SLOTS; ++k) if (f->name[k][0] && !strcmp(f->name[k], name)) return k;
    return -1;
}
static int f_is_free(void *c, int k) { fake *f = (fake *)c; return !f->name[k][0] && !f->path[k][0]; }
static void *f_record(void *c, int k) { return ((fake *)c)->rec[k]; }
static void put_ptr(uint8_t *at, void *p) { memcpy(at, &p, sizeof p); }
static void *get_ptr(const uint8_t *at) { void *p; memcpy(&p, at, sizeof p); return p; }
static int f_set(void *c, int k, const char *name, const char *path)
{
    fake *f = (fake *)c;
    f->sets++;
    if (k < 1 || k > 30 || f->name[k][0]) { printf("    fake: set_source on a used or forbidden record %d\n", k); return -1; }
    if (f->refuse_set) return 0;   /* the engine clears a record whose open fails */
    strcpy_s(f->name[k], sizeof f->name[k], name);
    strcpy_s(f->path[k], sizeof f->path[k], path);
    /* SetSource with flavor 2: the UniqueVmtrs cache, a page-table image, the source index. */
    memset(f->rec[k], 0, REC_BYTES);
    *(int *)(f->rec[k] + SH_VT_REC_TYPE) = 2;
    *(int *)(f->rec[k] + SH_VT_REC_SOURCE) = k;
    put_ptr(f->rec[k] + SH_VT_REC_CACHE, f->cache_unique_vmtrs);
    put_ptr(f->rec[k] + SH_VT_REC_PTIMAGE, f->ptimage[k]);
    return 1;
}
static int f_adopt(void *c, int k)
{
    fake *f = (fake *)c;
    int *cache = (int *)get_ptr(f->rec[1] + SH_VT_REC_CACHE);
    f->adopts++;
    if (f->refuse_adopt || !cache || cache[0] != 0 || k < 2) return 0;
    put_ptr(f->rec[k] + SH_VT_REC_CACHE, cache);
    return 1;
}
static int f_release(void *c, int k)
{
    fake *f = (fake *)c;
    f->releases++;
    f->name[k][0] = 0;
    f->path[k][0] = 0;
    memset(f->rec[k], 0, REC_BYTES);
    return 1;
}
static void f_notice(void *c, const char *text)
{
    fake *f = (fake *)c;
    f->notices++;
    strcpy_s(f->notice, sizeof f->notice, text);
}

/* ---- the fake material and binder: a parameter set of 16-byte slots by handle */

#define PARMS 8
enum { H_FEEDBACK_U = 1, H_PAGETABLE_U, H_PHYS_U, H_VMTR_FEEDBACK, H_VMTR_PAGETABLE };
typedef struct fake_material {
    uint8_t head[SH_VT_MAT_PARMS];
    uint8_t parms[PARMS][16];
    int record;
    const char *landpage;
} fake_material;

static float *b_feedback(void *rec, float *out)
{
    out[0] = (float)*(int *)((uint8_t *)rec + SH_VT_REC_SOURCE);
    out[1] = 2048.0f;
    out[2] = 120.0f * 2048.0f;
    out[3] = 16.0f;
    return out;
}
static void b_vec4(void *parms, void *handle, const float *v) { memcpy((uint8_t *)parms + 16 * (size_t)handle, v, 16); }
static void b_tex(void *parms, void *handle, void *image)
{
    memset((uint8_t *)parms + 16 * (size_t)handle, 0, 16);
    memcpy((uint8_t *)parms + 16 * (size_t)handle, &image, sizeof image);
}
static const sh_modvt_bind_ops g_bops = { b_feedback, b_vec4, b_tex, (void *)(uintptr_t)H_VMTR_FEEDBACK,
                                          (void *)(uintptr_t)H_VMTR_PAGETABLE };

/* The engine binder's own writes (the unprefixed names lit programs never
 * read), then the detour's addition. */
static void fake_binder(void *parms, void *rec)
{
    float w[4];
    b_vec4(parms, (void *)(uintptr_t)H_FEEDBACK_U, b_feedback(rec, w));
    b_tex(parms, (void *)(uintptr_t)H_PAGETABLE_U, get_ptr((uint8_t *)rec + SH_VT_REC_PTIMAGE));
    b_tex(parms, (void *)(uintptr_t)H_PHYS_U, get_ptr((uint8_t *)rec + SH_VT_REC_CACHE));
    (void)sh_modvt_bind_board(parms, rec, &g_bops);
}

/* The material parse: the record whose name equals the landpagefile. */
static void fake_parse(fake *f, fake_material *m, const char *landpage)
{
    int k = f_find(f, landpage);
    memset(m, 0, sizeof *m);
    m->landpage = landpage;
    m->record = k < 0 ? 1 : k;
    fake_binder(m->parms, f->rec[m->record]);
}

static int f_rebind(void *c, void *material, int k, const char *name)
{
    fake *f = (fake *)c;
    fake_material *m = (fake_material *)material;
    if (strcmp(m->landpage, name)) return 0;
    f->rebinds++;
    m->record = k;
    memset(m->parms, 0, sizeof m->parms);
    fake_binder(m->parms, f->rec[k]);
    return 1;
}

static void fake_init(fake *f)
{
    memset(f, 0, sizeof *f);
    f->ready = 1;
    f->cache_vmtr[0] = 0;
    f->cache_unique_vmtrs[0] = 2;
    strcpy_s(f->name[1], sizeof f->name[1], "_vmtr");
    strcpy_s(f->path[1], sizeof f->path[1], "virtualtextures/_vmtr.pages");
    *(int *)(f->rec[1] + SH_VT_REC_TYPE) = 2;
    *(int *)(f->rec[1] + SH_VT_REC_SOURCE) = 1;
    put_ptr(f->rec[1] + SH_VT_REC_CACHE, f->cache_vmtr);
    put_ptr(f->rec[1] + SH_VT_REC_PTIMAGE, f->ptimage[1]);
    strcpy_s(f->name[2], sizeof f->name[2], "maps/game/sp/shell/shell");      /* the hub's unique family */
    strcpy_s(f->path[2], sizeof f->path[2], "virtualtextures/maps/game/sp/shell/shell.pages");
    *(int *)(f->rec[2] + SH_VT_REC_TYPE) = 1;
    strcpy_s(f->name[3], sizeof f->name[3], "maps/modules/palettes/mega_blessed/mega");
    strcpy_s(f->path[3], sizeof f->path[3], "virtualtextures/maps/modules/palettes/mega_blessed/mega.pages");
    *(int *)(f->rec[3] + SH_VT_REC_TYPE) = 1;
    *(int *)(f->rec[3] + SH_VT_REC_SOURCE) = 3;
    put_ptr(f->rec[3] + SH_VT_REC_CACHE, f->cache_unique_vmtrs);
    put_ptr(f->rec[3] + SH_VT_REC_PTIMAGE, f->ptimage[3]);
}

/* ------------------------------------------------------------------ helpers */

static int sync_index(fake *f, const char *phase, int release_now, sh_modvt_result *res)
{
    sh_modvt_family *fams = NULL;
    sh_modvt_ops ops = { f, f_ready, f_find, f_is_free, f_set, f_adopt, f_release, f_record, f_rebind, f_notice };
    int n = sh_modvt_collect(&fams), r;
    r = sh_modvt_sync(fams, n, &ops, phase, release_now, res);
    free(fams);
    return r;
}

static int stock_exists(void *ctx, const char *request) { (void)ctx; return strstr(request, "mods/") == NULL; }

static int build_folder(const char *folder, char *hash_out)
{
    sh_mb_resolver r = { stock_exists, NULL };
    sh_mb_bundle b;
    char cause[HO_TEXT];
    int ok = sh_mb_build(folder, NULL, &r, &b) == 1 && b.errors == 0 && HO(cause, sh_mb_write(&b, folder, HO_P(0))) == 1;
    if (!ok) printf("    build %s: %u error(s): %s\n", folder, b.errors, b.errors ? sh_mb_first_cause(&b) : "");
    if (hash_out) strcpy_s(hash_out, 65, b.hash);
    sh_mb_free(&b);
    return ok;
}

static const char *build_cause(const char *folder, char *cause, size_t cap)
{
    sh_mb_resolver r = { stock_exists, NULL };
    sh_mb_bundle b;
    sh_mb_build(folder, NULL, &r, &b);
    strcpy_s(cause, cap, b.errors ? sh_mb_first_cause(&b) : "");
    sh_mb_free(&b);
    return cause;
}

static void put_mod(const char *folder, const char *id)
{
    char json[256];
    /* The block the store's scan writes for a fresh folder: the salt alone. */
    _snprintf_s(json, sizeof json, _TRUNCATE,
                "{\"name\":\"%s\",\"author\":\"t\",\"snapmap-plus\":{\"format\":2,\"salt\":\"%s\"}}", id, id);
    mt_write(folder, "mod.json", json);
}

static int g_listener_calls;
static void listener(void) { g_listener_calls++; }

/* ------------------------------------------------------------------ cases */

static void member_rule(void)
{
    char fam[HO_TEXT];
    int m = 0;
    printf("-- the member path rule\n");
    CHECK(HO(fam, sh_mb_vt_member("virtualtextures/mods/rctest00/fam_sq1.mega2", HO_P(0), &m)) == 1 &&
          !strcmp(fam, "mods/rctest00/fam") && m == 1);
    CHECK(HO(fam, sh_mb_vt_member("virtualtextures/mods/alexpink/skin/body_sq16.mega2", HO_P(0), &m)) == 1 &&
          !strcmp(fam, "mods/alexpink/skin/body") && m == 16);
    CHECK(sh_mb_vt_member("VirtualTextures/Mods/rctest00/Fam_SQ3.MEGA2", NULL, &m) == 1 && m == 3);
    CHECK(!sh_mb_vt_member("virtualtextures/mods/rctest00/fam_sq17.mega2", NULL, NULL));
    CHECK(!sh_mb_vt_member("virtualtextures/mods/rctest00/fam_sq0.mega2", NULL, NULL));
    CHECK(!sh_mb_vt_member("virtualtextures/mods/rctest00/fam_sq01.mega2", NULL, NULL));
    CHECK(!sh_mb_vt_member("virtualtextures/mods/rctest00/fam.mega2", NULL, NULL));
    CHECK(!sh_mb_vt_member("virtualtextures/mods/rctest00/_sq1.mega2", NULL, NULL));
    CHECK(!sh_mb_vt_member("virtualtextures/mods/rctest00/fam_q1.mega2", NULL, NULL));
    CHECK(!sh_mb_vt_member("virtualtextures/mods/fam_sq1.mega2", NULL, NULL));
    CHECK(!sh_mb_vt_member("virtualtextures/_vmtr_sq1.mega2", NULL, NULL));
    CHECK(!sh_mb_vt_member("virtualtextures/mods/rctest00/my_vmtr_sq1.mega2", NULL, NULL));
    CHECK(!sh_mb_vt_member("virtualtextures/mods/rctest00/fam_sq1.pages", NULL, NULL));
    CHECK(!sh_mb_vt_member("models/mods/rctest00/fam_sq1.mega2", NULL, NULL));
    CHECK(sh_mb_extension_allowed("virtualtextures/mods/rctest00/fam_sq2.mega2"));
    CHECK(!sh_mb_extension_allowed("models/mods/rctest00/fam_sq2.mega2"));
    CHECK(!sh_mb_extension_allowed("virtualtextures/mods/rctest00/fam.pages"));
}

static void decode_helpers(void)
{
    /* SetSource +0x50 (VK) and +0x4E (GL): LEA RCX,[sys]; CALL sync; MOV RCX,RSI; CALL Release. */
    static const unsigned char vk[] = { 0x48, 0x89, 0xF1, 0x48, 0x8D, 0x0D, 0xB9, 0x5C, 0xE8, 0x04, 0xE8, 0x64, 0xAD,
                                        0xF8, 0xFF, 0x48, 0x8B, 0xCE, 0xE8, 0xEC, 0xE7, 0xFF, 0xFF, 0x48, 0x8D };
    static const unsigned char gl[] = { 0x48, 0x8D, 0x0D, 0x3B, 0xA4, 0x78, 0x03, 0xE8, 0x86, 0xAB, 0xF8, 0xFF, 0x48,
                                        0x8B, 0xCE, 0xE8, 0x6E, 0xE7, 0xFF, 0xFF };
    /* VirtualTextureForMaterial +0x61 (VK) / +0x81 (GL): MOV RAX,[R13+table+8]; JMP. */
    static const unsigned char tvk[] = { 0x75, 0x0C, 0x49, 0x8B, 0x85, 0x08, 0x8B, 0x00, 0x00, 0xE9, 0x38, 0x01 };
    static const unsigned char tgl[] = { 0x49, 0x8B, 0x85, 0x08, 0xA4, 0x00, 0x00, 0xE9, 0x38, 0x01, 0x00, 0x00 };
    /* The per-view setter's two sites (VK 0x17B4578, 0x17B4643) and JobsWaitAll's LEA (VK 0x31BF7E). */
    static const unsigned char pvk[] = { 0x4C, 0x8B, 0x05, 0x01, 0xCC, 0xF2, 0x04, 0x49, 0x8B, 0xCF, 0x48, 0x8B, 0x15,
                                         0x2F, 0x0A, 0x09, 0x02, 0xE8, 0xC2, 0x25, 0x14, 0x00 };
    static const unsigned char fvk[] = { 0x48, 0x8B, 0x1D, 0x8E, 0x0A, 0x09, 0x02, 0x48, 0x8D, 0x95, 0xE0, 0x00, 0x00,
                                         0x00, 0x48, 0x8D, 0x0D, 0x40, 0xC7, 0xF2, 0x04, 0xE8, 0x23, 0x51, 0x0A, 0x00 };
    static const unsigned char rel[] = { 0x48, 0x8B, 0xC4, 0x55, 0x90, 0x83, 0xB9, 0xC0, 0x02, 0x00, 0x00, 0x00 };
    printf("-- decoding helpers\n");
    CHECK(sh_modvt_find_setsource_head(vk, sizeof vk) == 3);
    CHECK(sh_modvt_find_setsource_head(gl, sizeof gl) == 0);
    CHECK(sh_modvt_find_setsource_head(gl, 10) == -1);
    CHECK(sh_modvt_find_table_disp(tvk, sizeof tvk) == 0x8B08u);
    CHECK(sh_modvt_find_table_disp(tgl, sizeof tgl) == 0xA408u);
    CHECK(sh_modvt_find_table_disp(tgl, 7) == 0);
    CHECK(sh_modvt_release_head_ok(rel, sizeof rel));
    CHECK(!sh_modvt_release_head_ok(rel, 8));
    {
        static unsigned char ss[0xC0], vf[0xC0], bd[0xC0], rb[0x70];
        sh_modvt_layout l;
        sh_modvt_binder b;
        sh_modvt_rebind r;
        memset(ss, 0x90, sizeof ss);
        memcpy(ss + 0x40, gl, sizeof gl);
        memset(vf, 0x90, sizeof vf);
        memcpy(vf + 0x81, tgl, sizeof tgl);
        CHECK(sh_modvt_decode_layout(ss, sizeof ss, 0x1000, vf, sizeof vf, 0x8000, &l) == 1);
        CHECK(l.table_off == 0xA400u && l.sys_rva == 0x1000u + 0x40 + 7 + 0x0378A43Bu &&
              l.sync_rva == 0x1000u + 0x40 + 12 - 0x7547Au && l.release_rva == 0x1000u + 0x40 + 20 - 0x1892u);
        /* The per-view sites decode to the handles, record 1 and the feedback function. */
        {
            sh_modvt_view v;
            static unsigned char jb[0x40];
            CHECK(sh_modvt_decode_view(pvk, sizeof pvk, 0x17B4578u, fvk, sizeof fvk, 0x17B4643u, &v) == 1 &&
                  v.pagetable_src_rva == 0x66E1180u && v.pagetable_handle_rva == 0x3844FB8u &&
                  v.feedback_handle_rva == 0x38450D8u && v.feedback_rec_rva == 0x66E0D98u &&
                  v.feedback_fn_rva == 0x1859780u);
            /* Read from another record than the one whose page table it sets: refused. */
            CHECK(sh_modvt_decode_view(pvk, sizeof pvk, 0x17B4570u, fvk, sizeof fvk, 0x17B4643u, &v) == 0);
            memset(jb, 0x90, sizeof jb);
            CHECK(sh_modvt_decode_jobs(jb, sizeof jb, 0x31BF50u) == 0);
            memcpy(jb + 0x2E, "\x48\x8D\x0D\xBB\x60\x52\x05\xE8", 8);
            CHECK(sh_modvt_decode_jobs(jb, sizeof jb, 0x31BF50u) == 0x5842040u);
        }
        /* EndFrame's VT frame-update site (VK 0x1558A79) and the update's prologue. */
        {
            static const unsigned char fcall[] = { 0x44, 0x0F, 0xB6, 0xC5, 0xFF, 0x90, 0x80, 0x00, 0x00, 0x00, 0x48, 0x8D,
                                                   0x0D, 0xB6, 0x7E, 0x18, 0x05, 0xE8, 0x51, 0xF0, 0x28, 0x00 };
            static const unsigned char head[] = { 0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48,
                                                  0x83, 0xEC, 0x50 };
            uint32_t fsys = 0, fupd = 0;
            CHECK(sh_modvt_decode_frame_call(fcall, sizeof fcall, 0x1558A79u, &fsys, &fupd) == 1 && fsys == 0x66E0940u &&
                  fupd == 0x17E7AE0u);
            CHECK(sh_modvt_decode_frame_call(fcall + 1, sizeof fcall - 1, 0x1558A7Au, &fsys, &fupd) == 0);
            CHECK(sh_modvt_frame_head_ok(head, sizeof head) && !sh_modvt_frame_head_ok(head, 14) &&
                  !sh_modvt_frame_head_ok(fcall, sizeof fcall));
        }
        /* Binder: CALL at +0x4E and +0x66, the texture setter after them. */
        memset(bd, 0x90, sizeof bd);
        CHECK(sh_modvt_decode_binder(bd, sizeof bd, 0x2000, &b) == 0);
        memcpy(bd + 0x4E, "\xE8\x10\x00\x00\x00", 5);
        memcpy(bd + 0x66, "\xE8\x20\x00\x00\x00", 5);
        CHECK(sh_modvt_decode_binder(bd, sizeof bd, 0x2000, &b) == 0);
        memcpy(bd + 0xA8, "\x48\x8B\x15\x00\x00\x00\x00\x48\x8B\xCE\xE8\x30\x00\x00\x00", 15);
        CHECK(sh_modvt_decode_binder(bd, sizeof bd, 0x2000, &b) == 1 && b.feedback_rva == 0x2000u + 0x53 + 0x10 &&
              b.set_vec4_rva == 0x2000u + 0x6B + 0x20 && b.set_texture_rva == 0x2000u + 0xB7 + 0x30);
        /* Rebind: the five fixed sites. */
        memset(rb, 0x90, sizeof rb);
        CHECK(sh_modvt_decode_rebind(rb, sizeof rb, 0x3000, &r) == 0);
        memcpy(rb + 0x16, "\x48\x8D\x0D\x00\x01\x00\x00", 7);
        memcpy(rb + 0x1D, "\xE8\x00\x02\x00\x00", 5);
        memcpy(rb + 0x45, "\x83\x3D\x00\x03\x00\x00\x00", 7);
        memcpy(rb + 0x55, "\xE8\x16\x00\x00\x00", 5);
        memcpy(rb + 0x62, "\xE9\x00\xF0\xFF\xFF", 5);
        CHECK(sh_modvt_decode_rebind(rb, sizeof rb, 0x3000, &r) == 1 && r.sys_rva == 0x3000u + 0x1D + 0x100 &&
              r.vf_rva == 0x3000u + 0x22 + 0x200 && r.vt_off_rva == 0x3000u + 0x4C + 0x300 &&
              r.binder_rva == 0x3000u + 0x5A + 0x16 && r.copy_rva == 0x3000u + 0x67 - 0x1000);
    }
}

/* A map without mods, the first of a session: nothing is served and nothing is
 * held, so the map pass and every frame do nothing, and binding a material
 * reads no board. */
static void plain_map(void)
{
    static fake f;
    sh_modvt_family *fams = NULL;
    sh_modvt_result res;
    sh_modvt_ops ops = { &f, f_ready, f_find, f_is_free, f_set, f_adopt, f_release, f_record, f_rebind, f_notice };
    uint8_t parms[256];
    printf("-- a map without mods\n");
    fake_init(&f);
    CHECK(sh_modvt_collect(&fams) == 0 && fams == NULL);
    CHECK(sh_modvt_sync(NULL, 0, &ops, "map", 0, &res) == 0);
    CHECK(sh_modvt_sync(NULL, 0, &ops, "frame", 1, &res) == 0);
    CHECK(!f.sets && !f.releases && !f.adopts && !f.rebinds && !f.notices);
    CHECK(res.wanted == 0 && !res.registered && !res.released && !res.refused && !res.pending && !res.lost);
    CHECK(sh_modvt_owned_count() == 0 && sh_modvt_record_owner(1) == NULL);
    CHECK(sh_modvt_board_record("anything") == NULL && sh_modvt_board_record(NULL) == NULL);
    memset(parms, 0, sizeof parms);
    CHECK(sh_modvt_bind_board(parms, f.rec[1], &g_bops) == 0 && sh_modvt_material_count(NULL) == 0);
}

static void families(void)
{
    char root[MAX_PATH], mods[MAX_PATH], a[MAX_PATH], b[MAX_PATH], c[MAX_PATH], cause[HO_TEXT];
    char hash_a[65], hash_a2[65];
    sh_modvt_family *fams = NULL;
    sh_modvt_result res;
    static fake f;
    int n, k, rec_fam, rec_other;

    printf("-- boards from the serving index, registration and release with a fake engine\n");
    CHECK(mt_temp_dir("modvt", root, sizeof root));
    _snprintf_s(mods, sizeof mods, _TRUNCATE, "%s\\mods", root);
    _snprintf_s(a, sizeof a, _TRUNCATE, "%s\\vtmod000", mods);
    _snprintf_s(b, sizeof b, _TRUNCATE, "%s\\plain000", mods);
    _snprintf_s(c, sizeof c, _TRUNCATE, "%s\\badvt000", root);
    CreateDirectoryA(mods, NULL);

    /* Builder refusals: a misplaced or misnamed member. */
    put_mod(c, "badvt000");
    mt_write(c, "virtual-textures\\fam.mega2", "MEGA");
    CHECK(strstr(build_cause(c, cause, sizeof cause), "file type not allowed") != NULL);
    mt_delete(c, "virtual-textures\\fam.mega2");
    mt_write(c, "native\\virtualtextures\\mods\\other\\fam_sq1.mega2", "MEGA");   /* another mod's name: a mod folder cannot spell it */
    CHECK(strstr(build_cause(c, cause, sizeof cause), "native/ holds DOOM's own files the mod changes, at DOOM's own paths") != NULL || (printf("  cause: %s\n", cause), 0));
    mt_delete(c, "native\\virtualtextures\\mods\\other\\fam_sq1.mega2");
    mt_write(c, "virtual-textures\\mods\\badvt000\\fam_sq1.mega2", "MEGA");
    CHECK(strstr(build_cause(c, cause, sizeof cause), "virtual-texture family member") == NULL);   /* nested board name */
    mt_remove_tree(c);

    /* vtmod000: two boards (fam: members 1 and 3; other: member 2). plain000: none. */
    put_mod(a, "vtmod000");
    mt_write(a, "virtual-textures\\fam_sq1.mega2", "member one");
    mt_write(a, "virtual-textures\\fam_sq3.mega2", "member three");
    mt_write(a, "virtual-textures\\other_sq2.mega2", "other two");
    put_mod(b, "plain000");
    mt_write(b, "images\\x.bimage", "plain000");
    CHECK(build_folder(a, hash_a));
    CHECK(build_folder(b, NULL));

    sh_modserve_set_index_listener(listener);
    CHECK(sh_modserve_index_build(mods) == 2);
    CHECK(g_listener_calls == 1);
    n = sh_modvt_collect(&fams);
    CHECK(n == 2);
    CHECK(n == 2 && !strcmp(fams[0].name, "mods/vtmod000/fam") && fams[0].members == 0x5u && fams[0].bytes == 22 &&
          !strcmp(fams[0].path, "virtualtextures/mods/vtmod000/fam.pages") && !strcmp(fams[0].bundle, "vtmod000") &&
          !strcmp(fams[0].bundle_hash, hash_a));
    CHECK(n == 2 && !strcmp(fams[1].name, "mods/vtmod000/other") && fams[1].members == 0x2u);
    free(fams);
    CHECK(sh_modvt_collect(NULL) == 2);

    /* Not up yet: nothing is called. */
    fake_init(&f);
    f.ready = 0;
    sh_modvt_reset();
    CHECK(sync_index(&f, "boot", 0, &res) == -1 && res.not_ready && f.sets == 0);

    /* Up: one record per board in the first free records, each on the material-format cache. */
    f.ready = 1;
    g_nlog = 0;
    CHECK(sync_index(&f, "editor", 0, &res) == 2 && res.registered == 2 && f.sets == 2 && f.adopts == 2);
    rec_fam = f_find(&f, "mods/vtmod000/fam");
    rec_other = f_find(&f, "mods/vtmod000/other");
    CHECK(rec_fam == 4 && rec_other == 5);
    CHECK(!strcmp(f.path[4], "virtualtextures/mods/vtmod000/fam.pages"));
    CHECK(get_ptr(f.rec[4] + SH_VT_REC_CACHE) == (void *)f.cache_vmtr && get_ptr(f.rec[5] + SH_VT_REC_CACHE) == (void *)f.cache_vmtr);
    CHECK(sh_modvt_record_owner(4) && !strcmp(sh_modvt_record_owner(4), "mods/vtmod000/fam"));
    CHECK(sh_modvt_record_owner(3) == NULL && sh_modvt_owned_count() == 2);
    CHECK(log_count("registered board 'mods/vtmod000/fam' (vtmod000, 2 members, 22 bytes) as record 4") == 1);

    /* Rescan: idempotent. */
    CHECK(sh_modserve_index_build(mods) == 2 && g_listener_calls == 2);
    CHECK(sync_index(&f, "frame", 1, &res) == 2 && res.kept == 2 && res.registered == 0 && f.sets == 2 && f.releases == 0);
    CHECK(sync_index(&f, "editor", 0, &res) == 2 && f.sets == 2);

    /* A changed build of the same mod: at a pass the release waits for the
     * frame boundary (the old board keeps drawing meanwhile); there it is
     * released and the new build registered in the same record. */
    mt_write(a, "virtual-textures\\fam_sq1.mega2", "member one, rebaked");
    CHECK(build_folder(a, hash_a2) && strcmp(hash_a, hash_a2) != 0);
    CHECK(sh_modserve_index_build(mods) == 2);
    CHECK(sync_index(&f, "map", 0, &res) == 2 && res.pending == 2 && res.released == 0 && res.registered == 0 &&
          f.releases == 0 && f.sets == 2);
    CHECK(sync_index(&f, "frame", 1, &res) == 2 && res.released == 2 && res.registered == 2 && f.releases == 2 && f.sets == 4);
    CHECK(f_find(&f, "mods/vtmod000/fam") == 4);

    /* No longer served: released at the frame boundary only. */
    mt_remove_tree(a);
    CHECK(sh_modserve_index_build(mods) == 1);
    CHECK(sh_modvt_collect(NULL) == 0);
    g_nlog = 0;
    CHECK(sync_index(&f, "editor", 0, &res) == 2 && res.pending == 2 && f.releases == 2);
    CHECK(sync_index(&f, "frame", 1, &res) == 0 && res.released == 2 && f.releases == 4);
    CHECK(f_find(&f, "mods/vtmod000/fam") < 0 && f_is_free(&f, 4) && f_is_free(&f, 5));
    CHECK(log_count("released record 4, board 'mods/vtmod000/fam'") == 1);

    /* The engine took the record back: registered again in the same record. */
    put_mod(a, "vtmod000");
    mt_write(a, "virtual-textures\\fam_sq1.mega2", "member one");
    CHECK(build_folder(a, NULL));
    CHECK(sh_modserve_index_build(mods) == 2);
    CHECK(sync_index(&f, "editor", 0, &res) == 1 && res.registered == 1);
    k = f_find(&f, "mods/vtmod000/fam");
    CHECK(k == 4);
    f.name[k][0] = 0;
    f.path[k][0] = 0;
    strcpy_s(f.name[6], sizeof f.name[6], "maps/x/y");    /* something else took the next free record */
    strcpy_s(f.path[6], sizeof f.path[6], "virtualtextures/maps/x/y.pages");
    CHECK(sync_index(&f, "map", 0, &res) == 1 && res.lost == 1 && res.registered == 1 && f_find(&f, "mods/vtmod000/fam") == 4);
    f.name[6][0] = f.path[6][0] = 0;

    /* A name another record already holds is never taken over or released. */
    sh_modvt_reset();
    fake_init(&f);
    strcpy_s(f.name[7], sizeof f.name[7], "mods/vtmod000/fam");
    strcpy_s(f.path[7], sizeof f.path[7], "virtualtextures/mods/vtmod000/fam.pages");
    g_nlog = 0;
    CHECK(sync_index(&f, "editor", 0, &res) == 0 && res.refused == 1 && f.sets == 0);
    CHECK(sync_index(&f, "map", 0, &res) == 0 && log_count("already holds that name") == 1);
    mt_remove_tree(a);
    CHECK(sh_modserve_index_build(mods) == 1);
    CHECK(sync_index(&f, "frame", 1, &res) == 0 && f.releases == 0 && f_find(&f, "mods/vtmod000/fam") == 7);

    /* Records 1..30 full: refused once, one player notice; no stock record and not record 31 touched. */
    put_mod(a, "vtmod000");
    mt_write(a, "virtual-textures\\fam_sq1.mega2", "member one");
    CHECK(build_folder(a, NULL));
    CHECK(sh_modserve_index_build(mods) == 2);
    fake_init(&f);
    for (k = 4; k <= 30; ++k) {
        _snprintf_s(f.name[k], sizeof f.name[k], _TRUNCATE, "maps/stock/%d", k);
        _snprintf_s(f.path[k], sizeof f.path[k], _TRUNCATE, "virtualtextures/maps/stock/%d.pages", k);
    }
    g_nlog = 0;
    CHECK(sync_index(&f, "editor", 0, &res) == 0 && res.full == 1 && f.sets == 0 && f.releases == 0);
    CHECK(sync_index(&f, "map", 0, &res) == 0 && res.full == 1 && log_count("no independent material-cache slot") == 1);
    CHECK(f.notices == 1 && strstr(f.notice, "virtual texture cache is full") && strstr(f.notice, "vtmod000") &&
          !strstr(f.notice, "fewer mods") &&
          strlen(f.notice) < 256);
    printf("    notice: %s\n", f.notice);
    CHECK(f_is_free(&f, 31));
    /* A slot frees up: the board registers in it. */
    f.name[17][0] = f.path[17][0] = 0;
    CHECK(sync_index(&f, "map", 0, &res) == 1 && f_find(&f, "mods/vtmod000/fam") == 17);

    /* The material-format cache cannot be adopted: released at once, refused. */
    sh_modvt_reset();
    fake_init(&f);
    f.refuse_adopt = 1;
    g_nlog = 0;
    CHECK(sync_index(&f, "editor", 0, &res) == 0 && res.refused == 1 && f.sets == 1 && f.releases == 1 &&
          f_find(&f, "mods/vtmod000/fam") < 0 && log_count("material-format page cache") == 1);

    /* SetSource refused (no member opened): logged once, retried at later syncs. */
    sh_modvt_reset();
    fake_init(&f);
    f.refuse_set = 1;
    g_nlog = 0;
    CHECK(sync_index(&f, "editor", 0, &res) == 0 && res.refused == 1 && f.sets == 1);
    CHECK(sync_index(&f, "map", 0, &res) == 0 && f.sets == 2 && log_count("SetSource on record 4 refused") == 1);

    sh_modserve_set_index_listener(NULL);
    sh_modvt_reset();
    mt_remove_tree(root);
}

/* ------------------------------------------------------------------ shared records */

/* The fake engine's join: what it was asked, and the squares it fills. */
static int g_joins, g_join_record, g_join_refuse;
static unsigned char g_join_to[16];
static char g_join_path[HO_TEXT];
static int f_join(void *c, int k, const char *path, const unsigned char to[16])
{
    (void)c;
    g_joins++;
    if (g_join_refuse) return 0;
    g_join_record = k;
    memcpy(g_join_to, to, 16);
    strcpy_s(g_join_path, sizeof g_join_path, path);
    return 1;
}

static int sync_shared(fake *f, const char *phase, int release_now, sh_modvt_result *res)
{
    sh_modvt_family *fams = NULL;
    sh_modvt_ops ops = { f, f_ready, f_find, f_is_free, f_set, f_adopt, f_release, f_record, f_rebind, f_notice, f_join };
    int n = sh_modvt_collect(&fams), r;
    r = sh_modvt_sync(fams, n, &ops, phase, release_now, res);
    free(fams);
    return r;
}

/* A material for the shared-record binder: its parameter set (16-byte slots by handle, as the fake binder writes),
 * with its landpagefile where the engine keeps it (material + SH_VT_MAT_LANDPAGE). */
/* Keep this test slot clear of the native provider fields at +0xd8 and +0xdc. */
#define H_MAPPING 8
typedef struct shared_material { uint8_t bytes[0x200]; } shared_material;
static uint8_t *sm_parms(shared_material *m) { return m->bytes + SH_VT_MAT_PARMS; }
static void sm_init(shared_material *m, const char *landpage, float w, float h, float x, float y)
{
    float v[4];
    v[0] = w; v[1] = h; v[2] = x; v[3] = y;
    memset(m, 0, sizeof *m);
    put_ptr(m->bytes + SH_VT_MAT_LANDPAGE, (void *)landpage);
    memcpy(sm_parms(m) + 16 * H_MAPPING, v, 16);
}
static int sm_get(void *parms, void *handle, float *out)
{
    memcpy(out, (uint8_t *)parms + 16 * (size_t)handle, 16);
    return 1;
}
static void sm_mapping(shared_material *m, float *out) { memcpy(out, sm_parms(m) + 16 * H_MAPPING, 16); }

static int sm_rebind(void *ctx, void *material, int record, const char *name)
{
    fake *f = (fake *)ctx;
    shared_material *m = (shared_material *)material;
    sh_modvt_bind_ops bops = g_bops;
    if (strcmp((const char *)get_ptr(m->bytes + SH_VT_MAT_LANDPAGE), name)) return 0;
    *(int *)(m->bytes + SH_VT_MAT_RECORD) = record;
    *(int *)(m->bytes + SH_VT_MAT_RECTYPE) = *(int *)(f->rec[record] + SH_VT_REC_TYPE);
    bops.mapping_handle = (void *)(uintptr_t)H_MAPPING;
    bops.get_vec4 = sm_get;
    f->rebinds++;
    return sh_modvt_bind_board(sm_parms(m), f->rec[record], &bops);
}

static void shared_records(void)
{
    char root[MAX_PATH], mods[MAX_PATH], a[MAX_PATH], b[MAX_PATH];
    static fake f;
    static shared_material ma, mb;
    sh_modvt_result res;
    sh_modvt_bind_ops bops = g_bops;
    float v[4];
    int k;

    printf("-- no free record: a board is placed in free squares of a board's record\n");
    CHECK(mt_temp_dir("modvt_share", root, sizeof root));
    _snprintf_s(mods, sizeof mods, _TRUNCATE, "%s\\mods", root);
    _snprintf_s(a, sizeof a, _TRUNCATE, "%s\\vtsharea", mods);
    _snprintf_s(b, sizeof b, _TRUNCATE, "%s\\vtshareb", mods);
    CreateDirectoryA(mods, NULL);
    put_mod(a, "vtsharea");
    mt_write(a, "virtual-textures\\fam_sq1.mega2", "a one");
    put_mod(b, "vtshareb");
    mt_write(b, "virtual-textures\\fam_sq1.mega2", "b one");
    mt_write(b, "virtual-textures\\fam_sq2.mega2", "b two");
    CHECK(build_folder(a, NULL) && build_folder(b, NULL));
    CHECK(sh_modserve_index_build(mods) == 2);
    sh_modvt_reset();
    fake_init(&f);
    for (k = 4; k <= 29; ++k) {   /* only record 30 is free */
        _snprintf_s(f.name[k], sizeof f.name[k], _TRUNCATE, "maps/stock/%d", k);
        _snprintf_s(f.path[k], sizeof f.path[k], _TRUNCATE, "virtualtextures/maps/stock/%d.pages", k);
    }
    g_nlog = 0;
    g_joins = 0;
    CHECK(sync_shared(&f, "editor", 0, &res) == 1 && res.registered == 1 && res.shared == 1 && res.full == 0 &&
          res.refused == 0 && f.notices == 0 && sh_modvt_guest_count() == 1);
    CHECK(f_find(&f, "mods/vtsharea/fam") == 30 && g_joins == 1 && g_join_record == 30 &&
          !strcmp(g_join_path, "virtualtextures/mods/vtshareb/fam.pages"));
    /* The host keeps square 1; the guest's squares 1 and 2 go to 2 and 3, lowest first. */
    CHECK(g_join_to[0] == 2 && g_join_to[1] == 3 && g_join_to[2] == 0);
    CHECK(log_count("board 'mods/vtshareb/fam' (vtshareb, 2 members) placed in record 30 beside board 'mods/vtsharea/fam'") == 1);
    /* The lookup answers the record for the guest's name too. */
    CHECK(sh_modvt_board_record("mods/vtshareb/fam") == f.rec[30] && sh_modvt_board_record("mods/vtsharea/fam") == f.rec[30]);
    /* Idempotent. */
    CHECK(sync_shared(&f, "frame", 1, &res) == 1 && res.kept == 2 && res.shared == 0 && g_joins == 1);

    /* The binder: the guest's material gets the record's parameters and its mapping moved one square right (its
     * square 1 is the family's square 2); bound again, it is not moved twice. The host's own material is untouched. */
    bops.mapping_handle = (void *)(uintptr_t)H_MAPPING;
    bops.get_vec4 = sm_get;
    sm_init(&mb, "mods/vtshareb/fam", 0.0625f, 0.0625f, 0.125f, 0.0f);
    CHECK(sh_modvt_bind_board(sm_parms(&mb), f.rec[30], &bops) == 1);
    sm_mapping(&mb, v);
    CHECK(v[0] == 0.0625f && v[1] == 0.0625f && v[2] == 0.375f && v[3] == 0.0f);
    memcpy(v, sm_parms(&mb) + 16 * H_VMTR_FEEDBACK, 16);
    CHECK(v[0] == 30.0f);
    CHECK(sh_modvt_bind_board(sm_parms(&mb), f.rec[30], &bops) == 1);
    sm_mapping(&mb, v);
    CHECK(v[2] == 0.375f && v[3] == 0.0f);
    /* A second square's material: square 2 (x 0.25..0.5) -> square 3. */
    sm_init(&mb, "mods/vtshareb/fam", 0.0625f, 0.0625f, 0.25f, 0.125f);
    CHECK(sh_modvt_bind_board(sm_parms(&mb), f.rec[30], &bops) == 1);
    sm_mapping(&mb, v);
    CHECK(v[2] == 0.5f && v[3] == 0.125f);
    sm_init(&ma, "mods/vtsharea/fam", 0.0625f, 0.0625f, 0.125f, 0.0f);
    CHECK(sh_modvt_bind_board(sm_parms(&ma), f.rec[30], &bops) == 1);
    sm_mapping(&ma, v);
    CHECK(v[2] == 0.125f && v[3] == 0.0f);

    /* The host no longer served while the guest is: the record stays. Neither served: released, the guest dropped. */
    mt_remove_tree(a);
    CHECK(sh_modserve_index_build(mods) == 1);
    CHECK(sync_shared(&f, "frame", 1, &res) >= 0 && res.released == 0 && f_find(&f, "mods/vtsharea/fam") == 30 &&
          sh_modvt_guest_count() == 1 && res.kept == 1);
    mt_remove_tree(b);
    CHECK(sh_modserve_index_build(mods) == 0);
    CHECK(sync_shared(&f, "frame", 1, &res) == 0 && res.released == 1 && f_is_free(&f, 30) && sh_modvt_guest_count() == 0 &&
          sh_modvt_board_record("mods/vtshareb/fam") == NULL);

    /* No room in any held record's family, or no held record at all: refused once with the player's sentence. */
    put_mod(a, "vtsharea");
    mt_write(a, "virtual-textures\\fam_sq1.mega2", "a one");
    put_mod(b, "vtshareb");
    mt_write(b, "virtual-textures\\fam_sq1.mega2", "b one");
    CHECK(build_folder(a, NULL) && build_folder(b, NULL));
    CHECK(sh_modserve_index_build(mods) == 2);
    sh_modvt_reset();
    fake_init(&f);
    for (k = 4; k <= 30; ++k) {
        _snprintf_s(f.name[k], sizeof f.name[k], _TRUNCATE, "maps/stock/%d", k);
        _snprintf_s(f.path[k], sizeof f.path[k], _TRUNCATE, "virtualtextures/maps/stock/%d.pages", k);
    }
    g_joins = 0;
    g_nlog = 0;
    CHECK(sync_shared(&f, "editor", 0, &res) == 0 && res.full == 2 && g_joins == 0 && f.notices == 2 &&
          log_count("no board's record has 1 free square") == 2);
    /* The guest parses with the unmatched landpagefile fallback (record 2, type 1).
     * Its shared host happens to occupy that same index with type 2. */
    {
        sh_modvt_ops ops = {0};
        const char *guest = "mods/vtshareb/fam";
        ops.context = &f;
        ops.record = f_record;
        ops.rebind = sm_rebind;
        f.name[2][0] = f.path[2][0] = 0;
        CHECK(sync_shared(&f, "frame", 1, &res) == 1 && res.shared == 1 && g_join_record == 2);
        sm_init(&mb, guest, 0.0625f, 0.0625f, 0.125f, 0.0f);
        *(int *)(mb.bytes + SH_VT_MAT_RECORD) = 2;
        *(int *)(mb.bytes + SH_VT_MAT_RECTYPE) = 1;
        CHECK(sh_modvt_rebind_guest(&ops, &mb, 2, guest) == 1 && f.rebinds == 1);
        sm_mapping(&mb, v);
        CHECK(*(int *)(mb.bytes + SH_VT_MAT_RECTYPE) == 2 && v[2] == 0.375f &&
              get_ptr(sm_parms(&mb) + 16 * H_VMTR_PAGETABLE) == f.ptimage[2]);
        CHECK(sh_modvt_rebind_guest(&ops, &mb, 2, guest) == 0 && f.rebinds == 1);
        /* A native reparse at the same address must repair the mapping again. */
        sm_init(&mb, guest, 0.0625f, 0.0625f, 0.125f, 0.0f);
        *(int *)(mb.bytes + SH_VT_MAT_RECORD) = 2;
        *(int *)(mb.bytes + SH_VT_MAT_RECTYPE) = 1;
        CHECK(sh_modvt_rebind_guest(&ops, &mb, 2, guest) == 1 && f.rebinds == 2);
        sm_mapping(&mb, v);
        CHECK(v[2] == 0.375f);
    }
    /* A join the engine refuses (its members did not load): logged once, the board draws plain. */
    sh_modvt_reset();
    fake_init(&f);
    for (k = 4; k <= 29; ++k) {
        _snprintf_s(f.name[k], sizeof f.name[k], _TRUNCATE, "maps/stock/%d", k);
        _snprintf_s(f.path[k], sizeof f.path[k], _TRUNCATE, "virtualtextures/maps/stock/%d.pages", k);
    }
    g_join_refuse = 1;
    g_nlog = 0;
    CHECK(sync_shared(&f, "editor", 0, &res) == 1 && res.refused == 1 && res.shared == 0 && sh_modvt_guest_count() == 0 &&
          log_count("not placed in record 30") == 1);
    g_join_refuse = 0;
    sh_modvt_reset();
    mt_remove_tree(root);
}

/* The pure helpers of sharing: squares, the mapping, the page-source move, the parm read. */
static int reader_closed;
static void reader_destroy(void *reader, int flags)
{
    CHECK(reader && flags == 1);
    ++reader_closed;
}

static void drop_active(void *record)
{
    put_ptr((uint8_t *)record + SH_VT_REC_READER, NULL);
}

static void drop_both(void *record)
{
    drop_active(record);
    put_ptr((uint8_t *)record + SH_VT_REC_MEGA2, NULL);
}

static void reader_lifetime(uint8_t *mega)
{
    uint8_t record[REC_BYTES] = {0}, other[REC_BYTES] = {0};
    void *table[] = { (void *)reader_destroy };
    sh_modvt_reader owner;
    put_ptr(mega, table);
    for (int i = 0; i < 6; ++i) {
        reader_closed = 0;
        put_ptr(record + SH_VT_REC_READER, mega);
        put_ptr(record + SH_VT_REC_MEGA2, mega);
        put_ptr(record + SH_VT_REC_PAGESFILE, NULL);
        sh_modvt_reader_capture(&owner, record);
        CHECK(owner.reader == mega);
        if (i == 1) put_ptr(record + SH_VT_REC_READER, other);
        if (i == 2) put_ptr(record + SH_VT_REC_MEGA2, other);
        if (i == 3) put_ptr(record + SH_VT_REC_PAGESFILE, other);
        if (i == 4) memcpy(other, record, sizeof other);
        sh_modvt_reader_release(&owner, i == 4 ? other : record, i == 5 ? drop_both : drop_active);
        CHECK(!owner.reader && reader_closed == (i == 0));
        if (!i) CHECK(!get_ptr(record + SH_VT_REC_MEGA2));
        sh_modvt_reader_release(&owner, record, drop_active);
        CHECK(reader_closed == (i == 0));
    }
    put_ptr(mega, NULL);
}

static uint64_t fake_serial(const void *stream)
{
    return stream == (const void *)(uintptr_t)1 ? 0 : (uint64_t)(uintptr_t)stream;
}

static void header_results(uint8_t *src)
{
    sh_vt_headers cache = {0};
    sh_vt_layout key;
    uint8_t reader[SH_VT_M2_SIZE], out[SH_VT_HEADER_BYTES];
    uint8_t *square = reader + SH_VT_M2_SLOTS;
    uint8_t *quarter = square + SH_VT_M2_COUNT + 3 * SH_VT_M2_SLOT;
    memcpy(reader, src, sizeof reader);
    memset(out, 23, sizeof out);
    size_t a = sh_vt_layout_key(&key, reader, fake_serial);
    CHECK(a && !sh_vt_headers_find(&cache, &key, a));
    sh_vt_headers_put(&cache, &key, a, out);
    const sh_vt_header *base = sh_vt_headers_find(&cache, &key, a);
    CHECK(base && !memcmp(base->bytes, out, sizeof out));
    memcpy(quarter, square, SH_VT_M2_SLOT);
    size_t b = sh_vt_layout_key(&key, reader, fake_serial);
    CHECK(b > a && !sh_vt_headers_find(&cache, &key, b));
    out[24]++;
    sh_vt_headers_put(&cache, &key, b, out);
    const sh_vt_header *combined = sh_vt_headers_find(&cache, &key, b);
    CHECK(combined && !memcmp(combined->bytes, out, sizeof out) && base->bytes[24] == 23);
    quarter[SH_VT_M2_LEVELS + 11 * 24]++;
    CHECK(sh_vt_layout_key(&key, reader, fake_serial) == b && !sh_vt_headers_find(&cache, &key, b));
    quarter[SH_VT_M2_LEVELS + 11 * 24]--;
    put_ptr(quarter + SH_VT_M2_READER, (void *)(uintptr_t)2);
    CHECK(sh_vt_layout_key(&key, reader, fake_serial) == b && !sh_vt_headers_find(&cache, &key, b));
    put_ptr(quarter + SH_VT_M2_READER, (void *)(uintptr_t)1);
    CHECK(!sh_vt_layout_key(&key, reader, fake_serial));
    memset(quarter, 0, SH_VT_M2_SLOT);
    CHECK(sh_vt_layout_key(&key, reader, fake_serial) == a && sh_vt_headers_find(&cache, &key, a) == base);
    put_ptr(square + SH_VT_M2_CELLS, NULL);
    CHECK(!sh_vt_layout_key(&key, reader, fake_serial));
    CHECK(sh_vt_layout_key(&key, src, fake_serial) == a);
    for (int i = 0; i < SH_VT_HEADER_LIMIT; ++i) {
        key.member[0] = 50000 + i;
        sh_vt_headers_put(&cache, &key, a, out);
    }
    CHECK(sh_vt_layout_key(&key, src, fake_serial) == a && !sh_vt_headers_find(&cache, &key, a));
    sh_vt_headers_clear(&cache);
    CHECK(!cache.next && !cache.items[0]);
}

static void shared_helpers(void)
{
    unsigned char to[16];
    float in[4], out[4];
    static uint8_t dst[SH_VT_M2_SIZE], src[SH_VT_M2_SIZE];
    uint8_t *ds, *ss;
    int one = 1, two = 2, four = 4, sixteen = 16, twelve = 12, zero = 0, x, y, count;
    void *pages = (void *)(uintptr_t)0x1111, *cells = (void *)(uintptr_t)0x2222, *reader = (void *)(uintptr_t)0x3333;
    struct { uint8_t ops[3][8]; int n, cap; uint8_t pad[8]; float (*vals)[4]; } block;
    float vals[3][4] = { { 1, 2, 3, 4 }, { 5, 6, 7, 8 }, { 9, 10, 11, 12 } };
    uint16_t idx;

    printf("-- the pure helpers of shared records\n");
    CHECK(sh_modvt_square_map(0x1u, 0x1u, to) == 1 && to[0] == 2);
    CHECK(sh_modvt_square_map(0x5u, 0x3u, to) == 1 && to[0] == 2 && to[1] == 4);
    CHECK(sh_modvt_square_map(0xFFFFu, 0x1u, to) == 0 && to[0] == 0);
    CHECK(sh_modvt_square_map(0x7FFFu, 0x3u, to) == 0);
    memset(to, 0, sizeof to);
    to[0] = 6;   /* square 1 -> square 6 (column 1, row 1) */
    in[0] = 0.0625f; in[1] = 0.0625f; in[2] = 0.125f; in[3] = 0.0625f;
    CHECK(sh_modvt_mapping_shift(to, in, out) == 1 && out[2] == 0.375f && out[3] == 0.3125f && out[0] == in[0]);
    in[2] = 0.5f;   /* square 3: not the board's */
    CHECK(sh_modvt_mapping_shift(to, in, out) == 0 && out[2] == 0.5f);

    /* The page source: dst holds square 1; src's square 1 moves to square 2. */
    memset(dst, 0, sizeof dst);
    memset(src, 0, sizeof src);
    for (x = 0; x < 2; ++x) {
        uint8_t *m = x ? src : dst;
        memcpy(m + SH_VT_M2_LOG2, &two, 4);
        memcpy(m + SH_VT_M2_SIDE, &four, 4);
        memcpy(m + SH_VT_M2_GEOMETRY, &sixteen, 4);
        memcpy(m + SH_VT_M2_GEOMETRY + 4, &twelve, 4);
        memcpy(m + SH_VT_M2_COUNT, &one, 4);
    }
    put_ptr(dst + SH_VT_M2_SLOTS + SH_VT_M2_PAGES, pages);
    ss = src + SH_VT_M2_SLOTS;
    memcpy(ss, "\x21\xBB\x3F\xA6", 4);
    put_ptr(ss + SH_VT_M2_PAGES, pages);
    put_ptr(ss + SH_VT_M2_CELLS, cells);
    put_ptr(ss + SH_VT_M2_READER, reader);
    header_results(src);
    memset(to, 0, sizeof to);
    to[0] = 1;
    CHECK(sh_modvt_mega_move(dst, src, to) == -1);   /* square 1 is taken */
    CHECK(get_ptr(ss + SH_VT_M2_PAGES) == pages);
    to[0] = 2;
    CHECK(sh_modvt_mega_move(dst, src, to) == 1);
    ds = dst + SH_VT_M2_SLOTS + SH_VT_M2_SLOT;
    CHECK(get_ptr(ds + SH_VT_M2_PAGES) == pages && get_ptr(ds + SH_VT_M2_CELLS) == cells &&
          get_ptr(ds + SH_VT_M2_READER) == reader && !memcmp(ds, "\x21\xBB\x3F\xA6", 4));
    memcpy(&x, ds + SH_VT_M2_LEVELS, 4);
    memcpy(&y, ds + SH_VT_M2_LEVELS + 4, 4);
    CHECK(x == 512 && y == 0);
    memcpy(&x, ds + SH_VT_M2_LEVELS + 9 * 0x18, 4);
    CHECK(x == 1);
    memcpy(&x, ds + SH_VT_M2_LEVELS + 10 * 0x18, 4);
    CHECK(x == 0);
    memcpy(&count, dst + SH_VT_M2_COUNT, 4);
    CHECK(count == 2);
    memcpy(&count, src + SH_VT_M2_COUNT, 4);
    CHECK(count == 0 && get_ptr(ss + SH_VT_M2_PAGES) == NULL && get_ptr(ss + SH_VT_M2_READER) == NULL);
    memcpy(src + SH_VT_M2_COUNT, &zero, 4);
    memcpy(src + SH_VT_M2_GEOMETRY, &zero, 4);
    CHECK(sh_modvt_mega_ok(src) == 0 && sh_modvt_mega_ok(dst) == 1);
    reader_lifetime(dst);

    /* An idParmBlock: the last op naming the index wins, as the setter finds it. */
    memset(&block, 0, sizeof block);
    idx = 7;  memcpy(block.ops[0] + 2, &idx, 2);
    idx = 9;  memcpy(block.ops[1] + 2, &idx, 2);
    idx = 7;  memcpy(block.ops[2] + 2, &idx, 2);
    block.n = 3;
    block.vals = vals;
    {
        uint8_t raw[0x28];
        void *opsp = block.ops, *valsp = vals;
        memset(raw, 0, sizeof raw);
        memcpy(raw, &opsp, sizeof opsp);
        memcpy(raw + 8, &block.n, 4);
        memcpy(raw + 0x18, &valsp, sizeof valsp);
        CHECK(sh_modvt_parm_get(raw, 7, out) == 1 && out[0] == 9.0f);
        CHECK(sh_modvt_parm_get(raw, 9, out) == 1 && out[3] == 8.0f);
        CHECK(sh_modvt_parm_get(raw, 8, out) == 0);
    }
}

/* The detours with the fake engine: the lookup, the binder addition, a stock
 * material untouched, a board's materials bound again when it returns. */
static void detours(void)
{
    char root[MAX_PATH], mods[MAX_PATH], a[MAX_PATH], b[MAX_PATH];
    static fake f;
    static fake_material stock_before, stock_after, map_before, body, wounds, other, m;
    static uint8_t rec1_before[REC_BYTES], rec3_before[REC_BYTES];
    sh_modvt_result res;
    float w[4];
    int kt, ks;

    printf("-- the lookup and binder detours with a fake engine\n");
    CHECK(mt_temp_dir("modvt_bind", root, sizeof root));
    _snprintf_s(mods, sizeof mods, _TRUNCATE, "%s\\mods", root);
    _snprintf_s(a, sizeof a, _TRUNCATE, "%s\\tyrant00", mods);
    _snprintf_s(b, sizeof b, _TRUNCATE, "%s\\second00", mods);
    CreateDirectoryA(mods, NULL);
    put_mod(a, "tyrant00");
    mt_write(a, "virtual-textures\\tyrant_sq1.mega2", "tyrant square one");
    put_mod(b, "second00");
    mt_write(b, "virtual-textures\\skin_sq2.mega2", "second square two");
    CHECK(build_folder(a, NULL) && build_folder(b, NULL));
    CHECK(sh_modserve_index_build(mods) == 2);
    sh_modvt_reset();
    fake_init(&f);

    /* Before any board: a stock material (the game's board) and a map module material. */
    fake_parse(&f, &stock_before, "_vmtr");
    fake_parse(&f, &map_before, "maps/modules/palettes/mega_blessed/mega");
    CHECK(sh_modvt_board_record("mods/tyrant00/tyrant") == NULL);
    memcpy(rec1_before, f.rec[1], REC_BYTES);
    memcpy(rec3_before, f.rec[3], REC_BYTES);

    /* Two boards at once. */
    CHECK(sync_index(&f, "editor", 0, &res) == 2 && res.registered == 2);
    kt = f_find(&f, "mods/tyrant00/tyrant");
    ks = f_find(&f, "mods/second00/skin");
    CHECK(kt >= 4 && kt <= 5 && ks >= 4 && ks <= 5 && kt != ks);
    if (kt < 0 || ks < 0) { mt_remove_tree(root); return; }
    CHECK(memcmp(rec1_before, f.rec[1], REC_BYTES) == 0 && memcmp(rec3_before, f.rec[3], REC_BYTES) == 0);

    /* The lookup returns a board only for its own name. */
    CHECK(sh_modvt_board_record("mods/tyrant00/tyrant") == (void *)f.rec[kt]);
    CHECK(sh_modvt_board_record("mods/second00/skin") == (void *)f.rec[ks]);
    CHECK(sh_modvt_board_record("_vmtr") == NULL && sh_modvt_board_record("mods/tyrant00/other") == NULL &&
          sh_modvt_board_record("") == NULL && sh_modvt_board_record(NULL) == NULL);

    /* A stock material bound with two boards registered: byte-identical. */
    fake_parse(&f, &stock_after, "_vmtr");
    CHECK(memcmp(&stock_before, &stock_after, sizeof stock_before) == 0);
    fake_parse(&f, &stock_after, "maps/modules/palettes/mega_blessed/mega");
    CHECK(memcmp(&map_before, &stock_after, sizeof map_before) == 0);
    CHECK(sh_modvt_bind_board(stock_after.parms, f.rec[1], &g_bops) == 0 &&
          memcmp(&map_before, &stock_after, sizeof map_before) == 0);

    /* A board material: the engine's own writes, plus the two the lit programs read. */
    fake_parse(&f, &body, "mods/tyrant00/tyrant");
    fake_parse(&f, &wounds, "mods/tyrant00/tyrant");
    fake_parse(&f, &other, "mods/second00/skin");
    CHECK(body.record == kt && other.record == ks);
    CHECK(memcmp(body.parms[H_FEEDBACK_U], body.parms[H_VMTR_FEEDBACK], 16) == 0 &&
          ((float *)body.parms[H_VMTR_FEEDBACK])[0] == (float)kt && ((float *)other.parms[H_VMTR_FEEDBACK])[0] == (float)ks);
    CHECK(get_ptr(body.parms[H_VMTR_PAGETABLE]) == (void *)f.ptimage[kt] &&
          get_ptr(other.parms[H_VMTR_PAGETABLE]) == (void *)f.ptimage[ks]);
    CHECK(get_ptr(body.parms[H_PHYS_U]) == (void *)f.cache_vmtr);   /* the material-format cache */
    CHECK(sh_modvt_material_count("mods/tyrant00/tyrant") == 2 && sh_modvt_material_count("mods/second00/skin") == 1);
    /* Missing handles: nothing added. */
    {
        sh_modvt_bind_ops none = g_bops;
        none.pagetable_handle = NULL;
        memset(&m, 0, sizeof m);
        CHECK(sh_modvt_bind_board(m.parms, f.rec[kt], &none) == 0 && get_ptr(m.parms[H_VMTR_PAGETABLE]) == NULL);
    }

    /* The map stops serving the Tyrant: released at the frame boundary; the
     * second board stays. Its materials are remembered. */
    mt_remove_tree(a);
    CHECK(sh_modserve_index_build(mods) == 1);
    CHECK(sync_index(&f, "map", 0, &res) == 2 && res.pending == 1);
    CHECK(sync_index(&f, "frame", 1, &res) == 1 && res.released == 1 && f_find(&f, "mods/tyrant00/tyrant") < 0);
    CHECK(sh_modvt_board_record("mods/tyrant00/tyrant") == NULL &&
          sh_modvt_board_record("mods/second00/skin") == (void *)f.rec[ks]);
    CHECK(sh_modvt_bind_board(m.parms, f.rec[kt], &g_bops) == 0);

    /* Served again: the same record, and both earlier materials bound again
     * (index, page table, feedback) before the pass parses anything. */
    put_mod(a, "tyrant00");
    mt_write(a, "virtual-textures\\tyrant_sq1.mega2", "tyrant square one");
    CHECK(build_folder(a, NULL));
    CHECK(sh_modserve_index_build(mods) == 2);
    memset(body.parms, 0, sizeof body.parms);
    f.rebinds = 0;
    g_nlog = 0;
    CHECK(sync_index(&f, "map", 0, &res) == 2 && res.registered == 1 && res.rebound == 2 && f.rebinds == 2);
    CHECK(f_find(&f, "mods/tyrant00/tyrant") == kt);
    CHECK(body.record == kt && get_ptr(body.parms[H_VMTR_PAGETABLE]) == (void *)f.ptimage[kt] &&
          ((float *)body.parms[H_VMTR_FEEDBACK])[0] == (float)kt);
    CHECK(log_count("2 materials of board 'mods/tyrant00/tyrant' bound again") == 1);
    b_feedback(f.rec[kt], w);
    CHECK(memcmp(w, body.parms[H_VMTR_FEEDBACK], 16) == 0);
    /* And the stock material and record 1 are still untouched. */
    fake_parse(&f, &stock_after, "_vmtr");
    CHECK(memcmp(&stock_before, &stock_after, sizeof stock_before) == 0 && memcmp(rec1_before, f.rec[1], REC_BYTES) == 0);

    sh_modvt_reset();
    mt_remove_tree(root);
}

/* ------------------------------------------------------------------ executables */

#include "image_map.h"

/* A RIP-relative LEA in code[0..len) (at rva) whose target is `target`. */
static int lea_to(const uint8_t *code, size_t len, uint32_t rva, uint32_t target)
{
    size_t i;
    int32_t d;
    for (i = 0; i + 7 <= len; ++i) {
        if ((code[i] != 0x48 && code[i] != 0x4C) || code[i + 1] != 0x8D || (code[i + 2] & 0xC7) != 0x05) continue;
        memcpy(&d, code + i + 3, 4);
        if ((uint32_t)((int64_t)rva + (int64_t)i + 7 + d) == target) return 1;
    }
    return 0;
}

static const sig_result *find_sig(sig_result *results, size_t total, const char *name)
{
    size_t i;
    for (i = 0; i < total; ++i)
        if (!strcmp(results[i].name, name)) return results[i].status == SIG_OK ? &results[i] : NULL;
    return NULL;
}



static int fake_pool_conflict(void *context, int k)
{
    fake *f = context;
    int other = k ^ 16;
    return f->name[other][0] && get_ptr(f->rec[other] + SH_VT_REC_CACHE) == f->cache_vmtr;
}

static void records_sharing_a_key(void)
{
    fake f; fake_init(&f);
    sh_modvt_reset();
    for (int k = 4; k <= SH_MODVT_LAST_USED; ++k) {
        if (k == 17 || k == 18) continue;
        _snprintf_s(f.name[k], sizeof f.name[k], _TRUNCATE, "stock/%d", k);
    }
    put_ptr(f.rec[2] + SH_VT_REC_CACHE, f.cache_unique_vmtrs);
    sh_modvt_ops ops = { &f, f_ready, f_find, f_is_free, f_set, f_adopt, f_release, f_record, f_rebind, f_notice,
                         f_join, fake_pool_conflict };
    sh_modvt_family boards[] = {{"mods/example/a", "virtualtextures/a.pages", "A", "a", 1},
                                {"mods/example/b", "virtualtextures/b.pages", "B", "b", 1}};
    sh_modvt_result res;
    CHECK(sh_modvt_sync(boards, 2, &ops, "map", 1, &res) == 1 && res.registered == 1 && res.shared == 1);
    CHECK(f_is_free(&f,17) && f_find(&f,boards[0].name) == 18 && sh_modvt_served_squares(18) == 3);
    CHECK(sh_modvt_sync(boards+1, 1, &ops, "map", 1, &res) == 1 && sh_modvt_served_squares(18) == 2);
    /* A later native map assigns its existing record 2 to the material pool. Both boards relocate at a safe frame. */
    put_ptr(f.rec[2] + SH_VT_REC_CACHE, f.cache_vmtr);
    f.name[5][0] = 0;
    CHECK(sh_modvt_sync(boards, 2, &ops, "registration", 0, &res) == 1 && res.pending >= 1 && f.releases == 0);
    CHECK(sh_modvt_sync(boards, 2, &ops, "frame", 1, &res) == 1 && res.released == 1 && res.registered == 1 &&
          res.shared == 1 && f_find(&f,boards[0].name) == 5 && sh_modvt_served_squares(5) == 3);
    CHECK(f_is_free(&f,17) && f_is_free(&f,18) && !strcmp(f.name[1], "_vmtr") && f.name[2][0] && !f.notices);
    /* The build ids stay fixed when a second object needs more squares. */
    boards[0].members = 3;
    boards[1].members = 5;
    CHECK(sh_modvt_sync(boards, 2, &ops, "registration", 0, &res) == 1 && res.pending && !res.released && !f.notices);
    CHECK(sh_modvt_sync(boards, 2, &ops, "frame", 1, &res) == 1 && res.released == 1 && res.shared == 1 &&
          sh_modvt_served_squares(5) == 15);
    boards[1].members = 1;
    CHECK(sh_modvt_sync(boards, 2, &ops, "frame", 1, &res) == 1 && res.released == 1 &&
          sh_modvt_served_squares(5) == 7);
    CHECK(sh_modvt_sync(boards, 1, &ops, "frame", 1, &res) == 1 && res.released == 1 &&
          sh_modvt_served_squares(5) == 3 && !sh_modvt_guest_slots());
    CHECK(sh_modvt_sync(NULL, 0, &ops, "frame", 1, &res) == 0 && res.released == 1 && f_is_free(&f,5));
    strcpy_s(f.name[5], sizeof f.name[5], "stock/5");
    boards[0].preview = 1;
    CHECK(sh_modvt_sync(boards, 1, &ops, "frame", 1, &res) == 0 && res.full && !f.notices);
    boards[0].preview = 0;
    CHECK(sh_modvt_sync(boards, 1, &ops, "frame", 1, &res) == 0 && res.full && f.notices == 1);
    /* A preview occupying the only legal record must yield to a placement. */
    f.name[5][0] = 0;
    boards[0].preview = 1;
    boards[0].members = 0xffff;
    CHECK(sh_modvt_sync(boards, 1, &ops, "frame", 1, &res) == 1 && res.registered == 1);
    CHECK(sh_modvt_sync(boards, 2, &ops, "registration", 0, &res) == 1 && res.pending && !res.full);
    CHECK(sh_modvt_sync(boards, 2, &ops, "frame", 1, &res) == 1 && res.released == 1 &&
          f_find(&f, boards[1].name) == 5 && res.full == 1 && f.notices == 1);
    sh_modvt_reset();
}

static uint64_t request(unsigned record, unsigned level, unsigned x, unsigned y)
{
    return (UINT64_C(1) << 56) | ((uint64_t)level << 51) | (UINT64_C(1) << 35) |
           ((uint64_t)record << 30) | ((uint64_t)level << 26) | ((uint64_t)y << 14) | ((uint64_t)x << 2);
}

typedef struct cache_fixture {
    uint8_t pool[0xb0], physical[64 * 16], entries[8 * 16];
    unsigned short head;
    int slots;
} cache_fixture;

static void cache_init(cache_fixture *c)
{
    memset(c, 0, sizeof *c);
    c->head = 65535;
    put_ptr(c->pool + 8, c->physical);
    put_ptr(c->pool + 0x30, &c->head);
    put_ptr(c->pool + 0x38, c->entries);
    *(int *)(c->pool + 0x80) = 1;
    *(int *)(c->pool + 0x90) = 1067;
    *(int *)(c->pool + 0xa8) = 8192;
}

static void cache_add(cache_fixture *c, unsigned record, unsigned level, unsigned x, unsigned y, int locked)
{
    int i = c->slots++;
    unsigned key = (unsigned)(request(record, level, x, y) >> 2);
    memcpy(c->entries + i * 8, &key, 4);
    *(unsigned short *)(c->entries + i * 8 + 4) = 1;
    memcpy(c->entries + i * 8 + 6, &c->head, 2);
    c->head = (unsigned short)i;
    c->physical[i * 64] = (unsigned char)(1 | (locked ? 2 : 0));
    *(unsigned *)(c->physical + i * 64 + 8) = record;
    if (locked) ++*(int *)(c->pool + 0x90);
}

static char consume_feedback(void *context, const uint64_t *list, int *cursor, char flush, char lock_all)
{
    CHECK(!flush && !lock_all && list[0] == 4 && list[1] == 17 && list[5] == 42);
    CHECK(list[6] == 100 && list[7] == 101 && list[8] == 29 && list[9] == 30);
    *cursor = *(int *)context;
    return 7;
}

static void feedback_ownership(void)
{
    const uint64_t input[] = {2,17,0,0,0,42,29,30}, prefix[] = {100,101};
    for (int consumed = 0; consumed <= 4; ++consumed) {
        int cursor = 0;
        CHECK(sh_modvt_feedback_with_prefix(consume_feedback, &consumed, input, &cursor, prefix, 2) == 7);
        CHECK(cursor == (consumed > 2 ? consumed-2 : 0) && input[0] == 2 && input[6] == 29 && input[7] == 30);
    }
}

static void coarse_pages(void)
{
    CHECK(sh_modvt_served_cell(request(2,11,0,0), 1u << 15) && !sh_modvt_served_cell(request(2,11,0,0), 0));
    CHECK(sh_modvt_served_cell(request(2,10,1,0), 1u << 3) && !sh_modvt_served_cell(request(2,10,0,0), 1u << 3));
    CHECK(sh_modvt_served_cell(request(2,6,24,9), 1u << 7) && !sh_modvt_served_cell(request(2,6,24,9), 1u));
    cache_fixture c;
    sh_modvt_cells board[32] = {0};
    uint64_t a[6], b[3], ordered[16], batch[4];
    uint32_t both = (1u << 2) | (1u << 3);
    for (int i = 0; i < 6; ++i) a[i] = request(2, 11-i, 0, 0);
    for (int i = 0; i < 3; ++i) b[i] = request(3, 11-i, 0, 0);
    board[2].count = 6; board[2].ids = a;
    board[3].count = 3; board[3].ids = b;
    int count = sh_modvt_coarse_order(board, ordered, 16);
    CHECK(count == 9 && ordered[0] == a[0] && ordered[1] == b[0] && ordered[2] == a[1] && ordered[3] == b[1]);
    CHECK(sh_modvt_coarse_order(board, ordered, 1) == 1 && ordered[0] == a[0]);
    CHECK(sh_modvt_coarse_order(board, ordered, 16) == 9);
    CHECK(sh_modvt_lock_budget(8192, 20) == 1638 && sh_modvt_lock_budget(256, 20) == 51);
    CHECK(sh_modvt_lock_budget(8192, 0) == 0 && sh_modvt_lock_budget(-1, 20) == 0);
    cache_init(&c);
    cache_add(&c, 2, 11, 0, 0, 1);
    /* The captured single Tyrant square had exactly one lock after vt_lockPages and six occupied coarse cells. */
    int budget = sh_modvt_lock_budget(8192, 20);
    for (int i = 1; i < 6; ++i) {
        CHECK(sh_modvt_coarse_batch(c.pool, budget, a, 6, 1u<<2, batch, 4) == 1 && batch[0] == a[i]);
        cache_add(&c, 2, 11-i, 0, 0, 1);
    }
    CHECK(sh_modvt_coarse_batch(c.pool, budget, a, 6, 1u<<2, batch, 4) == 0);
    CHECK(*(int *)(c.pool + 0x90) == 1067 + 6);
    /* The same storage after restart, the other independent board, then a new square in a packed host. */
    cache_init(&c);
    CHECK(sh_modvt_coarse_batch(c.pool, budget, ordered, count, both, batch, 4) == 2 &&
          batch[0] == a[0] && batch[1] == b[0]);
    CHECK(sh_modvt_coarse_batch(c.pool, 1068, ordered, count, both, batch, 4) == 1);
    CHECK(sh_modvt_coarse_batch(c.pool, 1067, ordered, count, both, batch, 4) == 0);
    CHECK(sh_modvt_coarse_batch(c.pool, budget, ordered, count, 1u<<3, batch, 4) == 1 && batch[0] == b[0]);
    cache_add(&c, 2, 11, 0, 0, 1);
    cache_add(&c, 2, 10, 0, 0, 1);
    uint64_t packed[] = {a[0], a[1], a[2], request(2,9,1,0)};
    CHECK(sh_modvt_coarse_batch(c.pool, budget, packed, 4, both, batch, 4) == 2 && batch[0] == packed[2] &&
          batch[1] == packed[3]);
    /* The engine compares four record bits in this hash. Neither an existing page nor an aliased parent may be used. */
    cache_init(&c);
    cache_add(&c, 1, 11, 0, 0, 0);
    uint64_t aliased[] = {request(17,11,0,0), request(17,10,0,0)};
    CHECK(sh_modvt_page_state(c.pool, aliased[0]) == -1);
    CHECK(sh_modvt_coarse_batch(c.pool, budget, aliased, 2, 1u<<17, batch, 4) == 0 && c.physical[0] == 1);
    cache_add(&c, 2, 11, 0, 0, 0);
    CHECK(sh_modvt_page_state(c.pool, a[0]) == 1);
    CHECK(sh_modvt_coarse_batch(c.pool, budget, a, 6, 1u<<2, batch, 4) == 1 && batch[0] == a[0]);
}

static void image(const char *path)
{
    size_t sz = 0, total;
    uint8_t *base = test_image_read(path, &sz, NULL);
    wchar_t wide[MAX_PATH];
    const sh_build_identity *id;
    static sig_result results[SIG_RESULTS_MAX];
    const sig_result *ss, *vf, *bd, *rb, *vp, *vb, *jw, *fc;
    uint32_t fsys = 0, fupd = 0;
    sh_modvt_layout l;
    sh_modvt_binder b;
    sh_modvt_rebind r;
    sh_modvt_view v;
    uint32_t jobs;
    int vk;
    printf("-- %s\n", path);
    CHECK(base != NULL);
    if (!base) return;
    MultiByteToWideChar(CP_ACP, 0, path, -1, wide, MAX_PATH);
    id = sh_host_test_bind_image(base, wide);
    CHECK(id != NULL);
    if (!id) { free(base); return; }
    vk = id->vulkan;
    total = sig_db_count();
    sig_resolve_all(base, results, SIG_RESULTS_MAX);
    ss = find_sig(results, total, "VtSetSource");
    vf = find_sig(results, total, "VtForMaterial");
    bd = find_sig(results, total, "VtMaterialBind");
    rb = find_sig(results, total, "VtMaterialRebind");
    vp = find_sig(results, total, "VtViewPageTable");
    vb = find_sig(results, total, "VtViewFeedback");
    jw = find_sig(results, total, "JobsWaitAll");
    fc = find_sig(results, total, "VtFrameCall");
    const sig_result *consume = find_sig(results, total, "VtFrameFeedback"), *cells = find_sig(results, total, "VtCoarseCells");
    const sig_result *vmtr = find_sig(results, total, "VmtrFindOrCreate");
    CHECK(consume && cells && consume->rva == (vk ? 0x17E35DDu : 0x17E447Du) &&
          cells->rva == (vk ? 0x1859850u : 0x185A8B0u));
    CHECK(vmtr && vmtr->rva == (vk ? 0x1940040u : 0x1934A00u));
    if (consume) {
        int disp;
        memcpy(&disp, base + consume->rva + 29, 4);
        CHECK(base[consume->rva + 28] == 0xe8 && consume->rva + 33 + disp == (vk ? 0x17E5B10u : 0x17E6990u));
    }
    CHECK(ss && vf && bd && rb && vp && vb && jw && fc);
    if (!ss || !vf || !bd || !rb || !vp || !vb || !jw || !fc) { free(base); return; }
    CHECK(fc->rva == (vk ? 0x1558A79u : 0x1559E29u));
    CHECK(sh_modvt_decode_frame_call(base + fc->rva, 0x20, fc->rva, &fsys, &fupd) == 1 &&
          fupd == (vk ? 0x17E7AE0u : 0x17E89B0u) && fupd + 0x10 <= sz && sh_modvt_frame_head_ok(base + fupd, 0x10));
    CHECK(vp->rva == (vk ? 0x17B4578u : 0x17B5808u) && vb->rva == (vk ? 0x17B4643u : 0x17B58D3u) &&
          jw->rva == (vk ? 0x31BF50u : 0x31BAE0u));
    CHECK(ss->rva == (vk ? 0x185AC30u : 0x185BC90u));
    CHECK(vf->rva == (vk ? 0x17E8230u : 0x17E9100u));
    CHECK(bd->rva == (vk ? 0x16CCCF0u : 0x16CD9A0u));
    CHECK(rb->rva == (vk ? 0x16CCC80u : 0x16CD930u));
    CHECK(sh_modvt_decode_layout(base + ss->rva, 0xC0, ss->rva, base + vf->rva, 0xC0, vf->rva, &l) == 1);
    CHECK(sh_modvt_decode_view(base + vp->rva, 0x20, vp->rva, base + vb->rva, 0x20, vb->rva, &v) == 1);
    jobs = sh_modvt_decode_jobs(base + jw->rva, 0x40, jw->rva);
    CHECK(l.release_rva + 0x50 <= sz && sh_modvt_release_head_ok(base + l.release_rva, 0x50));
    CHECK(sh_modvt_decode_binder(base + bd->rva, 0xC0, bd->rva, &b) == 1);
    CHECK(sh_modvt_decode_rebind(base + rb->rva, 0x70, rb->rva, &r) == 1);
    {
        /* Sharing a record: the mega2 loader SetSource calls, with its idStr, and the loader's own constants. */
        sh_modvt_loader ld;
        CHECK(sh_modvt_decode_loader(base + ss->rva, 0x600, ss->rva, &ld) == 1 &&
              ld.loader_rva == (vk ? 0x1859BF0u : 0x185AC50u) && ld.loader_rva + 0x400 <= sz &&
              sh_modvt_loader_body_ok(base + ld.loader_rva, 0x400) == 1);
        if (vk) CHECK(ld.str_ctor_rva == 0x33A0F0u && ld.str_dtor_rva == 0x33A320u);
        else CHECK(ld.str_ctor_rva != 0 && ld.str_dtor_rva != 0 && ld.str_ctor_rva != ld.str_dtor_rva);
        printf("    mega2 loader 0x%X, idStr 0x%X / 0x%X\n", ld.loader_rva, ld.str_ctor_rva, ld.str_dtor_rva);
    }
    printf("    %s: VT system 0x%X, sync 0x%X, Release 0x%X, table sys+0x%X; binder feedback 0x%X, vec4 0x%X, "
           "texture 0x%X; rebind copy 0x%X, VT off 0x%X; view handles 0x%X 0x%X, record 1 0x%X; jobs 0x%X\n",
           vk ? "Vulkan" : "OpenGL", l.sys_rva, l.sync_rva, l.release_rva, l.table_off, b.feedback_rva, b.set_vec4_rva,
           b.set_texture_rva, r.copy_rva, r.vt_off_rva, v.pagetable_handle_rva, v.feedback_handle_rva,
           v.feedback_rec_rva, jobs);
    /* The cross-checks the install makes. */
    CHECK(r.sys_rva == l.sys_rva && r.vf_rva == vf->rva && r.binder_rva == bd->rva && v.feedback_fn_rva == b.feedback_rva &&
          fsys == l.sys_rva);
    if (vk) {
        CHECK(l.sys_rva == 0x66E0940u && l.sync_rva == 0x17E59F0u && l.release_rva == 0x1859480u && l.table_off == 0x8B00u);
        CHECK(b.feedback_rva == 0x1859780u && b.set_vec4_rva == 0x15B9560u && b.set_texture_rva == 0x15B93C0u &&
              r.copy_rva == 0x16C9BD0u && r.vt_off_rva == 0x5D490A0u);
        CHECK(v.pagetable_handle_rva == 0x3844FB8u && v.feedback_handle_rva == 0x38450D8u &&
              v.feedback_rec_rva == 0x66E0D98u && jobs == 0x5842040u);
    } else {
        CHECK(l.sys_rva == 0x4FE6120u && l.release_rva == 0x185A460u && l.table_off == 0xA400u);
        CHECK(b.feedback_rva == 0x185A7E0u && b.set_vec4_rva == 0x15BA410u && b.set_texture_rva == 0x15BA270u &&
              r.copy_rva == 0x16CA880u && r.vt_off_rva == 0x464E720u);
        CHECK(v.pagetable_handle_rva == 0x388CBD8u && v.feedback_handle_rva == 0x388CCF8u &&
              v.feedback_rec_rva == 0x4FE6640u && jobs != 0);
    }
    /* Record 1 is the record the table's first slot holds: VK sys+0x458, GL sys+0x520 (the strides). */
    CHECK(v.feedback_rec_rva == l.sys_rva + (vk ? 0x458u : 0x520u));
    /* SetSource gives flavor 0 the material-format cache and flavor 2 UniqueVmtrs
     * (VK sys+0xFCA0 / +0xFEB0, GL sys+0x115A0 / +0x11870): record 1's cache,
     * which a board adopts, is the first. */
    CHECK(ss->rva + 0x1000 <= sz && lea_to(base + ss->rva, 0x1000, ss->rva, l.sys_rva + (vk ? 0xFCA0u : 0x115A0u)));
    CHECK(lea_to(base + ss->rva, 0x1000, ss->rva, l.sys_rva + (vk ? 0xFEB0u : 0x11870u)));
    /* The detours' stolen bytes end in the security-cookie load, at +11 and +10. */
    CHECK(!memcmp(base + vf->rva + 11, "\x48\x8B\x05", 3) && !memcmp(base + bd->rva + 10, "\x48\x8B\x05", 3));
    free(base);
}

/* One salt at the root and as a composition of the content cache: a map that pins the composition pages the
 * family from that copy. With no placements, neither copy reserves a board. */
static void families_follow_the_map(void)
{
    char root[MAX_PATH], mods[MAX_PATH], own[MAX_PATH], placed[MAX_PATH], hash_own[65], hash_placed[65];
    static const char COMP[] = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
    const char *list[1];
    sh_modvt_family *fams = NULL;
    int n;
    printf("-- a board comes from the build the loaded map serves\n");
    CHECK(mt_temp_dir("modvt_place", root, sizeof root));
    _snprintf_s(mods, sizeof mods, _TRUNCATE, "%s\\mods", root);
    _snprintf_s(own, sizeof own, _TRUNCATE, "%s\\vtplace0", mods);
    _snprintf_s(placed, sizeof placed, _TRUNCATE, "%s\\content\\served\\%s", mt_cache_dir(mods), COMP);
    CreateDirectoryA(mods, NULL);
    put_mod(own, "vtplace0");
    mt_write(own, "virtual-textures\\fam_sq1.mega2", "root one");
    put_mod(placed, "vtplace0");
    mt_write(placed, "virtual-textures\\fam_sq1.mega2", "the map's own one");
    mt_write(placed, "virtual-textures\\fam_sq2.mega2", "the map's two");
    CHECK(build_folder(own, hash_own) && build_folder(placed, NULL));
    CHECK(mt_folder_as_view(placed));   /* a composition is a view over the content cache's files */
    strcpy_s(hash_placed, sizeof hash_placed, COMP);   /* a composition is named by its folder */
    sh_modserve_scope_enable(1);
    CHECK(sh_modserve_index_build(mods) == 2);
    CHECK(sh_modvt_collect(&fams) == 0 && !fams);
    CHECK(sh_modvt_collect_cached(&fams) == 0 && !fams);
    CHECK(sh_modserve_scope_set(NULL, 0, 1) >= 0);
    CHECK(sh_modserve_index_build(mods) == 2);
    sh_modvt_index_changed();
    CHECK(sh_modvt_collect(&fams) == 0 && !fams);
    CHECK(sh_modvt_collect_cached(&fams) == 0 && !fams);
    list[0] = hash_own;
    CHECK(sh_modserve_scope_set(list, 1, 1) >= 0);
    n = sh_modvt_collect(&fams);
    CHECK(n == 1 && !strcmp(fams[0].bundle_hash, hash_own) && fams[0].members == 0x1u);
    sh_modvt_families_free(fams, n);
    sh_modvt_index_changed();
    n = sh_modvt_collect_cached(&fams);
    CHECK(n == 1 && !strcmp(fams[0].bundle_hash, hash_own) && fams[0].members == 0x1u);
    sh_modvt_families_free(fams, n);
    list[0] = hash_placed;
    CHECK(sh_modserve_scope_set(list, 1, 1) >= 1);
    n = sh_modvt_collect(&fams);
    CHECK(n == 1 && !strcmp(fams[0].bundle_hash, hash_placed) && fams[0].members == 0x3u &&
          fams[0].bytes == strlen("the map's own one") + strlen("the map's two"));
    sh_modvt_families_free(fams, n);
    n = sh_modvt_collect_cached(&fams);
    CHECK(n == 1 && !strcmp(fams[0].bundle_hash, hash_placed) && fams[0].members == 0x3u &&
          fams[0].bytes == strlen("the map's own one") + strlen("the map's two"));
    sh_modvt_families_free(fams, n);
    CHECK(sh_modserve_scope_set(NULL, 0, 0) >= 0);
    sh_modserve_scope_enable(0);
    mt_remove_tree(root);
}

static void retention_pressure(void)
{
    const uint64_t gib = 1ull << 30;
    CHECK(!sh_modvt_retention_budget(0, 0, 0));
    CHECK(!sh_modvt_retention_budget(8*gib, 2*gib, 4*gib));
    CHECK(!sh_modvt_retention_budget(32*gib, 6*gib, 4*gib));
    CHECK(!sh_modvt_retention_budget(32*gib, 3*gib, 6*gib));
    CHECK(sh_modvt_retention_budget(8*gib, 3*gib, 4*gib) == gib);
    CHECK(sh_modvt_retention_budget(32*gib, 5*gib, 6*gib) == 3*gib);
    CHECK(sh_modvt_retention_budget(32*gib, 4*gib + gib/4, 6*gib) == gib);
    CHECK(sh_modvt_retention_budget(32*gib, 6*gib, 4*gib + gib/2) == 2*gib);
    CHECK(sh_modvt_retention_budget(32*gib, 6*gib, 4*gib + 3*gib/4) == 3*gib);
}

static void editor_buffers(void)
{
    char root[MAX_PATH], dir[MAX_PATH];
    const char *name = "virtualtextures/mods/vtbuffer/fam_sq1.mega2";
    const char *rel = "virtual-textures\\fam_sq1.mega2";
    const size_t n = SH_MODSERVE_CACHE_FILE;
    char *body = malloc(n + 1);
    unsigned char *first = NULL, *bytes = NULL;
    sh_modserve_vt_file *s = NULL, *next = NULL;
    size_t len = 0;
    printf("-- local editor Play returns a stream buffer only to the same source and session\n");
    CHECK(body && mt_temp_dir("vt_buffer", root, sizeof root));
    if (!body) return;
    memset(body, 'A', n);
    body[n] = 0;
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\vtbuffer", root);
    put_mod(dir, "vtbuffer");
    mt_write(dir, rel, body);
    CHECK(build_folder(dir, NULL));
    sh_modserve_scope_enable(1);
    CHECK(sh_modserve_index_build(root) == 1);
    CHECK(sh_modserve_open_stream(name, &first, &len, &s) == 1 && s && len == n);
    uint64_t serial = sh_modserve_vt_serial(s);
    CHECK(serial && !sh_modserve_vt_serial(NULL));
    sh_modserve_vt_begin(7, 1, n);
    sh_modserve_vt_close(s);
    sh_modserve_vt_end();
    CHECK(sh_modserve_vt_idle_bytes() == n);
    /* A spare buffer cannot be read by an ordinary stream, even from
     * another open of the same file while it is waiting for the editor. */
    CHECK(sh_modserve_open_stream(name, &bytes, &len, &next) == 1 && next && next != s && bytes != first);
    CHECK(sh_modserve_vt_serial(next) != serial);
    sh_modserve_vt_close(next);
    CHECK(sh_modserve_vt_idle_bytes() == n);
    CHECK(sh_modserve_scope_set(NULL, 0, 1) >= 0);
    CHECK(sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY) >= 0);
    CHECK(sh_modserve_open_stream(name, &bytes, &len, &next) == 0 && !next && !bytes);
    CHECK(sh_modserve_vt_idle_bytes() == n);
    CHECK(sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR) >= 0);
    CHECK(sh_modserve_scope_set(NULL, 0, 0) >= 0);
    sh_modserve_vt_begin(7, 0, n);
    CHECK(sh_modserve_open_stream(name, &bytes, &len, &next) == 1 && next == s && bytes == first && len == n);
    CHECK(sh_modserve_vt_serial(next) == serial);
    CHECK(!sh_modserve_vt_idle_bytes());
    sh_modserve_vt_end();

    /* An unrelated pack can appear, then disappear, changing file positions.
     * Preserve this member's original identity through both publications. */
    {
        char adjacent[MAX_PATH];
        int changed = 0;
        _snprintf_s(adjacent, sizeof adjacent, _TRUNCATE, "%s\\adjacent", root);
        put_mod(adjacent, "adjacent");
        mt_write(adjacent, "images\\one.bimage", "one");
        CHECK(build_folder(adjacent, NULL));
        CHECK(sh_modserve_index_commit(sh_modserve_index_prepare(), &changed) == 2 && changed);
        mt_remove_tree(adjacent);
        CHECK(sh_modserve_index_commit(sh_modserve_index_prepare(), &changed) == 1 && changed);
        sh_modserve_vt_begin(7, 1, n);
        sh_modserve_vt_close(next);
        sh_modserve_vt_end();
        sh_modserve_vt_begin(7, 0, n);
        CHECK(sh_modserve_open_stream(name, &bytes, &len, &next) == 1 && next == s);
        CHECK(sh_modserve_vt_serial(next) == serial && bytes == first && !sh_modserve_vt_idle_bytes());
        sh_modserve_vt_end();
        /* A revision of the owning bundle must still start cold. */
        mt_write(dir, "images\\one.bimage", "own revision");
        CHECK(build_folder(dir, NULL));
        CHECK(sh_modserve_index_commit(sh_modserve_index_prepare(), &changed) == 1 && changed);
        sh_modserve_vt_begin(7, 1, n);
        sh_modserve_vt_close(next);
        sh_modserve_vt_end();
        sh_modserve_vt_begin(7, 0, n);
        CHECK(sh_modserve_open_stream(name, &bytes, &len, &next) == 1 && next && next != s);
        CHECK(sh_modserve_vt_serial(next) != serial && sh_modserve_vt_idle_bytes() == n);
        serial = sh_modserve_vt_serial(next);
        sh_modserve_vt_end();
    }

    /* Edit the member without changing the length. No old handle pins the path. */
    sh_modserve_vt_begin(7, 1, n);
    sh_modserve_vt_close(next);
    sh_modserve_vt_end();
    body[n - 1] = 'B';
    mt_write(dir, rel, body);
    sh_modserve_vt_begin(7, 0, n);
    CHECK(sh_modserve_open_stream(name, &bytes, &len, &s) == 1 && s && len == n && bytes[n - 1] == 'B');
    CHECK(sh_modserve_vt_serial(s) && sh_modserve_vt_serial(s) != serial);
    sh_modserve_vt_end();
    sh_modserve_vt_begin(7, 1, n - 1);
    sh_modserve_vt_close(s);
    sh_modserve_vt_end();
    CHECK(!sh_modserve_vt_idle_bytes());
    for (int i = 0; i < 4; ++i) {
        CHECK(sh_modserve_open_stream(name, &bytes, &len, &s) == 1 && s);
        sh_modserve_vt_begin(7, 1, n);
        sh_modserve_vt_close(s);
        sh_modserve_vt_end();
        CHECK(sh_modserve_vt_idle_bytes() == n);
        if (i == 0) sh_modserve_vt_trim(7, n - 1);
        if (i == 1) sh_modserve_vt_trim(8, n);
        if (i == 2) {
            CHECK(sh_modserve_index_build(root) == 1);
            sh_modserve_vt_begin(7, 0, n);
            CHECK(sh_modserve_open_stream(name, &bytes, &len, &next) == 1 && next && next != s);
            sh_modserve_vt_close(next);
            sh_modserve_vt_end();
        }
        if (i == 3) {
            /* A published launch has no editor session, even for identical files. */
            sh_modserve_vt_begin(0, 1, n);
            CHECK(!sh_modserve_vt_idle_bytes());
            CHECK(sh_modserve_open_stream(name, &bytes, &len, &next) == 1 && next);
            sh_modserve_vt_close(next);
            sh_modserve_vt_end();
        }
        CHECK(!sh_modserve_vt_idle_bytes());
    }
    sh_modserve_scope_enable(0);
    free(body);
    mt_remove_tree(root);
}

static void mod_board_and_vmtr_rules(void)
{
    printf("-- mod board and stock vmtr skip rules\n");
    CHECK(sh_modvt_is_mod_board_name("mods/waw2016p/surfaces") == 1);
    CHECK(sh_modvt_is_mod_board_name("MODS/exo5mlm7/body") == 1);
    CHECK(sh_modvt_is_mod_board_name("mods\\s2qxwib8\\eternal-weapons") == 1);
    CHECK(sh_modvt_is_mod_board_name("mods/") == 0);
    CHECK(sh_modvt_is_mod_board_name("_vmtr") == 0);
    CHECK(sh_modvt_is_mod_board_name("maps/dev/snap_box") == 0);
    CHECK(sh_modvt_is_mod_board_name("") == 0);
    CHECK(sh_modvt_is_mod_board_name(NULL) == 0);

    CHECK(sh_modvt_skip_stock_vmtr("mods/waw2016p/surfaces/gun/mc_mtl_weapon_bar", "_vmtr") == 1);
    CHECK(sh_modvt_skip_stock_vmtr("mods/exo5mlm7/body/surface21", "mods/exo5mlm7/body") == 1);
    CHECK(sh_modvt_skip_stock_vmtr("textures/custom/mat", "mods/exo5mlm7/body") == 1);
    CHECK(sh_modvt_skip_stock_vmtr("models/characters/imp/imp_body", "_vmtr") == 0);
    CHECK(sh_modvt_skip_stock_vmtr("models/characters/imp/imp_body", NULL) == 0);
    CHECK(sh_modvt_skip_stock_vmtr(NULL, NULL) == 0);
}

static int g_dead_rebind_mat_skip;
static void *g_dead_rebind_target;

static int sm_rebind_with_dead(void *c, void *material, int k, const char *name)
{
    if (g_dead_rebind_target && material == g_dead_rebind_target) {
        g_dead_rebind_mat_skip++;
        return -1;
    }
    return sm_rebind(c, material, k, name);
}

static void test_audit_107_vt(void)
{
    char root[MAX_PATH], mods[MAX_PATH], a[MAX_PATH], b[MAX_PATH];
    fake f;
    sh_modvt_result res;
    sh_modvt_bind_ops bops;
    sh_modvt_ops ops;
    shared_material mb, mb_dead;
    float v[4];
    int k;

    printf("-- audit #107 regressions: guest-to-dedicated mapping restore, guest rebuild rebind, g_mats pruning\n");
    CHECK(mt_temp_dir("sh_vt_107", root, sizeof root));
    _snprintf_s(mods, sizeof mods, _TRUNCATE, "%s\\mods", root);
    _snprintf_s(a, sizeof a, _TRUNCATE, "%s\\a", mods);
    _snprintf_s(b, sizeof b, _TRUNCATE, "%s\\b", mods);
    put_mod(a, "vt107aa0");
    mt_write(a, "virtual-textures\\fam_sq1.mega2", "host square one");
    put_mod(b, "vt107bb0");
    mt_write(b, "virtual-textures\\fam_sq1.mega2", "guest build h1");
    CHECK(build_folder(a, NULL) && build_folder(b, NULL));
    CHECK(sh_modserve_index_build(mods) == 2);

    sh_modvt_reset();
    fake_init(&f);
    for (k = 2; k <= 29; ++k) {
        _snprintf_s(f.name[k], sizeof f.name[k], _TRUNCATE, "maps/stock/%d", k);
        _snprintf_s(f.path[k], sizeof f.path[k], _TRUNCATE, "virtualtextures/maps/stock/%d.pages", k);
    }
    bops = g_bops;
    bops.mapping_handle = (void *)(uintptr_t)H_MAPPING;
    bops.get_vec4 = sm_get;
    memset(&ops, 0, sizeof ops);
    ops.context = &f;
    ops.ready = f_ready; ops.find = f_find; ops.is_free = f_is_free;
    ops.set_source = f_set; ops.adopt_cache = f_adopt; ops.release = f_release;
    ops.record = f_record; ops.rebind = sm_rebind_with_dead; ops.notice = f_notice; ops.join = f_join;

    /* Host takes record 30 (sq 1); guest B (H1) joins record 30 at sq 2 (x shifted by +0.25). */
    g_dead_rebind_target = NULL;
    g_dead_rebind_mat_skip = 0;
    {
        sh_modvt_family *fams = NULL;
        int n = sh_modvt_collect(&fams);
        CHECK(sh_modvt_sync(fams, n, &ops, "frame", 1, &res) == 1 && res.registered == 1 && res.shared == 1);
        sh_modvt_families_free(fams, n);
    }
    sm_init(&mb, "mods/vt107bb0/fam", 0.0625f, 0.0625f, 0.125f, 0.0f);
    sm_init(&mb_dead, "mods/vt107bb0/fam", 0.0625f, 0.0625f, 0.125f, 0.0f);
    CHECK(sh_modvt_rebind_guest(&ops, &mb, 30, "mods/vt107bb0/fam") == 1);
    CHECK(sh_modvt_rebind_guest(&ops, &mb_dead, 30, "mods/vt107bb0/fam") == 1);
    CHECK(sh_modvt_material_count("mods/vt107bb0/fam") == 2);
    sm_mapping(&mb, v);
    CHECK(v[2] == 0.375f && v[3] == 0.0f); /* shifted from sq1 (0.125) to sq2 (0.375) */

    /* #10 & #11: Update guest B to build H2 on the SAME record 30 while mb_dead is purged.
     * H2 moves to sq 3 (x shifted to 0.625), mb is rebound immediately, and mb_dead is pruned from g_mats. */
    mt_write(b, "virtual-textures\\fam_sq1.mega2", "guest build h2 updated bytes");
    CHECK(build_folder(b, NULL));
    CHECK(sh_modserve_index_build(mods) == 2);
    g_dead_rebind_target = &mb_dead;
    {
        sh_modvt_family *fams = NULL;
        int n = sh_modvt_collect(&fams);
        CHECK(sh_modvt_sync(fams, n, &ops, "frame", 1, &res) == 1 && res.shared == 1 && res.rebound == 1);
        sh_modvt_families_free(fams, n);
    }
    CHECK(g_dead_rebind_mat_skip == 1 && sh_modvt_material_count("mods/vt107bb0/fam") == 1);
    sm_mapping(&mb, v);
    CHECK(v[2] == 0.625f && v[3] == 0.0f); /* shifted from base 0.125 to sq3 (0.625) */

    /* Also verify sh_modvt_rebind_guest itself rebinds when guest_gen advances on the same record. */
    mt_write(b, "virtual-textures\\fam_sq1.mega2", "guest build h3 more bytes");
    CHECK(build_folder(b, NULL));
    CHECK(sh_modserve_index_build(mods) == 2);
    {
        sh_modvt_ops no_rebind = ops;
        sh_modvt_family *fams = NULL;
        int n = sh_modvt_collect(&fams);
        no_rebind.rebind = NULL; /* simulate mv_scan_guests doing the rebind later */
        CHECK(sh_modvt_sync(fams, n, &no_rebind, "frame", 1, &res) == 1 && res.shared == 1);
        sh_modvt_families_free(fams, n);
    }
    CHECK(*(int *)(mb.bytes + SH_VT_MAT_RECORD) == 30 && *(int *)(mb.bytes + SH_VT_MAT_RECTYPE) == 2);
    CHECK(sh_modvt_rebind_guest(&ops, &mb, 30, "mods/vt107bb0/fam") == 1);
    sm_mapping(&mb, v);
    CHECK(v[2] == 0.875f && v[3] == 0.0f); /* sq4 (0.875) */

    /* #9: Transition guest B to a dedicated record (free record 29, release host 30):
     * virtualMapping must restore from shifted 0.875 back to base 0.125. */
    f.name[29][0] = f.path[29][0] = 0;
    f.name[30][0] = f.path[30][0] = 0; /* host record 30 lost -> guest B gets dedicated record 29 */
    mt_remove_tree(a);
    CHECK(sh_modserve_index_build(mods) == 1);
    {
        sh_modvt_family *fams = NULL;
        int n = sh_modvt_collect(&fams);
        CHECK(sh_modvt_sync(fams, n, &ops, "frame", 1, &res) == 1 && res.registered == 1 && res.rebound == 1);
        sh_modvt_families_free(fams, n);
    }
    sm_mapping(&mb, v);
    CHECK(v[2] == 0.125f && v[3] == 0.0f);

    g_dead_rebind_target = NULL;
    sh_modvt_reset();
    mt_remove_tree(root);
}

static shared_material *g_held_skin, *g_held_late;
static int g_held_calls;
static const char g_skin_request[] = "generated/decls/material/mods/vttrackb/skin.decl";
static const char g_late_request[] = "generated/decls/material/mods/vttrackb/late.decl";

static int sm_held(const char *type, const char *name, void **out, unsigned *state, unsigned *life)
{
    ++g_held_calls;
    *out = NULL;
    *state = *life = 0;
    if (strcmp(type, "material")) return -1;
    if (!strcmp(name, "mods/vttrackb/skin")) *out = g_held_skin;
    if (!strcmp(name, "mods/vttrackb/late")) *out = g_held_late;
    return *out != NULL;
}

static int sm_pass(const sh_modvt_ops *ops, const char *phase)
{
    sh_modvt_family *fams = NULL;
    int n = sh_modvt_collect_cached(&fams);
    int result = sh_modvt_sync(fams, n, ops, phase, 1, NULL);
    sh_modvt_families_free(fams, n);
    return result;
}

static void material_index(void)
{
    int one, two, a, b;
    sh_material_query q[4] = {0}, *heads[4];
    const char *names[] = { "Mods\\ONE/a-B", "mods/one/A_b", "other", "mods/one/a_b" };
    for (int i = 0; i < 4; ++i) {
        q[i].manager = i == 3 ? &two : &one;
        q[i].name = names[i];
        q[i].hash = sh_material_hash(names[i]);
    }
    q[2].hash = q[0].hash; /* Deliberate collision. */
    CHECK(sh_material_index(q, 4, &one, &a, 4, heads) == 3);
    CHECK(sh_material_match(heads, 4, 1, &a, "mods/one/a_b") == 2);
    CHECK(sh_material_match(heads, 4, 2, &b, "mods/one/a-b") == 0);
    CHECK(q[0].object == &a && q[1].object == &a && q[2].row == -1 && !q[3].object);
    CHECK(sh_material_current(q, &one, &a, 4, &a, "MODS/ONE/A_B"));
    CHECK(!sh_material_current(q, &two, &a, 4, &a, q->name));
    CHECK(!sh_material_current(q, &one, &b, 4, &a, q->name));
    CHECK(!sh_material_current(q, &one, &a, 4, &b, q->name));
    CHECK(!sh_material_current(q, &one, &a, 4, &a, "new/name"));
    CHECK(!sh_material_current(q + 2, &one, &a, 5, NULL, NULL));
    CHECK(sh_material_index(q, 4, &two, &b, 1, heads) == 1);
    CHECK(sh_material_match(heads, 4, 0, &b, names[0]) == 1 && q[3].object == &b);
}

static int g_batches;
static int sm_batch(sh_material_query *q, int count)
{
    int n = 0;
    for (int i = 0; i < count; ++i) {
        if (!q[i].name) continue;
        CHECK(q[i].hash == sh_material_hash(q[i].name) && !strcmp(q[i].type, "material"));
        ++n;
    }
    ++g_batches;
    return n == 2;
}

static int sm_result(const sh_material_query *q, void **out, unsigned *state, unsigned *life)
{
    if (strstr(q->name, "late")) return -1; /* List changed during replay. */
    return sm_held(q->type, q->name, out, state, life);
}

static void incremental_guests(void)
{
    static fake f;
    sh_modvt_ops ops = { &f, f_ready, f_find, f_is_free, f_set, f_adopt, f_release, f_record,
                         sm_rebind, f_notice, f_join, NULL, sm_held, sm_batch, sm_result };
    char root[MAX_PATH], mods[MAX_PATH], a[MAX_PATH], b[MAX_PATH], host[65];
    const char *list[] = { host };
    shared_material skin, late;
    float v[4];
    printf("-- shared VT material lookups follow provider reads, board generations and map scope\n");
    CHECK(mt_temp_dir("modvt_track", root, sizeof root));
    _snprintf_s(mods, sizeof mods, _TRUNCATE, "%s\\mods", root);
    _snprintf_s(a, sizeof a, _TRUNCATE, "%s\\a", mods);
    _snprintf_s(b, sizeof b, _TRUNCATE, "%s\\b", mods);
    put_mod(a, "vttracka");
    put_mod(b, "vttrackb");
    mt_write(a, "virtual-textures\\fam_sq1.mega2", "a");
    mt_write(a, "materials\\host.decl", "{\n}\n");
    mt_write(b, "virtual-textures\\fam_sq1.mega2", "b");
    mt_write(b, "materials\\skin.decl", "{\n}\n");
    mt_write(b, "materials\\late.decl", "{\n}\n");
    CHECK(build_folder(a, host) && build_folder(b, NULL));
    sh_modvt_reset();
    sh_modserve_set_index_listener(sh_modvt_index_changed);
    CHECK(sh_modserve_index_build(mods) == 2);
    fake_init(&f);
    for (int k = 4; k < 30; ++k)
        _snprintf_s(f.name[k], sizeof f.name[k], _TRUNCATE, "maps/stock/%d", k);
    g_held_calls = 0;
    g_held_skin = &skin;
    g_held_late = NULL;
    sm_init(&skin, "mods/vttrackb/fam", 0.0625f, 0.0625f, 0.125f, 0.0f);
    CHECK(sm_pass(&ops, "editor") == 1 && sh_modvt_guest_count() == 1);
    CHECK(sh_modvt_bind_pending(&ops) == 1 && g_held_calls == 2);
    CHECK(g_batches == 1);
    g_held_calls = 0;
    CHECK(sm_pass(&ops, "place in map") == 1 && sm_pass(&ops, "frame") == 1);
    sh_modvt_served("generated/decls/material/mods/vttracka/host.decl");
    sh_modvt_served("generated/decls/entitydef/mods/vttrackb/skin.decl");
    CHECK(sh_modvt_bind_pending(&ops) == 0 && !g_held_calls);
    /* Reparse at the same address, even with matching record fields. */
    sm_init(&skin, "mods/vttrackb/fam", 0.0625f, 0.0625f, 0.0f, 0.0f);
    *(int *)(skin.bytes + SH_VT_MAT_RECORD) = 30;
    *(int *)(skin.bytes + SH_VT_MAT_RECTYPE) = 2;
    sh_modvt_served(g_skin_request);
    sh_modvt_served(g_skin_request);
    CHECK(sh_modvt_bind_pending(&ops) == 1 && g_held_calls == 1);
    sm_mapping(&skin, v);
    CHECK(v[2] == 0.25f);
    /* A completed native bind after the read already owns the new block. */
    sh_modvt_served(g_skin_request);
    CHECK(sm_rebind(&f, &skin, 30, "mods/vttrackb/fam") == 1);
    CHECK(sh_modvt_bind_pending(&ops) == 0 && g_held_calls == 2);
    g_held_calls = 0;
    /* A worker's read can precede completion, without another pass. */
    sh_modvt_served(g_late_request);
    CHECK(sh_modvt_bind_pending(&ops) == 0 && g_held_calls == 1);
    CHECK(sh_modvt_bind_pending(&ops) == 0 && g_held_calls == 2);
    sm_init(&late, "mods/vttrackb/fam", 0.0625f, 0.0625f, 0.125f, 0.0f);
    g_held_late = &late;
    CHECK(sh_modvt_bind_pending(&ops) == 1 && g_held_calls == 3);
    CHECK(sh_modvt_bind_pending(&ops) == 0 && g_held_calls == 3);
    /* A replaced guest is remapped on the same host. */
    mt_write(b, "virtual-textures\\fam_sq1.mega2", "b updated");
    CHECK(build_folder(b, NULL) && sh_modserve_index_build(mods) == 2);
    CHECK(sm_pass(&ops, "frame") == 1);
    CHECK(sh_modvt_bind_pending(&ops) == 0 && g_held_calls == 5);
    sm_mapping(&skin, v);
    CHECK(v[2] == 0.5f);
    CHECK(sh_modvt_guest_slots() == 2); /* stale placement still occupies its squares */
    /* Withdrawal recreates the owner alone at the frame boundary. */
    sh_modserve_scope_enable(1);
    CHECK(sh_modserve_scope_set(list, 1, 1) >= 0);
    CHECK(sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY) >= 0);
    sh_modvt_served(g_skin_request);
    CHECK(sm_pass(&ops, "play") == 1 && sh_modvt_guest_slots() == 0);
    CHECK(sh_modvt_bind_pending(&ops) == 0 && g_held_calls == 6); /* check the owner only */
    CHECK(sh_modserve_scope_set(NULL, 0, 0) >= 0);
    sh_modserve_scope_enable(0);
    CHECK(sm_pass(&ops, "map") == 1);
    CHECK(sh_modvt_bind_pending(&ops) == 0 && g_held_calls == 8);
    /* Publication after a read must not lose a same-slot reparse. */
    sm_init(&skin, "mods/vttrackb/fam", 0.0625f, 0.0625f, 0.125f, 0.0f);
    *(int *)(skin.bytes + SH_VT_MAT_RECORD) = 30;
    *(int *)(skin.bytes + SH_VT_MAT_RECTYPE) = 2;
    sh_modvt_served(g_skin_request);
    sh_modvt_index_changed();
    CHECK(sm_pass(&ops, "frame") == 1);
    CHECK(sh_modvt_bind_pending(&ops) == 1 && g_held_calls == 10);
    sm_mapping(&skin, v);
    CHECK(v[2] == 0.375f); /* the stale reservation was released */
    g_held_calls = 0;
    /* Recycled record between the pass and its frame. */
    sh_modvt_served(g_skin_request);
    strcpy_s(f.name[30], sizeof f.name[30], "maps/stock/other");
    CHECK(sh_modvt_bind_pending(&ops) == 0 && !g_held_calls);
    f.name[30][0] = f.path[30][0] = 0;
    CHECK(sm_pass(&ops, "frame") == 1);
    CHECK(sh_modvt_guest_slots() == 1); /* the old record no longer owns either placement */
    (void)sh_modvt_bind_pending(&ops);
    CHECK(g_held_calls == 2);
    /* A catalog material already parsed before its dedicated preview record existed. */
    sh_modvt_reset();
    fake_init(&f);
    sh_modserve_scope_enable(1);
    CHECK(sh_modserve_scope_set(NULL, 0, 1) >= 0);
    sh_modserve_view preview = {0};
    char hash[65];
    CHECK(build_folder(b, hash));
    preview.hash = hash;
    CHECK(sh_modserve_vt_preview(&preview));
    sm_init(&skin, "mods/vttrackb/fam", 0.0625f, 0.0625f, 0.125f, 0.0f);
    g_held_late = NULL;
    CHECK(sm_pass(&ops, "frame") == 1 && !sh_modvt_guest_count());
    CHECK(sh_modvt_bind_pending(&ops) == 1 && *(int *)(skin.bytes + SH_VT_MAT_RECORD) == 4);
    CHECK(sh_modserve_vt_preview(NULL) && sm_pass(&ops, "frame") == 0);
    CHECK(sh_modserve_scope_set(NULL, 0, 0) >= 0);
    sh_modserve_scope_enable(0);
    sh_modserve_set_index_listener(NULL);
    sh_modvt_reset();
    mt_remove_tree(root);
}

int main(int argc, char **argv)
{
    int i;
    g_echo_log = GetEnvironmentVariableA("MODVT_ECHO", NULL, 0) != 0;
    mod_board_and_vmtr_rules();
    feedback_ownership();
    records_sharing_a_key();
    coarse_pages();
    member_rule();
    decode_helpers();
    plain_map();
    retention_pressure();
    editor_buffers();
    families();
    shared_records();
    shared_helpers();
    detours();
    families_follow_the_map();
    test_audit_107_vt();
    material_index();
    incremental_guests();
    if (argc < 2) printf("[skip] the executables (pass DOOMx64vk.exe and DOOMx64.exe)\n");
    for (i = 1; i < argc; ++i) image(argv[i]);
    printf("modvt_test: %d of %d checks passed\n", g_checks - g_failed, g_checks);
    return g_failed ? 1 : 0;
}
