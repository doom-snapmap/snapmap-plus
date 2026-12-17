/* asset_stage_material_test.c -- the Asset Workbench "material" stage (asset_stage_material.c) through the
 * ext 41 assets slot: `meta` for a material decl (channels, references, parms, flags, the virtualmapping
 * rectangle), an atlas-only material, an image and a decal (bimage header, mips, sibling channel maps); and
 * `channel` (a bounded PNG data URI whose pixels are checked after decoding it again), its failure
 * sentences, and a leak loop. Synthetic containers are written to a temporary base folder; with
 * doom=<game dir> the installed 13954591 archives are also swept read-only, timing every decode. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/backend/imgpreview.c"
#include "../src/backend/raw_deflate.h"
#include "../src/backend/asset_inspect.h"
#include "../src/backend/asset_export.h"
#include "../src/backend/vt_channel.h"
#define PSAPI_VERSION 2
#include <psapi.h>

static int failures;

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        failures++; \
    } \
} while (0)

static wchar_t g_root[MAX_PATH];
void backend_log(const char *msg) { (void)msg; }
const wchar_t *sh_host_dir(void) { return g_root; }
const char *sh_megapreview_name_at(int index) { (void)index; return NULL; }
int sh_preview_publish(unsigned long generation, const unsigned char *rgba, unsigned w, unsigned h)
{ (void)generation; (void)rgba; (void)w; (void)h; return SH_PREVIEW_PUBLISHED; }

/* ---- fixture writers (the .index / .pindex layout imgpreview_pindex_test.c documents) ---- */

typedef struct { const char *type, *name; unsigned long long off; unsigned usz, csz; unsigned char sel; } row_t;

static void put_le32(unsigned char *p, unsigned v)
{ p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); p[2] = (unsigned char)(v >> 16); p[3] = (unsigned char)(v >> 24); }
static void put_be32(unsigned char *p, unsigned v)
{ p[0] = (unsigned char)(v >> 24); p[1] = (unsigned char)(v >> 16); p[2] = (unsigned char)(v >> 8); p[3] = (unsigned char)v; }
static void put_be64(unsigned char *p, unsigned long long v)
{ for (int i = 7; i >= 0; --i) { p[i] = (unsigned char)v; v >>= 8; } }

static unsigned char g_buf[64 * 1024];

static size_t build_index(const row_t *rows, int n)
{
    memset(g_buf, 0, sizeof g_buf);
    g_buf[0] = 0x05; memcpy(g_buf + 1, "SER", 3);
    put_be32(g_buf + 0x20, (unsigned)n);
    size_t o = 0x28;
    for (int i = 0; i < n; ++i) {
        const char *f[3] = { rows[i].type, rows[i].name, "payload/path" };
        for (int k = 0; k < 3; ++k) {
            unsigned l = (unsigned)strlen(f[k]);
            put_le32(g_buf + o, l); o += 4;
            memcpy(g_buf + o, f[k], l); o += l;
        }
        put_be64(g_buf + o, rows[i].off);
        put_be32(g_buf + o + 8, rows[i].usz);
        put_be32(g_buf + o + 12, rows[i].csz);
        g_buf[o + 20] = rows[i].sel;
        o += (i + 1 < n) ? 25 : 21;
    }
    return o;
}

static void base_path(wchar_t *out, size_t cap, const wchar_t *leaf)
{
    _snwprintf_s(out, cap, _TRUNCATE, L"%ls\\base\\%ls", g_root, leaf);
}

static int write_file(const wchar_t *leaf, const void *bytes, size_t n)
{
    wchar_t p[MAX_PATH];
    base_path(p, MAX_PATH, leaf);
    HANDLE h = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    DWORD put = 0;
    int ok = WriteFile(h, bytes, (DWORD)n, &put, NULL) && put == (DWORD)n;
    CloseHandle(h);
    return ok;
}

static void remove_file(const wchar_t *leaf)
{
    wchar_t p[MAX_PATH];
    base_path(p, MAX_PATH, leaf);
    DeleteFileW(p);
}

static int write_index(const wchar_t *leaf, const row_t *rows, int n)
{
    return write_file(leaf, g_buf, build_index(rows, n));
}

/* ---- synthetic bimages ---- */

typedef struct { unsigned level, face, w, h; const unsigned char *data; unsigned size; } mip_t;

/* A bimage: +0x04 "\x07MIB", +0x08 BE type, +0x0C BE width, +0x10 BE height, +0x18 BE mips, +0x20 LE format,
 * mip records from +0x2A (BE level, face, w, h, size, then the bytes). */
static size_t build_bimage(unsigned char *out, unsigned type, unsigned w, unsigned h, unsigned fmt,
                           const mip_t *mips, int n)
{
    memset(out, 0, 0x2A);
    memcpy(out + 4, "\x07MIB", 4);
    put_be32(out + 0x08, type);
    put_be32(out + 0x0C, w);
    put_be32(out + 0x10, h);
    put_be32(out + 0x18, (unsigned)n);
    put_le32(out + 0x20, fmt);
    size_t o = 0x2A;
    for (int i = 0; i < n; ++i) {
        put_be32(out + o, mips[i].level); put_be32(out + o + 4, mips[i].face);
        put_be32(out + o + 8, mips[i].w); put_be32(out + o + 12, mips[i].h);
        put_be32(out + o + 16, mips[i].size);
        memcpy(out + o + 20, mips[i].data, mips[i].size);
        o += 20 + mips[i].size;
    }
    return o;
}

/* ---- PNG check: base64 -> chunks -> stored zlib -> RGBA ---- */

static int b64v(char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    return c == '+' ? 62 : c == '/' ? 63 : -1;
}
static unsigned rd32(const unsigned char *p) { return (unsigned)p[0] << 24 | (unsigned)p[1] << 16 | (unsigned)p[2] << 8 | p[3]; }

/* Finds "uri":"data:image/png;base64,..." in `json`, decodes it, and returns w*h RGBA (caller frees). */
static unsigned char *png_pixels(const char *json, unsigned *w, unsigned *h)
{
    static const char tag[] = "\"uri\":\"data:image/png;base64,";
    const char *s = json ? strstr(json, tag) : NULL;
    if (!s) return NULL;
    s += sizeof tag - 1;
    const char *e = strchr(s, '"');
    if (!e) return NULL;
    size_t n = (size_t)(e - s), o = 0;
    unsigned char *png = (unsigned char *)malloc(n), *rgba = NULL, *z = NULL, *raw = NULL;
    if (!png) return NULL;
    for (size_t i = 0; i + 3 < n; i += 4) {
        int a = b64v(s[i]), b = b64v(s[i + 1]), c = s[i + 2] == '=' ? 0 : b64v(s[i + 2]), d = s[i + 3] == '=' ? 0 : b64v(s[i + 3]);
        if (a < 0 || b < 0 || c < 0 || d < 0) goto out;
        unsigned v = (unsigned)a << 18 | (unsigned)b << 12 | (unsigned)c << 6 | (unsigned)d;
        png[o++] = (unsigned char)(v >> 16);
        if (s[i + 2] != '=') png[o++] = (unsigned char)(v >> 8);
        if (s[i + 3] != '=') png[o++] = (unsigned char)v;
    }
    if (o < 33 || memcmp(png, "\x89PNG\r\n\x1a\n", 8) != 0 || memcmp(png + 12, "IHDR", 4) != 0) goto out;
    *w = rd32(png + 16); *h = rd32(png + 20);
    if (!*w || !*h || png[24] != 8 || png[25] != 6) goto out;
    z = (unsigned char *)malloc(o);
    size_t zn = 0, at = 8;
    int ended = 0;
    while (z && at + 12 <= o) {
        unsigned len = rd32(png + at);
        if (at + 12 + len > o) goto out;
        if (memcmp(png + at + 4, "IDAT", 4) == 0) { memcpy(z + zn, png + at + 8, len); zn += len; }
        if (memcmp(png + at + 4, "IEND", 4) == 0) { ended = 1; break; }
        at += 12 + len;
    }
    if (!z || !ended || zn < 6 || (z[0] & 0x0F) != 8) goto out;
    size_t stride = (size_t)*w * 4u + 1u, want = stride * *h;
    raw = (unsigned char *)malloc(want);
    if (!raw || sh_inflate_raw(z + 2, zn - 6, raw, want) != want) goto out;
    rgba = (unsigned char *)malloc((size_t)*w * *h * 4u);
    if (!rgba) goto out;
    for (unsigned y = 0; y < *h; ++y) {
        if (raw[y * stride] != 0) { free(rgba); rgba = NULL; goto out; }
        memcpy(rgba + (size_t)y * *w * 4u, raw + y * stride + 1, (size_t)*w * 4u);
    }
out:
    free(png); free(z); free(raw);
    return rgba;
}

static char *slot(int kind, const char *name, const char *action, const char *args, int *ok)
{
    sh_assets_call call;
    memset(&call, 0, sizeof call);
    call.op = SH_ASSETS_INSPECT; call.kind = kind; call.name = name; call.stage = "material"; call.action = action;
    call.args = args;
    *ok = sh_assets_slot(NULL, &call);
    return call.out;
}

/* ---- the fixture archives ---- */

#define SNAP SH_ASSET_FLAG_SNAPMAP
#define WALL_DECL \
    "{\n" \
    "stageprogram\tlitsolid_twoside\n" \
    "diffusemap\ttextures/test/wall.tga\n" \
    "bumpmap\t\"textures\\test\\wall_local\"\n" \
    "specularmap\ttextures/test/absent_s\n" \
    "powermap\t_default\n" \
    "videomap\tvideo/intro/logo.bik\n" \
    "lightcoloranimation_table\ttables/pain\n" \
    "virtualmapping\t{ 0.00208333333, 0.00104166667, 0.004166666667, 0 }\n" \
    "bloommaskscale\t20.000000\n" \
    "minlodmap\t_vmtrminlod\n" \
    "}\n"
#define ADD_DECL "{\nstageprogram\tparticle_add\ntexturemap\ttextures/test/wide\n}\n"
#define VT_DECL  "{\nstageprogram\tlitsolid\nvirtualtexturemap\t_vmtr\nvirtualmapping\t{ 0.001, 0.001, 0, 0 }\n}\n"
#define PAGES_DECL "{\nstageprogram\tlitsolid\nlandPageFile\t\"maps/modules/palettes/mega_blessed/mega.pages\"\n}\n"
#define CAMP_DECL "{\ndiffusemap\ttextures/test/wall.tga\n}\n"

static unsigned char g_res[2 * 1024 * 1024], g_camp[4096], g_bim[1200 * 1024];
static size_t g_resLen, g_campLen;
static unsigned char g_wideRgba[600 * 10 * 4];
/* 2048 x 1024 BC1 (2M pixels, over the whole-decode limit): red blocks left, blue blocks right. */
static unsigned char g_bigBc1[512 * 256 * 8];

static unsigned long long add(unsigned char *buf, size_t *len, const void *bytes, size_t n)
{
    unsigned long long at = *len;
    memcpy(buf + *len, bytes, n);
    *len += n;
    return at;
}

/* 4x2 RGBA8 with a 2x1 mip: distinct pixels so the PNG round trip checks order and channels. */
static const unsigned char WALL_L0[32] = {
    255, 0, 0, 255,   0, 255, 0, 200,   0, 0, 255, 100,   10, 20, 30, 0,
    40, 50, 60, 255,  70, 80, 90, 128,  100, 110, 120, 64,  200, 210, 220, 32 };
static const unsigned char WALL_L1[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
/* One BC1 block: color0 = pure red (0xF800), color1 = pure blue, every index 0: a 4x4 red square. */
static const unsigned char RED_BC1[8] = { 0x00, 0xF8, 0x1F, 0x00, 0, 0, 0, 0 };
/* L8A8 2x1 and Alpha8 2x1. */
static const unsigned char HOLE_L8A8[4] = { 90, 30, 180, 250 };
static const unsigned char HOLE_A8[2] = { 77, 155 };

static void write_archives(void)
{
    unsigned char *bim = g_bim;
    size_t n;
    g_resLen = g_campLen = 0;

    unsigned long long wallAt = add(g_res, &g_resLen, WALL_DECL, sizeof WALL_DECL - 1);
    unsigned long long addAt = add(g_res, &g_resLen, ADD_DECL, sizeof ADD_DECL - 1);
    unsigned long long vtAt = add(g_res, &g_resLen, VT_DECL, sizeof VT_DECL - 1);
    unsigned long long pagesAt = add(g_res, &g_resLen, PAGES_DECL, sizeof PAGES_DECL - 1);
    unsigned long long anyAt = add(g_res, &g_resLen, "x", 1);
    unsigned long long endAt = g_resLen;

    mip_t wall[2] = { { 0, 0, 4, 2, WALL_L0, 32 }, { 1, 0, 2, 1, WALL_L1, 8 } };
    n = build_bimage(bim, 0, 4, 2, 3, wall, 2);
    unsigned long long wallImgAt = add(g_res, &g_resLen, bim, n); unsigned wallImgLen = (unsigned)n;

    mip_t local[1] = { { 0, 0, 4, 4, RED_BC1, 8 } };
    n = build_bimage(bim, 0, 4, 4, 10, local, 1);
    unsigned long long localAt = add(g_res, &g_resLen, bim, n); unsigned localLen = (unsigned)n;

    for (int i = 0; i < 600 * 10; ++i) { g_wideRgba[i * 4] = (unsigned char)i; g_wideRgba[i * 4 + 1] = 9; g_wideRgba[i * 4 + 2] = 99; g_wideRgba[i * 4 + 3] = 255; }
    mip_t wide[1] = { { 0, 0, 600, 10, g_wideRgba, sizeof g_wideRgba } };
    n = build_bimage(bim, 0, 600, 10, 3, wide, 1);
    unsigned long long wideAt = add(g_res, &g_resLen, bim, n); unsigned wideLen = (unsigned)n;

    for (int by = 0; by < 256; ++by)
        for (int bx = 0; bx < 512; ++bx) {
            unsigned char *blk = g_bigBc1 + ((size_t)by * 512 + bx) * 8;
            memset(blk, 0, 8);
            if (bx < 256) { blk[0] = 0x00; blk[1] = 0xF8; blk[2] = 0x1F; blk[3] = 0x00; }   /* color0 red */
            else          { blk[0] = 0x1F; blk[1] = 0x00; blk[2] = 0x00; blk[3] = 0xF8; }   /* color0 blue, 3-colour order */
        }
    mip_t big[1] = { { 0, 0, 2048, 1024, g_bigBc1, sizeof g_bigBc1 } };
    n = build_bimage(bim, 0, 2048, 1024, 10, big, 1);
    unsigned long long bigAt = add(g_res, &g_resLen, bim, n); unsigned bigLen = (unsigned)n;

    /* A cube: six faces of one 1x1 RGBA8 level, each with a distinct colour. */
    static const unsigned char cube_px[6][4] = {
        { 255,   0,   0, 255 }, /* 0: +X */
        {   0, 255,   0, 255 }, /* 1: -X */
        {   0,   0, 255, 255 }, /* 2: +Y */
        { 255, 255,   0, 255 }, /* 3: -Y */
        {   0, 255, 255, 255 }, /* 4: +Z */
        { 255,   0, 255, 255 }  /* 5: -Z */
    };
    mip_t cube[6];
    for (unsigned f = 0; f < 6; ++f) { cube[f].level = 0; cube[f].face = f; cube[f].w = 1; cube[f].h = 1; cube[f].data = cube_px[f]; cube[f].size = 4; }
    n = build_bimage(bim, 2, 1, 1, 3, cube, 6);
    unsigned long long cubeAt = add(g_res, &g_resLen, bim, n); unsigned cubeLen = (unsigned)n;

    /* An unsupported format (99 here) and a record that is not a bimage at all. */
    mip_t odd[1] = { { 0, 0, 4, 4, RED_BC1, 8 } };
    n = build_bimage(bim, 0, 4, 4, 99, odd, 1);
    unsigned long long oddAt = add(g_res, &g_resLen, bim, n); unsigned oddLen = (unsigned)n;
    /* BC4 (format 24): one block, endpoints 200 and 40, every index 0 -> grey 200. */
    static const unsigned char GREY_BC4[8] = { 200, 40, 0, 0, 0, 0, 0, 0 };
    mip_t bc4[1] = { { 0, 0, 4, 4, GREY_BC4, 8 } };
    n = build_bimage(bim, 0, 4, 4, 24, bc4, 1);
    unsigned long long bc4At = add(g_res, &g_resLen, bim, n); unsigned bc4Len = (unsigned)n;
    /* BC5 (format 25): LA (ch0=210 lum, ch1=160 alpha, all indices 0). */
    static const unsigned char LA_BC5[16] = { 210, 40, 0, 0, 0, 0, 0, 0,  160, 20, 0, 0, 0, 0, 0, 0 };
    mip_t bc5[1] = { { 0, 0, 4, 4, LA_BC5, 16 } };
    n = build_bimage(bim, 0, 4, 4, 25, bc5, 1);
    unsigned long long bc5At = add(g_res, &g_resLen, bim, n); unsigned bc5Len = (unsigned)n;
    /* BC6H (format 22): Mode 11 (00011) bright red HDR (ep0=(1023,0,0), all indices 0). */
    static const unsigned char RED_BC6H[16] = { 0xE3, 0x7F, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    mip_t bc6h[1] = { { 0, 0, 4, 4, RED_BC6H, 16 } };
    n = build_bimage(bim, 0, 4, 4, 22, bc6h, 1);
    unsigned long long bc6hAt = add(g_res, &g_resLen, bim, n); unsigned bc6hLen = (unsigned)n;
    /* RGBA16F (format 2): 1x1 (1.0, 0.0, 0.0, 1.0). */
    static const unsigned char RED_F16[8] = { 0x00, 0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3C };
    mip_t f16[1] = { { 0, 0, 1, 1, RED_F16, 8 } };
    n = build_bimage(bim, 0, 1, 1, 2, f16, 1);
    unsigned long long f16At = add(g_res, &g_resLen, bim, n); unsigned f16Len = (unsigned)n;

    mip_t hole[1] = { { 0, 0, 2, 1, HOLE_L8A8, 4 } };
    n = build_bimage(bim, 0, 2, 1, 6, hole, 1);
    unsigned long long holeAt = add(g_res, &g_resLen, bim, n); unsigned holeLen = (unsigned)n;
    mip_t holeS[1] = { { 0, 0, 2, 1, HOLE_A8, 2 } };
    n = build_bimage(bim, 0, 2, 1, 5, holeS, 1);
    unsigned long long holeSAt = add(g_res, &g_resLen, bim, n); unsigned holeSLen = (unsigned)n;
    n = build_bimage(bim, 0, 4, 4, 10, local, 1);
    unsigned long long holeNAt = add(g_res, &g_resLen, bim, n); unsigned holeNLen = (unsigned)n;

    const row_t snap[] = {
        { "material", "textures/test/wall", wallAt, sizeof WALL_DECL - 1, sizeof WALL_DECL - 1, 0 },
        { "material", "textures/test/spark", addAt, sizeof ADD_DECL - 1, sizeof ADD_DECL - 1, 0 },
        { "material", "textures/test/vt", vtAt, sizeof VT_DECL - 1, sizeof VT_DECL - 1, 0 },
        { "material", "textures/test/pages", pagesAt, sizeof PAGES_DECL - 1, sizeof PAGES_DECL - 1, 0 },
        { "image", "textures/test/wall.tga", wallImgAt, wallImgLen, wallImgLen, 0 },
        { "image", "textures/test/wall_local", localAt, localLen, localLen, 0 },
        { "image", "textures/test/wide", wideAt, wideLen, wideLen, 0 },
        { "image", "textures/test/sky_cube", cubeAt, cubeLen, cubeLen, 0 },
        { "image", "textures/test/big_sheet", bigAt, bigLen, bigLen, 0 },
        { "image", "textures/test/odd", oddAt, oddLen, oddLen, 0 },
        { "image", "textures/test/bc4", bc4At, bc4Len, bc4Len, 0 },
        { "transsortatlas", "textures/test/bc5", bc5At, bc5Len, bc5Len, 0 },
        { "file", "env/test/probe.bimage", bc6hAt, bc6hLen, bc6hLen, 0 },
        { "image", "textures/test/f16", f16At, f16Len, f16Len, 0 },
        { "image", "textures/test/notbimage", anyAt, 1, 1, 0 },
        { "image", "textures/test/empty", endAt, 0, 0, 0 },
        { "decalatlas", "textures/decals/hole.tga", holeAt, holeLen, holeLen, 0 },
        { "decalatlas", "textures/decals/hole_s.tga", holeSAt, holeSLen, holeSLen, 0 },
        { "decalatlas", "textures/decals/hole_local.tga", holeNAt, holeNLen, holeNLen, 0 },
        { "table", "tables/pain", anyAt, 1, 1, 0 }
    };
    unsigned long long campAt = add(g_camp, &g_campLen, CAMP_DECL, sizeof CAMP_DECL - 1);
    const row_t camp[] = {
        { "material", "textures/campaign/only", campAt, sizeof CAMP_DECL - 1, sizeof CAMP_DECL - 1, 0 }
    };
    CHECK(write_file(L"snap_gameresources.resources", g_res, g_resLen));
    CHECK(write_index(L"snap_gameresources.index", snap, (int)(sizeof snap / sizeof snap[0])));
    CHECK(write_file(L"gameresources.resources", g_camp, g_campLen));
    CHECK(write_index(L"gameresources.index", camp, (int)(sizeof camp / sizeof camp[0])));
}

static void make_dirs(void)
{
    wchar_t p[MAX_PATH];
    _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls\\base", g_root);               CreateDirectoryW(p, NULL);
    _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls\\base\\video", g_root);        CreateDirectoryW(p, NULL);
    _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls\\base\\video\\intro", g_root); CreateDirectoryW(p, NULL);
    CHECK(write_file(L"video\\intro\\logo.bik", "BIKi", 4));
}

/* ---- checks ---- */

static void check_meta(void)
{
    int ok;
    char *out = slot(SH_ASSET_MATERIAL | SNAP, "textures/test/wall", "meta", "{}", &ok);
    CHECK(ok && out);
    if (ok && out) {
        CHECK(strstr(out, "\"kind\":\"material\"") && strstr(out, "\"decl\":true") && strstr(out, "\"atlasOnly\":false"));
        CHECK(strstr(out, "\"stageProgram\":\"litsolid_twoside\""));
        CHECK(strstr(out, "\"twoSided\":true") && strstr(out, "\"additive\":false") && strstr(out, "\"translucent\":false"));
        CHECK(strstr(out, "\"virtual\":true") && strstr(out, "\"emissive\":false"));
        /* Channels: the albedo and the quoted, backslashed bumpmap resolve; the absent specular does not. */
        CHECK(strstr(out, "{\"channel\":\"albedo\",\"key\":\"diffusemap\",\"image\":\"textures/test/wall.tga\",\"listed\":true,\"source\":\"snapmap\"}"));
        CHECK(strstr(out, "{\"channel\":\"normal\",\"key\":\"bumpmap\",\"image\":\"textures/test/wall_local\""));
        CHECK(!strstr(out, "\"channel\":\"specular\"") && !strstr(out, "\"channel\":\"smoothness\""));
        /* References: video, table, and the absent image marked unlisted; built-ins and system keys skipped. */
        CHECK(strstr(out, "\"type\":\"video\",\"path\":\"video/intro/logo.bik\",\"listed\":true"));
        CHECK(strstr(out, "\"type\":\"table\",\"path\":\"tables/pain\",\"listed\":true"));
        CHECK(strstr(out, "\"type\":\"image\",\"path\":\"textures/test/absent_s\",\"listed\":false"));
        CHECK(!strstr(out, "\"key\":\"powermap\"") && !strstr(out, "\"key\":\"minlodmap\""));
        /* Parms: authored values only. */
        CHECK(strstr(out, "{\"key\":\"bloommaskscale\",\"value\":\"20.000000\"}") && strstr(out, "\"key\":\"virtualmapping\""));
        CHECK(!strstr(out, "{\"key\":\"stageprogram\""));
        /* virtualmapping fractions of 245760: 512 x 256 at x 1024. */
        CHECK(strstr(out, "\"rect\":{\"x\":1024,\"y\":0,\"w\":512,\"h\":256}"));
    }
    if (!ok || failures) fprintf(stderr, "wall meta: %s\n", out ? out : "(null)");
    sh_iface_text_free(out);

    out = slot(SH_ASSET_MATERIAL | SNAP, "textures/test/spark", "meta", "{}", &ok);
    CHECK(ok && out && strstr(out, "\"additive\":true") && strstr(out, "\"translucent\":true") &&
          strstr(out, "\"key\":\"texturemap\",\"image\":\"textures/test/wide\"") && strstr(out, "\"rect\":null"));
    sh_iface_text_free(out);

    out = slot(SH_ASSET_MATERIAL | SNAP, "textures/test/vt", "meta", "{}", &ok);
    CHECK(ok && out && strstr(out, "\"virtual\":true") && strstr(out, "\"channels\":[]") &&
          strstr(out, "\"rect\":{\"x\":0,\"y\":0,\"w\":246,\"h\":246}"));
    sh_iface_text_free(out);

    /* A row with no decl: the page's atlas preview and rectangle requests cover it. */
    out = slot(SH_ASSET_MATERIAL | SNAP, "textures/atlas/only", "meta", "{}", &ok);
    CHECK(ok && out && strstr(out, "\"atlasOnly\":true") && strstr(out, "\"decl\":false") && strstr(out, "\"rect\":null"));
    sh_iface_text_free(out);

    /* The Campaign copy reads through the Campaign flag. */
    out = slot(SH_ASSET_MATERIAL | SH_ASSET_FLAG_CAMPAIGN, "textures/campaign/only", "meta", "{}", &ok);
    CHECK(ok && out && strstr(out, "\"source\":\"campaign\"") && strstr(out, "\"decl\":true"));
    sh_iface_text_free(out);

    /* Images: header, format, mips. */
    out = slot(SH_ASSET_IMAGE | SNAP, "textures/test/wall.tga", "meta", "{}", &ok);
    CHECK(ok && out && strstr(out, "\"kind\":\"image\"") && strstr(out, "\"bimage\":true") && strstr(out, "\"width\":4") &&
          strstr(out, "\"height\":2") && strstr(out, "\"mipCount\":2") && strstr(out, "\"formatName\":\"RGBA8\"") &&
          strstr(out, "\"decodable\":true") && strstr(out, "\"cube\":false") &&
          strstr(out, "\"mips\":[{\"level\":0,\"w\":4,\"h\":2,\"bytes\":32},{\"level\":1,\"w\":2,\"h\":1,\"bytes\":8}]"));
    sh_iface_text_free(out);
    out = slot(SH_ASSET_IMAGE | SNAP, "textures/test/sky_cube", "meta", "{}", &ok);
    CHECK(ok && out && strstr(out, "\"cube\":true") && strstr(out, "\"textureType\":2") &&
          strstr(out, "\"mips\":[{\"level\":0,\"w\":1,\"h\":1,\"bytes\":4}]"));
    sh_iface_text_free(out);
    out = slot(SH_ASSET_IMAGE | SNAP, "textures/test/odd", "meta", "{}", &ok);
    CHECK(ok && out && strstr(out, "\"decodable\":false") && strstr(out, "\"formatName\":\"\"") && strstr(out, "\"format\":99"));
    sh_iface_text_free(out);
    out = slot(SH_ASSET_IMAGE | SNAP, "textures/test/bc4", "meta", "{}", &ok);
    CHECK(ok && out && strstr(out, "\"decodable\":true") && strstr(out, "\"formatName\":\"BC4\"") && strstr(out, "\"format\":24"));
    sh_iface_text_free(out);
    out = slot(SH_ASSET_IMAGE | SNAP, "textures/test/bc5", "meta", "{}", &ok);
    CHECK(ok && out && strstr(out, "\"decodable\":true") && strstr(out, "\"formatName\":\"BC5\"") && strstr(out, "\"format\":25"));
    sh_iface_text_free(out);
    out = slot(SH_ASSET_IMAGE | SNAP, "env/test/probe.bimage", "meta", "{}", &ok);
    CHECK(ok && out && strstr(out, "\"decodable\":true") && strstr(out, "\"formatName\":\"BC6H\"") && strstr(out, "\"format\":22"));
    sh_iface_text_free(out);
    out = slot(SH_ASSET_IMAGE | SNAP, "textures/test/f16", "meta", "{}", &ok);
    CHECK(ok && out && strstr(out, "\"decodable\":true") && strstr(out, "\"formatName\":\"RGBA16F\"") && strstr(out, "\"format\":2"));
    sh_iface_text_free(out);
    out = slot(SH_ASSET_IMAGE | SNAP, "textures/test/notbimage", "meta", "{}", &ok);
    CHECK(ok && out && strstr(out, "\"bimage\":false") && !strstr(out, "\"width\""));
    sh_iface_text_free(out);

    /* A decal lists its sibling maps. */
    out = slot(SH_ASSET_DECALATLAS | SNAP, "textures/decals/hole.tga", "meta", "{}", &ok);
    CHECK(ok && out && strstr(out, "\"kind\":\"decal\"") && strstr(out, "\"formatName\":\"L8A8\"") &&
          strstr(out, "{\"channel\":\"normal\",\"image\":\"textures/decals/hole_local.tga\"") &&
          strstr(out, "{\"channel\":\"specular\",\"image\":\"textures/decals/hole_s.tga\"") &&
          !strstr(out, "\"channel\":\"smoothness\""));
    sh_iface_text_free(out);

    /* Kinds the stage does not read, and a missing record. */
    out = slot(SH_ASSET_TABLE | SNAP, "tables/pain", "meta", "{}", &ok);
    CHECK(!ok && out && strstr(out, "materials, images and decals only"));
    sh_iface_text_free(out);
    out = slot(SH_ASSET_IMAGE | SNAP, "textures/none", "meta", "{}", &ok);
    CHECK(!ok && out && strlen(out) > 8 && !strchr(out, '{'));
    sh_iface_text_free(out);
}

static void check_channel(void)
{
    int ok;
    unsigned w = 0, h = 0;
    unsigned char *px;

    /* The material's albedo: the RGBA8 source mip 0 through the PNG round trip, alpha made opaque. */
    char *out = slot(SH_ASSET_MATERIAL | SNAP, "textures/test/wall", "channel", "{\"channel\":\"albedo\",\"max\":16}", &ok);
    CHECK(ok && out && strstr(out, "\"channel\":\"albedo\"") && strstr(out, "\"image\":\"textures/test/wall.tga\"") &&
          strstr(out, "\"key\":\"diffusemap\"") && strstr(out, "\"srcWidth\":4") && strstr(out, "\"mip\":0") &&
          strstr(out, "\"formatName\":\"RGBA8\""));
    px = png_pixels(out, &w, &h);
    CHECK(px && w == 4 && h == 2);
    if (px && w == 4 && h == 2) {
        for (int i = 0; i < 8; ++i)
            CHECK(px[i * 4] == WALL_L0[i * 4] && px[i * 4 + 1] == WALL_L0[i * 4 + 1] && px[i * 4 + 2] == WALL_L0[i * 4 + 2] && px[i * 4 + 3] == 255);
    }
    free(px);
    sh_iface_text_free(out);

    /* BC4 decodes as grey: the one channel in red, green and blue, opaque. */
    out = slot(SH_ASSET_IMAGE | SNAP, "textures/test/bc4", "channel", "{\"channel\":\"full\"}", &ok);
    CHECK(ok && out && strstr(out, "\"formatName\":\"BC4\""));
    px = png_pixels(out, &w, &h);
    CHECK(px && w == 4 && h == 4);
    if (px && w == 4 && h == 4)
        for (int i = 0; i < 16; ++i) CHECK(px[i * 4] == 200 && px[i * 4 + 1] == 200 && px[i * 4 + 2] == 200 && px[i * 4 + 3] == 255);
    free(px);
    sh_iface_text_free(out);

    /* full keeps the albedo alpha; alpha with no opacity map isolates the albedo's alpha as grey. */
    out = slot(SH_ASSET_MATERIAL | SNAP, "textures/test/wall", "channel", "{\"channel\":\"full\"}", &ok);
    px = png_pixels(out, &w, &h);
    CHECK(ok && px && w == 4 && h == 2 && px[7] == 200 && px[11] == 100 && px[15] == 0);
    free(px);
    sh_iface_text_free(out);
    out = slot(SH_ASSET_MATERIAL | SNAP, "textures/test/wall", "channel", "{\"channel\":\"alpha\"}", &ok);
    px = png_pixels(out, &w, &h);
    CHECK(ok && px && w == 4 && h == 2 && px[4] == 200 && px[5] == 200 && px[6] == 200 && px[7] == 255 && px[12] == 0);
    free(px);
    sh_iface_text_free(out);

    /* The BC1 normal map decodes to its red block. */
    out = slot(SH_ASSET_MATERIAL | SNAP, "textures/test/wall", "channel", "{\"channel\":\"normal\"}", &ok);
    px = png_pixels(out, &w, &h);
    CHECK(ok && out && strstr(out, "\"formatName\":\"BC1 (DXT1)\"") && strstr(out, "\"key\":\"bumpmap\""));
    CHECK(px && w == 4 && h == 4 && px[0] == 255 && px[1] == 0 && px[2] == 0 && px[63] == 255);
    free(px);
    sh_iface_text_free(out);

    /* A wide image is box-filtered into the requested edge, aspect kept. */
    out = slot(SH_ASSET_IMAGE | SNAP, "textures/test/wide", "channel", "{\"channel\":\"full\",\"max\":512}", &ok);
    px = png_pixels(out, &w, &h);
    CHECK(ok && px && w == 512 && h == 8 && strstr(out, "\"srcWidth\":600") && px[1] == 9 && px[2] == 99 && px[3] == 255);
    free(px);
    sh_iface_text_free(out);
    out = slot(SH_ASSET_IMAGE | SNAP, "textures/test/wide", "channel", "{\"channel\":\"albedo\"}", &ok);
    px = png_pixels(out, &w, &h);
    CHECK(ok && px && w == 256 && h == 4);
    free(px);
    sh_iface_text_free(out);

    /* An oversized single mip is sampled block by block: the halves keep their colours. */
    out = slot(SH_ASSET_IMAGE | SNAP, "textures/test/big_sheet", "channel", "{\"channel\":\"full\",\"max\":256}", &ok);
    px = png_pixels(out, &w, &h);
    CHECK(ok && px && w == 256 && h == 128 && strstr(out, "\"srcWidth\":2048") && strstr(out, "\"mip\":0"));
    if (px && w == 256 && h == 128) {
        const unsigned char *l = px + (64 * 256 + 10) * 4, *r = px + (64 * 256 + 245) * 4;
        CHECK(l[0] == 255 && l[1] == 0 && l[2] == 0 && l[3] == 255);
        CHECK(r[0] == 0 && r[1] == 0 && r[2] == 255 && r[3] == 255);
    }
    free(px);
    sh_iface_text_free(out);

    /* An explicit image: a material reads another image by name, with or without ".tga". */
    out = slot(SH_ASSET_MATERIAL | SNAP, "textures/test/wall", "channel", "{\"channel\":\"albedo\",\"image\":\"textures/test/wall\"}", &ok);
    CHECK(ok && out && strstr(out, "\"image\":\"textures/test/wall.tga\""));
    sh_iface_text_free(out);

    /* A decal: its albedo is L8A8, its specular the Alpha8 sibling, its normal the BC1 sibling. */
    out = slot(SH_ASSET_DECALATLAS | SNAP, "textures/decals/hole.tga", "channel", "{\"channel\":\"full\"}", &ok);
    px = png_pixels(out, &w, &h);
    CHECK(ok && px && w == 2 && h == 1 && px[0] == 90 && px[1] == 90 && px[3] == 30 && px[4] == 180 && px[7] == 250);
    free(px);
    sh_iface_text_free(out);
    out = slot(SH_ASSET_DECALATLAS | SNAP, "textures/decals/hole.tga", "channel", "{\"channel\":\"specular\"}", &ok);
    CHECK(ok && out && strstr(out, "\"image\":\"textures/decals/hole_s.tga\"") && strstr(out, "\"formatName\":\"Alpha8\""));
    sh_iface_text_free(out);
    out = slot(SH_ASSET_DECALATLAS | SNAP, "textures/decals/hole.tga", "channel",
               "{\"channel\":\"normal\",\"image\":\"textures/decals/hole_local.tga\"}", &ok);
    CHECK(ok && out && strstr(out, "\"image\":\"textures/decals/hole_local.tga\"") && strstr(out, "BC1"));
    sh_iface_text_free(out);
    out = slot(SH_ASSET_DECALATLAS | SNAP, "textures/decals/hole.tga", "channel", "{\"channel\":\"smoothness\"}", &ok);
    CHECK(!ok && out && strcmp(out, "This decal has no smoothness map.") == 0);
    sh_iface_text_free(out);

    /* Failure sentences. */
    struct { int kind; const char *name, *args, *why; } fails[] = {
        { SH_ASSET_MATERIAL, "textures/test/wall", "{}", "Choose a channel: albedo, normal, specular, smoothness, alpha or emissive." },
        { SH_ASSET_MATERIAL, "textures/test/wall", "{\"channel\":\"roughness\"}", "Choose a channel: albedo, normal, specular, smoothness, alpha or emissive." },
        { SH_ASSET_MATERIAL, "textures/test/wall", "{\"channel\":\"albedo\",\"max\":8}", "The preview size must be between 16 and 512 pixels." },
        { SH_ASSET_MATERIAL, "textures/test/wall", "{\"channel\":\"albedo\",\"max\":4096}", "The preview size must be between 16 and 512 pixels." },
        { SH_ASSET_MATERIAL, "textures/test/wall", "{\"channel\":\"specular\"}", "This material has no specular map." },
        { SH_ASSET_MATERIAL, "textures/test/vt", "{\"channel\":\"albedo\"}", "This texture lives in the virtual texture atlas; its channels are not separate images." },
        { SH_ASSET_MATERIAL, "textures/atlas/only", "{\"channel\":\"full\"}", "This texture lives in the virtual texture atlas; its channels are not separate images." },
        { SH_ASSET_MATERIAL, "textures/test/wall", "{\"channel\":\"albedo\",\"image\":\"textures/nowhere\"}", "That image is not in the game's files." },
        { SH_ASSET_IMAGE, "textures/test/odd", "{\"channel\":\"full\"}", "This image uses a format the Workbench cannot show yet." },
        { SH_ASSET_IMAGE, "textures/test/notbimage", "{\"channel\":\"full\"}", "This image's data could not be read." },
        { SH_ASSET_IMAGE, "textures/test/empty", "{\"channel\":\"full\"}", "This image is empty in the game's files." },
        { SH_ASSET_IMAGE, "textures/none", "{\"channel\":\"full\"}", "This asset is not in the game's files." },
        { SH_ASSET_TABLE, "tables/pain", "{\"channel\":\"full\"}", "The material view reads materials, images and decals only." }
    };
    for (int i = 0; i < (int)(sizeof fails / sizeof fails[0]); ++i) {
        out = slot(fails[i].kind | SNAP, fails[i].name, "channel", fails[i].args, &ok);
        CHECK(!ok && out && strcmp(out, fails[i].why) == 0);
        if (ok || !out || strcmp(out, fails[i].why) != 0)
            fprintf(stderr, "  case %d (%s %s): got \"%s\"\n", i, fails[i].name, fails[i].args, out ? out : "(null)");
        sh_iface_text_free(out);
    }

    /* BC5, BC6H, and RGBA16F decode through bcn_decode. */
    out = slot(SH_ASSET_IMAGE | SNAP, "textures/test/bc5", "channel", "{\"channel\":\"full\"}", &ok);
    CHECK(ok && out && strstr(out, "\"formatName\":\"BC5\""));
    px = png_pixels(out, &w, &h);
    CHECK(px && w == 4 && h == 4 && px[0] == 210 && px[1] == 210 && px[2] == 210 && px[3] == 160);
    free(px);
    sh_iface_text_free(out);

    out = slot(SH_ASSET_IMAGE | SNAP, "env/test/probe.bimage", "channel", "{\"channel\":\"full\"}", &ok);
    CHECK(ok && out && strstr(out, "\"formatName\":\"BC6H\""));
    px = png_pixels(out, &w, &h);
    CHECK(px && w == 4 && h == 4 && px[0] >= 250 && px[1] == 0 && px[2] == 0 && px[3] == 255);
    free(px);
    sh_iface_text_free(out);

    out = slot(SH_ASSET_IMAGE | SNAP, "textures/test/f16", "channel", "{\"channel\":\"full\"}", &ok);
    CHECK(ok && out && strstr(out, "\"formatName\":\"RGBA16F\""));
    px = png_pixels(out, &w, &h);
    CHECK(px && w == 1 && h == 1 && px[0] >= 180 && px[0] <= 192 && px[1] == 0 && px[2] == 0 && px[3] == 255);
    free(px);
    sh_iface_text_free(out);

    /* Cubemap default ("cross") unwraps all 6 faces into a 4*w x 3*h horizontal cross;
     * explicit face (0..5 or "+x".."-z") decodes a single face. */
    out = slot(SH_ASSET_IMAGE | SNAP, "textures/test/sky_cube", "channel", "{\"channel\":\"full\"}", &ok);
    CHECK(ok && out && strstr(out, "\"face\":\"cross\""));
    px = png_pixels(out, &w, &h);
    CHECK(px && w == 4 && h == 3);
    if (px && w == 4 && h == 3) {
        CHECK(px[(0 * 4 + 0) * 4 + 3] == 0);                                                      /* empty */
        CHECK(px[(0 * 4 + 1) * 4 + 0] == 0 && px[(0 * 4 + 1) * 4 + 2] == 255);                    /* +Y blue */
        CHECK(px[(1 * 4 + 0) * 4 + 0] == 0 && px[(1 * 4 + 0) * 4 + 1] == 255);                    /* -X green */
        CHECK(px[(1 * 4 + 1) * 4 + 1] == 255 && px[(1 * 4 + 1) * 4 + 2] == 255);                  /* +Z cyan */
        CHECK(px[(1 * 4 + 2) * 4 + 0] == 255 && px[(1 * 4 + 2) * 4 + 1] == 0);                    /* +X red */
        CHECK(px[(1 * 4 + 3) * 4 + 0] == 255 && px[(1 * 4 + 3) * 4 + 2] == 255);                  /* -Z magenta */
        CHECK(px[(2 * 4 + 1) * 4 + 0] == 255 && px[(2 * 4 + 1) * 4 + 1] == 255 && px[(2 * 4 + 1) * 4 + 2] == 0); /* -Y yellow */
    }
    free(px);
    sh_iface_text_free(out);

    out = slot(SH_ASSET_IMAGE | SNAP, "textures/test/sky_cube", "channel", "{\"channel\":\"full\",\"face\":0}", &ok);
    CHECK(ok && out && strstr(out, "\"face\":0"));
    px = png_pixels(out, &w, &h);
    CHECK(px && w == 1 && h == 1 && px[0] == 255 && px[1] == 0 && px[2] == 0 && px[3] == 255);
    free(px);
    sh_iface_text_free(out);

    out = slot(SH_ASSET_IMAGE | SNAP, "textures/test/sky_cube", "channel", "{\"channel\":\"full\",\"face\":\"-z\"}", &ok);
    CHECK(ok && out && strstr(out, "\"face\":5"));
    px = png_pixels(out, &w, &h);
    CHECK(px && w == 1 && h == 1 && px[0] == 255 && px[1] == 0 && px[2] == 255 && px[3] == 255);
    free(px);
    sh_iface_text_free(out);

    out = slot(SH_ASSET_IMAGE | SNAP, "textures/test/sky_cube", "channel", "{\"channel\":\"full\",\"face\":9}", &ok);
    CHECK(!ok && out && strstr(out, "cubemap face"));
    sh_iface_text_free(out);
}

/* Mock VT channel reader verifying all 5 PBR planes (albedo/normal/specular/smoothness/emissive)
 * for VMTR decls, atlas-only VMTRs, and landPageFile (.pages) materials. */
static int mock_vt_reader(const char *material, const char *pages_stem, int plane,
                          unsigned max_edge, unsigned char **rgba, unsigned *w, unsigned *h,
                          sh_vt_channel_info *info)
{
    static const unsigned char plane_col[5][4] = {
        { 10, 20, 30, 255 },    /* albedo */
        { 128, 128, 255, 255 }, /* normal */
        { 60, 70, 80, 255 },    /* specular */
        { 180, 180, 180, 255 }, /* smoothness */
        { 220, 220, 220, 255 }  /* emissive */
    };
    (void)max_edge;
    if (info) memset(info, 0, sizeof *info);
    if (plane < 0 || plane > 4) return 0;
    int is_pages = pages_stem && strcmp(pages_stem, "maps/modules/palettes/mega_blessed/mega") == 0;
    int is_vmtr = !pages_stem && material &&
                  (strcmp(material, "textures/test/vt") == 0 || strcmp(material, "textures/atlas/only") == 0);
    if (!is_pages && !is_vmtr) return 0;
    if (info) {
        info->available = 1;
        info->is_pages = is_pages ? 1 : 0;
        info->rect[0] = 0; info->rect[1] = 0;
        info->rect[2] = is_pages ? 480 : 256;
        info->rect[3] = is_pages ? 480 : 128;
    }
    if (!rgba) return 1;
    unsigned char *buf = (unsigned char *)malloc(2u * 2u * 4u);
    if (!buf) return -1;
    for (int i = 0; i < 4; ++i) memcpy(buf + i * 4, plane_col[plane], 4);
    *rgba = buf; *w = 2; *h = 2;
    return 1;
}

static void check_vt_channels(void)
{
    static const char *const names[5] = { "albedo", "normal", "specular", "smoothness", "emissive" };
    static const unsigned char expect_r[5] = { 10, 128, 60, 180, 220 };
    sh_vt_channel_set_reader(mock_vt_reader);

    int ok = 0;
    char *out = slot(SH_ASSET_MATERIAL | SNAP, "textures/test/vt", "meta", "{}", &ok);
    CHECK(ok && out && strstr(out, "\"virtual\":true") &&
          strstr(out, "\"channel\":\"albedo\"") && strstr(out, "\"channel\":\"normal\"") &&
          strstr(out, "\"channel\":\"specular\"") && strstr(out, "\"channel\":\"smoothness\"") &&
          strstr(out, "\"channel\":\"emissive\""));
    sh_iface_text_free(out);

    out = slot(SH_ASSET_MATERIAL | SNAP, "textures/atlas/only", "meta", "{}", &ok);
    CHECK(ok && out && strstr(out, "\"atlasOnly\":true") &&
          strstr(out, "\"channel\":\"normal\"") && strstr(out, "\"rect\":{\"x\":0,\"y\":0,\"w\":256,\"h\":128}"));
    sh_iface_text_free(out);

    out = slot(SH_ASSET_MATERIAL | SNAP, "textures/test/pages", "meta", "{}", &ok);
    CHECK(ok && out && strstr(out, "\"virtual\":true") &&
          strstr(out, "\"channel\":\"albedo\"") && strstr(out, "\"channel\":\"emissive\"") &&
          strstr(out, "\"rect\":{\"x\":0,\"y\":0,\"w\":480,\"h\":480}"));
    sh_iface_text_free(out);

    for (int p = 0; p < 5; ++p) {
        char args[64];
        _snprintf_s(args, sizeof args, _TRUNCATE, "{\"channel\":\"%s\"}", names[p]);
        out = slot(SH_ASSET_MATERIAL | SNAP, "textures/test/vt", "channel", args, &ok);
        unsigned w = 0, h = 0;
        unsigned char *px = png_pixels(out, &w, &h);
        CHECK(ok && out && strstr(out, "\"formatName\":\"Virtual Texture (Mega2)\"") && px && w == 2 && h == 2 && px[0] == expect_r[p]);
        free(px);
        sh_iface_text_free(out);
    }

    out = slot(SH_ASSET_MATERIAL | SNAP, "textures/test/pages", "channel", "{\"channel\":\"full\"}", &ok);
    unsigned w = 0, h = 0;
    unsigned char *px = png_pixels(out, &w, &h);
    CHECK(ok && out && strstr(out, "\"formatName\":\"Virtual Texture (.pages)\"") && px && w == 2 && h == 2 && px[0] == 10);
    free(px);
    sh_iface_text_free(out);

    sh_vt_channel_set_reader(NULL);
}

/* Every path frees what it allocates: repeat successes and failures and watch the private bytes. */
static SIZE_T private_bytes(void)
{
    PROCESS_MEMORY_COUNTERS_EX pmc;
    memset(&pmc, 0, sizeof pmc);
    pmc.cb = sizeof pmc;
    return GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&pmc, sizeof pmc) ? pmc.PrivateUsage : 0;
}

static void check_leaks(void)
{
    static const struct { int kind; const char *name, *action, *args; } calls[] = {
        { SH_ASSET_IMAGE, "textures/test/wide", "channel", "{\"channel\":\"full\",\"max\":512}" },
        { SH_ASSET_IMAGE, "textures/test/big_sheet", "channel", "{\"channel\":\"albedo\"}" },
        { SH_ASSET_MATERIAL, "textures/test/wall", "channel", "{\"channel\":\"normal\"}" },
        { SH_ASSET_MATERIAL, "textures/test/wall", "meta", "{}" },
        { SH_ASSET_DECALATLAS, "textures/decals/hole.tga", "meta", "{}" },
        { SH_ASSET_IMAGE, "textures/test/odd", "channel", "{\"channel\":\"full\"}" },
        { SH_ASSET_MATERIAL, "textures/test/vt", "channel", "{\"channel\":\"albedo\"}" },
        { SH_ASSET_MATERIAL, "textures/test/wall", "channel", "{\"channel\":\"specular\"}" }
    };
    int ok;
    for (int warm = 0; warm < 3; ++warm)
        for (int c = 0; c < (int)(sizeof calls / sizeof calls[0]); ++c)
            sh_iface_text_free(slot(calls[c].kind | SNAP, calls[c].name, calls[c].action, calls[c].args, &ok));
    SIZE_T before = private_bytes();
    for (int round = 0; round < 300; ++round)
        for (int c = 0; c < (int)(sizeof calls / sizeof calls[0]); ++c)
            sh_iface_text_free(slot(calls[c].kind | SNAP, calls[c].name, calls[c].action, calls[c].args, &ok));
    SIZE_T after = private_bytes();
    /* 2,400 calls; a leak of even the smallest buffer per call would pass a megabyte. */
    CHECK(before && after && after < before + (1u << 20));
    printf("leak loop: 2400 calls, private bytes %llu -> %llu\n", (unsigned long long)before, (unsigned long long)after);
}

/* ---- the installed archives (read-only) ---- */

static double ms_since(LARGE_INTEGER t0)
{
    LARGE_INTEGER t1, f;
    QueryPerformanceCounter(&t1);
    QueryPerformanceFrequency(&f);
    return (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)f.QuadPart;
}

typedef struct { int metaOk, metaFail, chOk, chFail, chTried, chHonest; double worst; char worstName[160]; } sweep_t;

/* Every `step`-th listed name of `kind`: meta, then a 256-pixel channel decode, each timed. */
static void sweep(int kind, int step, const char *channel, sweep_t *s)
{
    char *list = sh_imgpreview_list(kind);
    CHECK(list != NULL);
    int idx = 0;
    char args[64];
    _snprintf_s(args, sizeof args, _TRUNCATE, "{\"channel\":\"%s\",\"max\":256}", channel);
    for (const char *p = list; p && *p; ++idx) {
        const char *e = strchr(p, '\n');
        size_t l = e ? (size_t)(e - p) : strlen(p);
        char name[512];
        if (l < sizeof name && idx % step == 0) {
            memcpy(name, p, l); name[l] = 0;
            int ok;
            LARGE_INTEGER t0;
            QueryPerformanceCounter(&t0);
            char *out = slot(kind, name, "meta", "{}", &ok);
            double ms = ms_since(t0);
            if (ok) s->metaOk++; else { s->metaFail++; if (s->metaFail < 4) fprintf(stderr, "  meta failed: %s: %s\n", name, out ? out : ""); }
            if (ms > s->worst) { s->worst = ms; strncpy_s(s->worstName, sizeof s->worstName, name, _TRUNCATE); }
            int has = ok && out && (kind & SH_ASSET_KIND_MASK) == SH_ASSET_MATERIAL ? strstr(out, "\"channel\":\"albedo\"") != NULL : ok;
            sh_iface_text_free(out);
            if (has) {
                QueryPerformanceCounter(&t0);
                out = slot(kind, name, "channel", args, &ok);
                ms = ms_since(t0);
                s->chTried++;
                if (ok) {
                    unsigned w = 0, h = 0;
                    unsigned char *px = png_pixels(out, &w, &h);
                    if (px && w && h && w <= 256 && h <= 256) s->chOk++;
                    else { s->chFail++; fprintf(stderr, "  bad PNG: %s\n", name); }
                    free(px);
                } else {
                    s->chFail++;
                    /* An unsupported format, a virtual-texture albedo or an empty placeholder row is an honest
                     * answer, not a defect. */
                    if (out && (strstr(out, "format the Workbench cannot show") || strstr(out, "virtual texture atlas") ||
                                strstr(out, "is empty in the game's files"))) s->chHonest++;
                    else fprintf(stderr, "  channel failed: %s: %s\n", name, out ? out : "");
                }
                if (ms > s->worst) { s->worst = ms; strncpy_s(s->worstName, sizeof s->worstName, name, _TRUNCATE); }
                sh_iface_text_free(out);
            }
        }
        p = e ? e + 1 : p + l;
    }
    sh_iface_text_free(list);
}

static void check_installed(const char *doom)
{
    _snwprintf_s(g_root, MAX_PATH, _TRUNCATE, L"%hs", doom);
    wchar_t probe[MAX_PATH];
    _snwprintf_s(probe, MAX_PATH, _TRUNCATE, L"%ls\\base\\snap_gameresources.pindex", g_root);
    if (GetFileAttributesW(probe) == INVALID_FILE_ATTRIBUTES) {
        printf("installed archives: skipped (no .pindex under %s\\base)\n", doom);
        return;
    }
    sh_imgpreview_shutdown();
    sweep_t mat = {0}, img = {0}, dec = {0};
    sweep(SH_ASSET_MATERIAL | SNAP, 23, "full", &mat);
    sweep(SH_ASSET_IMAGE | SNAP, 13, "full", &img);
    sweep(SH_ASSET_DECALATLAS | SNAP, 7, "full", &dec);
    printf("installed materials: meta %d ok / %d failed; channel %d decoded, %d declined, of %d\n", mat.metaOk, mat.metaFail, mat.chOk, mat.chHonest, mat.chTried);
    printf("installed images: meta %d ok / %d failed; channel %d decoded, %d declined, of %d\n", img.metaOk, img.metaFail, img.chOk, img.chHonest, img.chTried);
    printf("installed decals: meta %d ok / %d failed; channel %d decoded, %d declined, of %d\n", dec.metaOk, dec.metaFail, dec.chOk, dec.chHonest, dec.chTried);
    printf("slowest calls: %.1f ms %s; %.1f ms %s; %.1f ms %s\n", mat.worst, mat.worstName, img.worst, img.worstName, dec.worst, dec.worstName);
    /* Every decode either succeeds or declines with one of the honest sentences above. */
    CHECK(mat.metaOk > 100 && mat.metaFail == 0 && mat.chOk > 20 && mat.chOk + mat.chHonest == mat.chTried);
    CHECK(img.metaOk > 100 && img.metaFail == 0 && img.chOk * 10 >= img.chTried * 9 && img.chOk + img.chHonest == img.chTried);
    CHECK(dec.metaOk > 20 && dec.metaFail == 0 && dec.chOk * 10 >= dec.chTried * 9 && dec.chOk + dec.chHonest == dec.chTried);
    CHECK(mat.worst < 1000.0 && img.worst < 1000.0 && dec.worst < 1000.0);
    sh_imgpreview_shutdown();
}

/* A bundle material maps to an authored TGA. An empty bundle uses the indexed
 * stock fixture. Both results go through the same PNG reader as the inspector. */
static unsigned char *tile_payload(void *ctx, const char *name, const char *ext, size_t *len)
{
    static const char material[] = "{\ndiffusemap tiles/custom.tga\n}\n";
    static const unsigned char tga[] = {
        0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 1, 0, 32, 40, 12, 34, 56, 78
    };
    const void *src;
    if (ctx && !strcmp(name, "tiles/material") && !strcmp(ext, ".decl")) {
        src = material; *len = sizeof material - 1;
    } else if (ctx && !strcmp(name, "tiles/custom.tga") && !strcmp(ext, ".tga")) {
        src = tga; *len = sizeof tga;
    } else return NULL;
    unsigned char *bytes = malloc(*len);
    if (bytes) memcpy(bytes, src, *len);
    return bytes;
}

static void check_tile(int local)
{
    char *uri = sh_asset_tile_picture(local ? "tiles/material" : "textures/test/wall", tile_payload, local ? &local : NULL);
    char *json = uri ? sh_textf("{\"uri\":%s}", uri) : NULL;
    unsigned w = 0, h = 0;
    unsigned char *px = png_pixels(json, &w, &h);
    if (local) {
        CHECK(px && w == 1 && h == 1 && px[0] == 56 && px[1] == 34 && px[2] == 12 && px[3] == 78);
    } else {
        CHECK(px && w == 4 && h == 2 && !memcmp(px, WALL_L0, sizeof WALL_L0));
    }
    free(px); free(json); free(uri);
}

int main(int argc, char **argv)
{
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    _snwprintf_s(g_root, MAX_PATH, _TRUNCATE, L"%lsmatstage-%lu", tmp, GetCurrentProcessId());
    CreateDirectoryW(g_root, NULL);
    make_dirs();
    write_archives();
    sh_imgpreview_shutdown();

    check_meta();
    check_channel();
    check_tile(0);
    check_tile(1);
    check_vt_channels();
    check_leaks();
    sh_imgpreview_shutdown();

    {
        const wchar_t *leaves[] = { L"snap_gameresources.resources", L"snap_gameresources.index",
            L"gameresources.resources", L"gameresources.index", L"video\\intro\\logo.bik" };
        wchar_t p[MAX_PATH];
        for (int i = 0; i < (int)(sizeof leaves / sizeof leaves[0]); ++i) remove_file(leaves[i]);
        _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls\\base\\video\\intro", g_root); RemoveDirectoryW(p);
        _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls\\base\\video", g_root);        RemoveDirectoryW(p);
        _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls\\base", g_root);               RemoveDirectoryW(p);
        RemoveDirectoryW(g_root);
    }

    for (int i = 1; i < argc; ++i)
        if (strncmp(argv[i], "doom=", 5) == 0) check_installed(argv[i] + 5);
        else if (strcmp(argv[i], "nodoom") == 0) printf("installed archives: skipped (no -Doom)\n");

    if (failures) {
        fprintf(stderr, "asset_stage_material_test: %d failure(s)\n", failures);
        return 1;
    }
    puts("asset_stage_material_test: OK");
    return 0;
}
