/* asset_stage_fx_test.c -- the Asset Workbench "fx" stage (asset_stage_fx.c) through the ext 41 assets slot:
 * fx action timelines and their asset references, particle stages with the engine's reset values, ribbon
 * inheritance, flare subflares, electric bolts, material blend and a decoded BC1 sprite, and the failure
 * sentences. Synthetic containers are written to a temporary base folder; with doom=<game dir> every
 * installed fx, particle, ribbon, flare and ebolt record is parsed too (read-only). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/backend/imgpreview.c"
#include "../src/backend/asset_inspect.h"
#include "../src/backend/vt_channel.h"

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

/* ---- fixture writers (the .pindex row layout of imgpreview_pindex_test.c) ---- */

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

/* ---- the synthetic decls ---- */

static const char FX_DECL[] =
    "{\n\tedit = {\n\t\teditEvents = {\n\t\t\tnum = 6;\n"
    "\t\t\titem[0] = {\n\t\t\t\tname = \"burst\";\n\t\t\t\tgroup = \"boom\";\n\t\t\t\ttype = \"FX_PARTICLE\";\n"
    "\t\t\t\tdelay = {\n\t\t\t\t\tx = 0.1;\n\t\t\t\t\ty = 0.25;\n\t\t\t\t}\n\t\t\t\tduration = 1;\n\t\t\t\tfadeOutTime = 0.5;\n"
    "\t\t\t\tstartCondition = {\n\t\t\t\t\tnum = 1;\n\t\t\t\t\titem[0] = \"FX_NONE\";\n\t\t\t\t}\n"
    "\t\t\t\ttagNames = {\n\t\t\t\t\tnum = 1;\n\t\t\t\t\titem[0] = \"fx_head\";\n\t\t\t\t}\n"
    "\t\t\t\tparticleParms = {\n\t\t\t\t\tdeclPrt = \"particles/test/spark\";\n\t\t\t\t}\n\t\t\t}\n"
    "\t\t\titem[1] = {\n\t\t\t\tname = \"bang\";\n\t\t\t\ttype = \"FX_SOUND\";\n"
    "\t\t\t\tsoundParms = {\n\t\t\t\t\tsound = \"effects/test/bang\";\n\t\t\t\t}\n\t\t\t}\n"
    "\t\t\titem[2] = {\n\t\t\t\tname = \"glow\";\n\t\t\t\ttype = \"FX_LIGHT\";\n\t\t\t\tlooping = true;\n\t\t\t\tduration = -1;\n"
    "\t\t\t\tcolor = {\n\t\t\t\t\tx = 0.5;\n\t\t\t\t\ty = 0.25;\n\t\t\t\t}\n"
    "\t\t\t\tstartCondition = {\n\t\t\t\t\tnum = 2;\n\t\t\t\t\titem[0] = \"FX_START_DEATH_1\";\n\t\t\t\t\titem[1] = \"FX_NONE\";\n\t\t\t\t}\n"
    "\t\t\t\tlightParms = {\n\t\t\t\t\tradius = {\n\t\t\t\t\t\tx = 200;\n\t\t\t\t\t}\n\t\t\t\t\tlightMtr = \"lights/test/round\";\n"
    "\t\t\t\t\tintensityTable = \"tables/test/flicker\";\n\t\t\t\t}\n\t\t\t}\n"
    "\t\t\titem[3] = {\n\t\t\t\ttype = \"FX_RIBBON\";\n\t\t\t\tribbonParms = {\n\t\t\t\t\tdeclRibbon = \"ribbon/test/beam\";\n\t\t\t\t}\n\t\t\t}\n"
    "\t\t\titem[4] = {\n\t\t\t\ttype = \"FX_SCREEN_SHAKE\";\n\t\t\t\tduration = 0.4;\n"
    "\t\t\t\tscreenShakeParms = {\n\t\t\t\t\tadvancedShakeDecl = \"shakes/test/thud\";\n\t\t\t\t}\n\t\t\t}\n"
    "\t\t\titem[5] = {\n\t\t\t\ttype = \"FX_RENDERPARM\";\n\t\t\t\trenderParmParms = {\n\t\t\t\t\tdeclRenderParm = \"bloomcolor\";\n\t\t\t\t}\n\t\t\t}\n"
    "\t\t}\n\t}\n}\n";

/* An fx that inherits the one above and replaces its first item's particle and duration. */
static const char FX_CHILD[] =
    "{\n\tinherit = \"fx/test/boom\";\n\tedit = {\n\t\teditEvents = {\n"
    "\t\t\titem[0] = {\n\t\t\t\tduration = 3;\n\t\t\t\tparticleParms = {\n\t\t\t\t\tdeclPrt = \"particles/test/other\";\n\t\t\t\t}\n\t\t\t}\n"
    "\t\t}\n\t}\n}\n";

static const char PRT_DECL[] =
    "{\n\tedit = {\n\t\tbounds = {\n\t\t\tb = {\n\t\t\t\tb[0] = {\n\t\t\t\t\tx = -8;\n\t\t\t\t\ty = -8;\n\t\t\t\t\tz = -8;\n\t\t\t\t}\n"
    "\t\t\t\tb[1] = {\n\t\t\t\t\tx = 8;\n\t\t\t\t\ty = 8;\n\t\t\t\t\tz = 24;\n\t\t\t\t}\n\t\t\t}\n\t\t}\n"
    "\t\ttableDecls = {\n\t\t\tnum = 1;\n\t\t\titem[0] = \"tables/test/ramp\";\n\t\t}\n"
    "\t\tmaxSystemDuration = 1820;\n"
    "\t\tstages = {\n\t\t\tnum = 2;\n"
    "\t\t\titem[0] = {\n\t\t\t\tstageName = \"Sparks\";\n"
    "\t\t\t\tsystemProperties = {\n\t\t\t\t\tmaterial = \"textures/test/spark_mat\";\n\t\t\t\t\ttotalParticles = 12;\n"
    "\t\t\t\t\tcycles = 1;\n\t\t\t\t\tparticleLife = {\n\t\t\t\t\t\tval0 = 0.5;\n\t\t\t\t\t\tval1 = 0.75;\n\t\t\t\t\t}\n"
    "\t\t\t\t\tspawnBunching = 0;\n\t\t\t\t}\n"
    "\t\t\t\tcolorAttributes = {\n\t\t\t\t\tbaseColor = {\n\t\t\t\t\t\tbaseColor[1] = {\n\t\t\t\t\t\t\tval0 = 0.5;\n\t\t\t\t\t\t\tval1 = 0.5;\n\t\t\t\t\t\t}\n\t\t\t\t\t}\n"
    "\t\t\t\t\tfadeColor = {\n\t\t\t\t\t\tx = 1;\n\t\t\t\t\t}\n\t\t\t\t\tfadeOutFraction = 0.5;\n\t\t\t\t}\n"
    "\t\t\t\tsize = {\n\t\t\t\t\tsize = {\n\t\t\t\t\t\tsize[0] = {\n\t\t\t\t\t\t\tval1 = 7;\n\t\t\t\t\t\t\tvariance = 0.15;\n\t\t\t\t\t\t}\n\t\t\t\t\t}\n\t\t\t\t}\n"
    "\t\t\t\tspeed = {\n\t\t\t\t\tspeed = {\n\t\t\t\t\t\tspeed[2] = {\n\t\t\t\t\t\t\tval0 = 100;\n\t\t\t\t\t\t\tval1 = 20;\n"
    "\t\t\t\t\t\t\tcalcType = \"PARTICLE_CALC_PARAMETRIC_EVAL\";\n\t\t\t\t\t\t}\n\t\t\t\t\t}\n\t\t\t\t}\n"
    "\t\t\t\tdirection = {\n\t\t\t\t\ttype = \"PDIR_SPEED\";\n\t\t\t\t\tparms = {\n\t\t\t\t\t\tparms[0] = 30;\n\t\t\t\t\t}\n\t\t\t\t}\n"
    "\t\t\t\tgravity = {\n\t\t\t\t\tgravity = {\n\t\t\t\t\t\tval0 = 50;\n\t\t\t\t\t\tval1 = 50;\n\t\t\t\t\t}\n\t\t\t\t\tworld = true;\n\t\t\t\t}\n"
    "\t\t\t\torientation = {\n\t\t\t\t\ttype = \"POR_AIMED\";\n\t\t\t\t\tsegmentLength = 6;\n\t\t\t\t}\n"
    "\t\t\t\ttexAnimation = {\n\t\t\t\t\ttype = \"PANIM_TYPE_CYLE_RATE\";\n\t\t\t\t\tnumColumns = 2;\n\t\t\t\t\tnumRows = 2;\n\t\t\t\t}\n"
    "\t\t\t}\n"
    "\t\t\titem[1] = {\n\t\t\t\tstageName = \"Smoke\";\n"
    "\t\t\t\tsystemProperties = {\n\t\t\t\t\tmaterial = \"textures/test/smoke_mat\";\n\t\t\t\t}\n\t\t\t}\n"
    "\t\t}\n\t}\n}\n";

static const char TABLE_RAMP[] = "{ clamp min 0 max 1 left 0 right 1 {0:0, 0.5:0.25, 1:1} }";
static const char MAT_SPARK[] = "{\nstageprogram\tbasicadd\nparticleuberparms1\t{ 0.000000, 0.400000 }\ntransmap\ttextures/test/spark.tga\n}\n";
/* A particle material whose texture is only in a transsortatlas (not indexed): no sprite, said why. */
static const char MAT_SMOKE[] = "{\nstageprogram\ttranssortblend\ntransatlasmap\t\"textures/test/smoke.tga\"\ntransmap\t_transsortimageatlas\n}\n";
/* A particle material whose texture IS in transsortatlas (BC5 LA). */
static const char MAT_BC5[] = "{\nstageprogram\ttranssortblend\ntransatlasmap\t\"textures/test/bc5_smoke.tga\"\ntransmap\t_transsortimageatlas\n}\n";
/* A light material using sampler-word prefixes referencing a lightatlas image (BC4). */
static const char MAT_LIGHT[] = "{\nstageprogram\tlight\nlightProjectMap\tborderClamp uncompressed lights/test/proj\n}\n";
/* A VT-backed material with no separate .bimage. */
static const char MAT_VT[] = "{\nstageprogram\tlitsolid\nvirtualtexturemap\t_vmtr\n}\n";

static const char RIB_BASE[] =
    "{\n\tedit = {\n\t\tmaterial = \"textures/test/spark_mat\";\n\t\tstartWidth = 10;\n\t\tendWidth = 4;\n"
    "\t\tduration = 500;\n\t\tturbulence = {\n\t\t\tfrequency = 0.02;\n\t\t\tmagnitude = 1;\n\t\t}\n\t}\n}\n";
static const char RIB_CHILD[] =
    "{\n\tinherit = \"ribbon/test/base\";\n\tedit = {\n\t\tendWidth = 2;\n\t\tcolor = {\n\t\t\tz = 0.25;\n\t\t}\n"
    "\t\thelix = {\n\t\t\tradius = 3;\n\t\t}\n\t}\n}\n";

static const char FLARE_DECL[] =
    "{\n\tedit = {\n\t\tsubflares = {\n\t\t\tnum = 2;\n"
    "\t\t\titem[0] = {\n\t\t\t\twidth = 0.4;\n\t\t\t\theight = 0.2;\n\t\t\t\tposition = 0.3;\n"
    "\t\t\t\tcolor = {\n\t\t\t\t\tg = 0.5;\n\t\t\t\t\ta = 0.75;\n\t\t\t\t}\n\t\t\t\tmtr = \"textures/test/spark_mat\";\n\t\t\t}\n"
    "\t\t\titem[1] = {\n\t\t\t\twidth = 0.1;\n\t\t\t\theight = 0.1;\n"
    "\t\t\t\tcolor = {\n\t\t\t\t\tx = 0.25;\n\t\t\t\t}\n\t\t\t\tmtr = \"textures/test/missing\";\n\t\t\t}\n"
    "\t\t}\n\t\tbrightness = 0.5;\n\t}\n}\n";

static const char BOLT_DECL[] =
    "{\n\tedit = {\n\t\tmaterial = \"textures/test/spark_mat\";\n\t\tstartWidth = 60;\n\t\tendWidth = 30;\n"
    "\t\tmaxDeviation = 25;\n\t\tbrightness = 7;\n\t\tsubdivisions = 4;\n\t\tbranchProbability = 0.5;\n"
    "\t\tbranchLength = {\n\t\t\tx = 25;\n\t\t\ty = 40;\n\t\t}\n\t\tjitterTable = \"electric/test\";\n\t\tjitterSpeed = 0.6;\n\t}\n}\n";

/* Malformed text: an unclosed block, stray tokens and a comment. Parsing must stay bounded and answer. */
static const char BAD_DECL[] = "{ // broken\n edit = { stages = { num = 3; item[0] = { stageName = \"x\" ; } ; = ; } } } } {";

/* An 8x8 BC1 .bimage: colour0 0xFFFF (white) with every index 0, one mip. */
static size_t build_bimage(unsigned char *out)
{
    memset(out, 0, 0x2A + 0x14 + 32);
    memcpy(out + 4, "\x07MIB", 4);
    put_le32(out + 0x20, 10);                   /* BC1 */
    size_t o = 0x2A;
    put_be32(out + o, 0); put_be32(out + o + 4, 0); put_be32(out + o + 8, 8); put_be32(out + o + 12, 8);
    put_be32(out + o + 16, 32);
    o += 0x14;
    for (int b = 0; b < 4; b++) { out[o + b * 8] = 0xFF; out[o + b * 8 + 1] = 0xFF; }
    return o + 32;
}

static size_t build_bimage_4x4(unsigned char *out, unsigned fmt, const unsigned char *data, unsigned sz)
{
    memset(out, 0, 0x2A + 0x14 + sz);
    memcpy(out + 4, "\x07MIB", 4);
    put_le32(out + 0x20, fmt);
    size_t o = 0x2A;
    put_be32(out + o, 0); put_be32(out + o + 4, 0); put_be32(out + o + 8, 4); put_be32(out + o + 12, 4);
    put_be32(out + o + 16, sz);
    o += 0x14;
    memcpy(out + o, data, sz);
    return o + sz;
}

static unsigned char g_snap[32 * 1024], g_camp[4096];
static size_t g_snapLen, g_campLen;

static unsigned long long add(unsigned char *buf, size_t *len, const void *bytes, size_t n)
{
    unsigned long long at = *len;
    memcpy(buf + *len, bytes, n);
    *len += n;
    return at;
}

#define ROW(type, name, buf, len, text) { type, name, add(buf, len, text, sizeof text - 1), sizeof text - 1, sizeof text - 1, 0 }

static void write_containers(void)
{
    sh_imgpreview_shutdown();
    g_snapLen = g_campLen = 0;
    unsigned char bim[256], bc5Bim[256], bc4Bim[256];
    size_t bimLen = build_bimage(bim);
    unsigned long long bimAt = add(g_snap, &g_snapLen, bim, bimLen);
    static const unsigned char bc5Blk[16] = { 210, 40, 0, 0, 0, 0, 0, 0,  175, 20, 0, 0, 0, 0, 0, 0 };
    size_t bc5Len = build_bimage_4x4(bc5Bim, 25, bc5Blk, 16);
    unsigned long long bc5At = add(g_snap, &g_snapLen, bc5Bim, bc5Len);
    static const unsigned char bc4Blk[8] = { 190, 30, 0, 0, 0, 0, 0, 0 };
    size_t bc4Len = build_bimage_4x4(bc4Bim, 24, bc4Blk, 8);
    unsigned long long bc4At = add(g_snap, &g_snapLen, bc4Bim, bc4Len);
    const row_t snap[] = {
        ROW("fx", "fx/test/boom", g_snap, &g_snapLen, FX_DECL),
        ROW("fx", "fx/test/child", g_snap, &g_snapLen, FX_CHILD),
        ROW("particle", "particles/test/spark", g_snap, &g_snapLen, PRT_DECL),
        ROW("particle", "particles/test/bad", g_snap, &g_snapLen, BAD_DECL),
        ROW("material", "textures/test/spark_mat", g_snap, &g_snapLen, MAT_SPARK),
        ROW("table", "tables/test/ramp", g_snap, &g_snapLen, TABLE_RAMP),
        ROW("material", "textures/test/smoke_mat", g_snap, &g_snapLen, MAT_SMOKE),
        ROW("material", "textures/test/bc5_mat", g_snap, &g_snapLen, MAT_BC5),
        ROW("material", "textures/test/light_mat", g_snap, &g_snapLen, MAT_LIGHT),
        ROW("material", "textures/test/vt_mat", g_snap, &g_snapLen, MAT_VT),
        { "image", "textures/test/spark.tga", bimAt, (unsigned)bimLen, (unsigned)bimLen, 0 },
        { "transsortatlas", "textures/test/bc5_smoke", bc5At, (unsigned)bc5Len, (unsigned)bc5Len, 0 },
        { "lightatlas", "lights/test/proj", bc4At, (unsigned)bc4Len, (unsigned)bc4Len, 0 },
        ROW("ribbon", "ribbon/test/base", g_snap, &g_snapLen, RIB_BASE),
        ROW("ribbon", "ribbon/test/beam", g_snap, &g_snapLen, RIB_CHILD),
        ROW("flare", "flares/test/glow", g_snap, &g_snapLen, FLARE_DECL),
    };
    const row_t camp[] = {
        ROW("ebolt", "ebolt/test/arc", g_camp, &g_campLen, BOLT_DECL),
        ROW("material", "textures/test/spark_mat", g_camp, &g_campLen, MAT_SPARK),
    };
    CHECK(write_file(L"snap_gameresources.resources", g_snap, g_snapLen));
    CHECK(write_file(L"snap_gameresources.index", g_buf, build_index(snap, (int)(sizeof snap / sizeof snap[0]))));
    CHECK(write_file(L"gameresources.resources", g_camp, g_campLen));
    /* the Campaign box has no image row: its material's sprite falls back to the SnapMap image */
    CHECK(write_file(L"gameresources.index", g_buf, build_index(camp, (int)(sizeof camp / sizeof camp[0]))));
}

/* ---- slot helpers ---- */

static char *inspect(int kind, const char *name, const char *action, const char *args, int *ok)
{
    sh_assets_call call;
    memset(&call, 0, sizeof call);
    call.op = SH_ASSETS_INSPECT; call.kind = kind; call.name = name; call.stage = "fx"; call.action = action;
    call.args = args;
    *ok = sh_assets_slot(NULL, &call);
    return call.out;
}

static int valid_json(const char *s)
{
    sh_json_kind k;
    return s && sh_json_validate(s, strlen(s), 64, &k) && k == SH_JSON_OBJECT;
}

static int has(const char *s, const char *needle) { return s && strstr(s, needle) != NULL; }

/* The base64 field's first decoded bytes. */
static int b64_first(const char *s, unsigned char out[3])
{
    static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const char *p = strstr(s, "\"rgba\":\"");
    if (!p) return 0;
    p += 8;
    unsigned v = 0;
    for (int i = 0; i < 4; i++) {
        const char *c = strchr(T, p[i]);
        if (!c || !p[i]) return 0;
        v = v << 6 | (unsigned)(c - T);
    }
    out[0] = (unsigned char)(v >> 16); out[1] = (unsigned char)(v >> 8); out[2] = (unsigned char)v;
    return 1;
}

static void check_fx(void)
{
    int ok = 0;
    char *s = inspect(SH_ASSET_FX | SH_ASSET_FLAG_SNAPMAP, "fx/test/boom", "parse", "{}", &ok);
    CHECK(ok && valid_json(s));
    CHECK(has(s, "\"kind\":\"fx\"") && has(s, "\"inherit\":[]") && has(s, "\"source\":\"snapmap\""));
    /* item 0: a particle with a delay range, a fade and a tag; FX_NONE is not a start condition */
    CHECK(has(s, "\"name\":\"burst\",\"group\":\"boom\",\"type\":\"FX_PARTICLE\",\"label\":\"Particle\",\"lane\":0,\"start\":0.1,\"startMax\":0.25,\"duration\":1,\"infinite\":false"));
    CHECK(has(s, "\"startOn\":[],") && has(s, "\"tags\":[\"fx_head\"]"));
    /* item 1: a sound with the engine's 2 s reset duration */
    CHECK(has(s, "\"type\":\"FX_SOUND\",\"label\":\"Sound\",\"lane\":1,\"start\":0,\"startMax\":0,\"duration\":2,"));
    /* item 2: an endless looping light, its colour defaulting z and w to 1, a death start condition */
    CHECK(has(s, "\"type\":\"FX_LIGHT\",\"label\":\"Light\",\"lane\":2") && has(s, "\"infinite\":true,\"looping\":true"));
    CHECK(has(s, "\"hasColor\":true,\"color\":[0.5,0.25,1,1]") && has(s, "\"startOn\":[\"FX_START_DEATH_1\"]"));
    CHECK(has(s, "[\"radius.x\",\"200\"]") && has(s, "[\"lightMtr\",\"lights/test/round\"]"));
    CHECK(has(s, "\"lane\":3") && has(s, "\"type\":\"FX_SCREEN_SHAKE\",\"label\":\"Screen shake\",\"lane\":4"));
    CHECK(has(s, "\"type\":\"FX_RENDERPARM\",\"label\":\"Render parm\",\"lane\":5"));
    /* referenced assets, typed for the Assets tab */
    CHECK(has(s, "{\"type\":\"particle\",\"path\":\"particles/test/spark\",\"key\":\"declPrt\",\"count\":1}"));
    CHECK(has(s, "{\"type\":\"sound\",\"path\":\"effects/test/bang\",\"key\":\"sound\",\"count\":1}"));
    CHECK(has(s, "{\"type\":\"light\",\"path\":\"lights/test/round\"") && has(s, "{\"type\":\"table\",\"path\":\"tables/test/flicker\""));
    CHECK(has(s, "{\"type\":\"ribbon\",\"path\":\"ribbon/test/beam\"") && has(s, "{\"type\":\"screenShake\",\"path\":\"shakes/test/thud\""));
    CHECK(!has(s, "bloomcolor\",\"key\""));     /* a render parm is not a browsable asset */
    /* the burst ends at 0.25 + 1 + 0.5 = 1.75, the sound and the ribbon at their 2 s reset; the endless light
     * adds no end, only its 2 s of span */
    CHECK(has(s, "\"duration\":2,\"span\":2,\"looping\":true"));
    sh_iface_text_free(s);

    /* inheritance: the child's first item overrides duration and particle, the rest comes from the parent */
    s = inspect(SH_ASSET_FX, "fx/test/child", "parse", "", &ok);
    CHECK(ok && valid_json(s));
    CHECK(has(s, "\"inherit\":[\"fx/test/boom\"]"));
    CHECK(has(s, "\"name\":\"burst\",\"group\":\"boom\",\"type\":\"FX_PARTICLE\",\"label\":\"Particle\",\"lane\":0,\"start\":0.1,\"startMax\":0.25,\"duration\":3,"));
    CHECK(has(s, "\"path\":\"particles/test/other\"") && has(s, "\"type\":\"FX_RENDERPARM\""));
    sh_iface_text_free(s);
}

static void check_particle(void)
{
    int ok = 0;
    char *s = inspect(SH_ASSET_PARTICLE | SH_ASSET_FLAG_SNAPMAP, "particles/test/spark", "parse", "{}", &ok);
    CHECK(ok && valid_json(s));
    CHECK(has(s, "\"kind\":\"particle\"") && has(s, "\"maxSystemDuration\":1.82") && has(s, "\"bounds\":[[-8,-8,-8],[8,8,24]]"));
    CHECK(has(s, "\"tables\":[\"tables/test/ramp\"],\"tableCurves\":[[[0,0],[0.5,0.25],[1,1]]]"));
    /* stage 0: written values, and the resets for what it leaves out */
    CHECK(has(s, "\"name\":\"Sparks\",\"gpu\":false,\"material\":\"textures/test/spark_mat\",\"mesh\":\"\",\"blend\":\"add\",\"program\":\"basicadd\""));
    CHECK(has(s, "\"count\":12,\"cycles\":1,\"life\":{\"val0\":0.5,\"val1\":0.75,\"variance\":0,\"calc\":\"generic\",\"table\":-1}"));
    CHECK(has(s, "\"bunching\":0,"));
    /* baseColor[0] left out is 1; baseColor[1] written; fadeColor x written, the rest 0 */
    CHECK(has(s, "\"color\":[{\"val0\":1,\"val1\":1,\"variance\":0,\"calc\":\"generic\",\"table\":-1},{\"val0\":0.5,\"val1\":0.5,"));
    CHECK(has(s, "\"fadeColor\":[1,0,0,0],\"fadeIn\":0.1,\"fadeOut\":0.5"));
    /* size[0] writes only val1: val0 keeps the reset 4, calc the reset PARAMETRIC_EVAL */
    CHECK(has(s, "\"size\":{\"val0\":4,\"val1\":7,\"variance\":0.15,\"calc\":\"eval\",\"table\":-1}"));
    CHECK(has(s, "\"speed\":[{\"val0\":0,\"val1\":0,\"variance\":0,\"calc\":\"integrate\",\"table\":-1},{\"val0\":0,\"val1\":0,\"variance\":0,\"calc\":\"integrate\",\"table\":-1},{\"val0\":100,\"val1\":20,\"variance\":0,\"calc\":\"eval\""));
    CHECK(has(s, "\"direction\":{\"type\":\"PDIR_SPEED\",\"angle\":30}"));
    CHECK(has(s, "\"gravity\":{\"val0\":50,\"val1\":50,") && has(s, "\"gravityWorld\":true"));
    CHECK(has(s, "\"orientation\":{\"type\":\"POR_AIMED\",\"segmentLength\":6"));
    CHECK(has(s, "\"tex\":{\"type\":\"PANIM_TYPE_CYLE_RATE\",\"columns\":2,\"rows\":2"));
    /* stage 1: every reset */
    CHECK(has(s, "\"name\":\"Smoke\",\"gpu\":false,\"material\":\"textures/test/smoke_mat\",\"mesh\":\"\",\"blend\":\"alpha\",\"program\":\"transsortblend\""));
    CHECK(has(s, "\"count\":100,\"cycles\":0,\"life\":{\"val0\":1.5,\"val1\":1.5,"));
    CHECK(has(s, "\"bunching\":1,"));
    CHECK(has(s, "\"fadeColor\":[0,0,0,0],\"fadeIn\":0.1,\"fadeOut\":0.25"));
    CHECK(has(s, "\"size\":{\"val0\":4,\"val1\":4,\"variance\":0,\"calc\":\"eval\""));
    CHECK(has(s, "\"direction\":{\"type\":\"PDIR_CONE\",\"angle\":90}") && has(s, "\"distribution\":{\"type\":\"PDIST_RECT\""));
    /* materials and the primary sprite (the decoded BC1 image: white) */
    CHECK(has(s, "{\"name\":\"textures/test/spark_mat\",\"found\":true,\"program\":\"basicadd\",\"blend\":\"add\",\"image\":\"textures/test/spark.tga\",\"sprite\":true,\"factor\":1,"));
    CHECK(has(s, "{\"name\":\"textures/test/smoke_mat\",\"found\":true,\"program\":\"transsortblend\",\"blend\":\"alpha\",\"image\":\"textures/test/smoke.tga\",\"sprite\":false,\"factor\":1,"));
    CHECK(has(s, "\"primaryMaterial\":\"textures/test/spark_mat\""));
    CHECK(has(s, "\"sprite\":{\"material\":\"textures/test/spark_mat\",\"image\":\"textures/test/spark.tga\",\"program\":\"basicadd\",\"blend\":\"add\",\"width\":8,\"height\":8,\"w\":8,\"h\":8,\"rgba\":\""));
    unsigned char px[3];
    CHECK(b64_first(s, px) && px[0] == 0xFF && px[1] == 0xFF && px[2] == 0xFF);
    CHECK(has(s, "{\"type\":\"material\",\"path\":\"textures/test/spark_mat\",\"key\":\"material\",\"count\":1}"));
    CHECK(has(s, "{\"type\":\"table\",\"path\":\"tables/test/ramp\",\"key\":\"tableDecls\",\"count\":1}"));
    sh_iface_text_free(s);

    /* malformed text still answers one JSON value */
    s = inspect(SH_ASSET_PARTICLE, "particles/test/bad", "parse", "{}", &ok);
    CHECK(ok && valid_json(s) && has(s, "\"name\":\"x\""));
    sh_iface_text_free(s);
}

static void check_ribbon_flare_bolt(void)
{
    int ok = 0;
    char *s = inspect(SH_ASSET_RIBBON | SH_ASSET_FLAG_SNAPMAP, "ribbon/test/beam", "parse", "{}", &ok);
    CHECK(ok && valid_json(s));
    CHECK(has(s, "\"kind\":\"ribbon\",\"inherit\":[\"ribbon/test/base\"]"));
    CHECK(has(s, "\"material\":\"textures/test/spark_mat\",\"blend\":\"add\",\"startWidth\":10,\"endWidth\":2,\"duration\":0.5"));
    CHECK(has(s, "\"color\":[1,1,0.25,1]") && has(s, "\"turbulence\":{\"frequency\":0.02,\"magnitude\":1,"));
    CHECK(has(s, "\"helix\":{\"radius\":3,") && has(s, "\"fields\":[[\"endWidth\",\"2\"],[\"color.z\",\"0.25\"],[\"helix.radius\",\"3\"]]"));
    CHECK(has(s, "\"sprite\":{\"material\":\"textures/test/spark_mat\""));
    sh_iface_text_free(s);

    s = inspect(SH_ASSET_FLARE, "flares/test/glow", "parse", "{}", &ok);
    CHECK(ok && valid_json(s));
    CHECK(has(s, "\"brightness\":0.5") && has(s, "\"position\":0.3,"));
    CHECK(has(s, "\"color\":[1,0.5,1,0.75]") && has(s, "\"color\":[0.25,1,1,1]"));
    CHECK(has(s, "{\"name\":\"textures/test/missing\",\"found\":false,\"program\":\"\",\"blend\":\"alpha\",\"image\":\"\",\"sprite\":false,\"factor\":1,"));
    CHECK(has(s, "\"primaryMaterial\":\"textures/test/spark_mat\""));
    sh_iface_text_free(s);

    /* the Campaign-only bolt; its material's image lives in the SnapMap box and is still found */
    s = inspect(SH_ASSET_EBOLT | SH_ASSET_FLAG_CAMPAIGN, "ebolt/test/arc", "parse", "{}", &ok);
    CHECK(ok && valid_json(s));
    CHECK(has(s, "\"source\":\"campaign\"") && has(s, "\"kind\":\"ebolt\""));
    CHECK(has(s, "\"startWidth\":60,\"endWidth\":30,\"maxDeviation\":25,\"subdivisions\":4,\"brightness\":7,\"color\":[1,1,1,1]"));
    CHECK(has(s, "\"branchLength\":[25,40]") && has(s, "\"jitterTable\":\"electric/test\""));
    CHECK(has(s, "{\"type\":\"table\",\"path\":\"electric/test\",\"key\":\"jitterTable\",\"count\":1}"));
    CHECK(has(s, "\"sprite\":{\"material\":\"textures/test/spark_mat\""));
    sh_iface_text_free(s);
}

static void check_sprite_and_failures(void)
{
    int ok = 0;
    char *s = inspect(SH_ASSET_PARTICLE, "particles/test/spark", "sprite", "{\"material\":\"textures/test/spark_mat\",\"size\":16}", &ok);
    CHECK(ok && valid_json(s) && has(s, "\"w\":8,\"h\":8"));
    sh_iface_text_free(s);
    s = inspect(SH_ASSET_PARTICLE, "particles/test/spark", "sprite", "{\"material\":\"textures/test/smoke_mat\"}", &ok);
    CHECK(!ok && s && strcmp(s, "This material's texture is packed in an atlas the Workbench cannot read yet.") == 0);
    sh_iface_text_free(s);
    s = inspect(SH_ASSET_PARTICLE, "particles/test/spark", "sprite", "{\"material\":\"textures/test/none\"}", &ok);
    CHECK(!ok && s && strcmp(s, "This material is not in the game's files.") == 0);
    sh_iface_text_free(s);
    s = inspect(SH_ASSET_PARTICLE, "particles/test/spark", "sprite", "{}", &ok);
    CHECK(!ok && s && strcmp(s, "Choose a material to preview.") == 0);
    sh_iface_text_free(s);
    s = inspect(SH_ASSET_MATERIAL, "textures/test/spark_mat", "parse", "{}", &ok);
    CHECK(!ok && s && strstr(s, "The FX view reads"));
    sh_iface_text_free(s);
    s = inspect(SH_ASSET_FX, "fx/test/none", "parse", "{}", &ok);
    CHECK(!ok && s && strcmp(s, "This asset is not in the game's files.") == 0);
    sh_iface_text_free(s);
    s = inspect(SH_ASSET_FX, "fx/test/boom", "nope", "{}", &ok);
    CHECK(!ok && s && strcmp(s, "The fx stage has no action named \"nope\".") == 0);
    sh_iface_text_free(s);
    /* STAGES lists the two actions */
    sh_assets_call call;
    memset(&call, 0, sizeof call);
    call.op = SH_ASSETS_STAGES;
    CHECK(sh_assets_slot(NULL, &call) && has(call.out, "{\"id\":\"fx\",\"actions\":[\"parse\",\"sprite\"]}"));
    sh_iface_text_free(call.out);
}

static int mock_fx_vt_reader(const char *material, const char *pages_stem, int plane,
                             unsigned max_edge, unsigned char **rgba, unsigned *w, unsigned *h,
                             sh_vt_channel_info *info)
{
    (void)pages_stem; (void)max_edge;
    if (info) memset(info, 0, sizeof *info);
    if (!material || strcmp(material, "textures/test/vt_mat") != 0 || plane != SH_VT_PLANE_ALBEDO) return 0;
    if (info) { info->available = 1; info->rect[2] = 64; info->rect[3] = 64; }
    if (!rgba) return 1;
    unsigned char *buf = (unsigned char *)malloc(4u * 4u * 4u);
    if (!buf) return -1;
    for (int i = 0; i < 16; ++i) { buf[i * 4] = 88; buf[i * 4 + 1] = 177; buf[i * 4 + 2] = 44; buf[i * 4 + 3] = 255; }
    *rgba = buf; *w = 4; *h = 4;
    return 1;
}

static void check_atlas_and_vt_sprites(void)
{
    int ok = 0;
    unsigned char px[3];
    /* transsortatlas BC5 (format 25) sprite resolves even when the decl has a .tga suffix. */
    char *s = inspect(SH_ASSET_PARTICLE | SH_ASSET_FLAG_SNAPMAP, "particles/test/spark", "sprite",
                      "{\"material\":\"textures/test/bc5_mat\",\"size\":16}", &ok);
    CHECK(ok && valid_json(s) && has(s, "\"image\":\"textures/test/bc5_smoke\"") && has(s, "\"w\":4,\"h\":4"));
    CHECK(b64_first(s, px) && px[0] == 210 && px[1] == 210 && px[2] == 210);
    sh_iface_text_free(s);

    /* lightatlas sprite with leading sampler words in lightProjectMap. */
    s = inspect(SH_ASSET_PARTICLE | SH_ASSET_FLAG_SNAPMAP, "particles/test/spark", "sprite",
                "{\"material\":\"textures/test/light_mat\",\"size\":16}", &ok);
    CHECK(ok && valid_json(s) && has(s, "\"image\":\"lights/test/proj\"") && has(s, "\"w\":4,\"h\":4"));
    CHECK(b64_first(s, px) && px[0] == 190 && px[1] == 190 && px[2] == 190);
    sh_iface_text_free(s);

    /* VT-backed sprite material through vt_channel.h. */
    sh_vt_channel_set_reader(mock_fx_vt_reader);
    s = inspect(SH_ASSET_PARTICLE | SH_ASSET_FLAG_SNAPMAP, "particles/test/spark", "sprite",
                "{\"material\":\"textures/test/vt_mat\",\"size\":16}", &ok);
    CHECK(ok && valid_json(s) && has(s, "\"width\":64,\"height\":64,\"w\":4,\"h\":4"));
    CHECK(b64_first(s, px) && px[0] == 88 && px[1] == 177 && px[2] == 44);
    sh_iface_text_free(s);
    sh_vt_channel_set_reader(NULL);
}

/* ---- the installed archives ---- */

static int list_next(const char **p, char *out, size_t cap)
{
    if (!*p || !**p) return 0;
    const char *e = strchr(*p, '\n');
    size_t n = e ? (size_t)(e - *p) : strlen(*p);
    size_t c = n < cap - 1 ? n : cap - 1;
    memcpy(out, *p, c); out[c] = 0;
    *p = e ? e + 1 : *p + n;
    return 1;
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
    static const struct { int kind; const char *label; } kinds[] = {
        { SH_ASSET_FX, "fx" }, { SH_ASSET_PARTICLE, "particle" }, { SH_ASSET_RIBBON, "ribbon" },
        { SH_ASSET_FLARE, "flare" }, { SH_ASSET_EBOLT, "ebolt" }
    };
    for (int k = 0; k < 5; k++) {
        for (int box = 0; box < 2; box++) {
            int flag = box ? SH_ASSET_FLAG_CAMPAIGN : SH_ASSET_FLAG_SNAPMAP;
            char *list = sh_imgpreview_list(kinds[k].kind | flag);
            const char *p = list;
            char name[512];
            int parsed = 0, bad = 0, sprites = 0, items = 0;
            ULONGLONG started = GetTickCount64(), slowest = 0;
            char slow[512] = "";
            while (list_next(&p, name, sizeof name)) {
                int ok = 0;
                ULONGLONG t0 = GetTickCount64();
                char *s = inspect(kinds[k].kind | flag, name, "parse", "{}", &ok);
                ULONGLONG dt = GetTickCount64() - t0;
                if (dt > slowest) { slowest = dt; strncpy_s(slow, sizeof slow, name, _TRUNCATE); }
                if (!ok || !valid_json(s)) {
                    if (bad++ < 5) fprintf(stderr, "  %s %s: %s\n", kinds[k].label, name, s ? s : "(null)");
                } else {
                    parsed++;
                    sprites += has(s, "\"sprite\":{");
                    for (const char *q = s; (q = strstr(q, "{\"index\":")) != NULL; q++) items++;
                }
                sh_iface_text_free(s);
            }
            CHECK(bad == 0);
            CHECK(slowest < 1000);
            if (list && *list) CHECK(parsed > 0);
            printf("installed %s (%s): %d parsed, %d failed, %d actions/stages/subflares, %d with a sprite; "
                   "%llu ms, slowest %llu ms (%s)\n", kinds[k].label, box ? "campaign" : "snapmap", parsed, bad, items,
                   sprites, (unsigned long long)(GetTickCount64() - started), (unsigned long long)slowest, slow);
            sh_iface_text_free(list);
        }
    }

    /* Known records, read as the game ships them. */
    int ok = 0;
    char *s = inspect(SH_ASSET_FX | SH_ASSET_FLAG_CAMPAIGN, "fx/bounce_pad/bounce_pad_base_hell", "parse", "{}", &ok);
    CHECK(ok && has(s, "\"name\":\"light_anim\",\"group\":\"jumpPadHell\",\"type\":\"FX_LIGHT\""));
    CHECK(has(s, "{\"type\":\"particle\",\"path\":\"bounce_pad/bounce_pad_base_hell_01a\""));
    CHECK(has(s, "{\"type\":\"flare\",\"path\":\"flares/underneath_poi_flare_x\""));
    CHECK(has(s, "{\"type\":\"table\",\"path\":\"ca_hell_jumppad_light_tall\""));
    sh_iface_text_free(s);
    s = inspect(SH_ASSET_PARTICLE | SH_ASSET_FLAG_SNAPMAP, "weapons/assault/muzzleflash_1st", "parse", "{}", &ok);
    CHECK(ok && has(s, "\"name\":\"MuzzleFront\",\"gpu\":false,\"material\":\"textures/effects/particles/weapons/muzzleflash_front_l\""));
    CHECK(has(s, "\"name\":\"FlameFrag\""));
    CHECK(has(s, "\"size\":{\"val0\":4,\"val1\":7,\"variance\":0.15,\"calc\":\"eval\""));
    sh_iface_text_free(s);
    s = inspect(SH_ASSET_PARTICLE | SH_ASSET_FLAG_SNAPMAP, "weapons/grenade/explosion_default", "parse", "{}", &ok);
    CHECK(ok && has(s, "\"tableCurves\":[[[0,0],[0.0222008,0.257622],"));
    sh_iface_text_free(s);
    s = inspect(SH_ASSET_RIBBON | SH_ASSET_FLAG_SNAPMAP, "bfg_beam_arc", "parse", "{}", &ok);
    CHECK(ok && has(s, "\"material\":\"models/weapons/tracer/tracer_bfg\",\"blend\":\"add\",\"startWidth\":80,\"endWidth\":80,\"duration\":5"));
    CHECK(has(s, "\"electric\":true") && has(s, "\"sprite\":{"));
    sh_iface_text_free(s);
    s = inspect(SH_ASSET_FLARE | SH_ASSET_FLAG_SNAPMAP, "flares/powerup_flare", "parse", "{}", &ok);
    CHECK(ok && has(s, "\"brightness\":0.5") && has(s, "\"index\":7,\"material\":\"textures/sfx/lensflares/anamorphic/speck01\""));
    sh_iface_text_free(s);
    s = inspect(SH_ASSET_EBOLT | SH_ASSET_FLAG_CAMPAIGN, "lightning_bloodkeep_short", "parse", "{}", &ok);
    CHECK(ok && has(s, "\"material\":\"textures/ribbons/el_rock_lightning_02\"") && has(s, "\"startWidth\":60,\"endWidth\":60,\"maxDeviation\":25"));
    sh_iface_text_free(s);
    s = inspect(SH_ASSET_FLARE, "flares/powerup_flare", "sprite", "{\"material\":\"textures/sfx/lensflare5\",\"size\":32}", &ok);
    CHECK(ok && has(s, "\"blend\":\"add\"") && has(s, "\"rgba\":\""));
    sh_iface_text_free(s);
    sh_imgpreview_shutdown();
}

/* A manual aid: dump=<kind number>:<name> after doom=<dir> prints that installed record's parse answer. */
static void dump_record(const char *spec)
{
    int kind = atoi(spec), ok = 0;
    const char *name = strchr(spec, ':');
    if (!name) return;
    char *s = inspect(kind, name + 1, "parse", "{}", &ok);
    printf("%s\n", s ? s : "(null)");
    sh_iface_text_free(s);
}

int main(int argc, char **argv)
{
    wchar_t tmp[MAX_PATH], p[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    _snwprintf_s(g_root, MAX_PATH, _TRUNCATE, L"%lsfxstage-%lu", tmp, GetCurrentProcessId());
    CreateDirectoryW(g_root, NULL);
    _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls\\base", g_root);
    CreateDirectoryW(p, NULL);

    write_containers();
    check_fx();
    check_particle();
    check_ribbon_flare_bolt();
    check_sprite_and_failures();
    check_atlas_and_vt_sprites();
    sh_imgpreview_shutdown();

    {
        const wchar_t *leaves[] = { L"snap_gameresources.resources", L"snap_gameresources.index",
            L"gameresources.resources", L"gameresources.index" };
        for (int i = 0; i < (int)(sizeof leaves / sizeof leaves[0]); ++i) remove_file(leaves[i]);
        _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls\\base", g_root); RemoveDirectoryW(p);
        RemoveDirectoryW(g_root);
    }

    for (int i = 1; i < argc; ++i)
        if (strncmp(argv[i], "doom=", 5) == 0) check_installed(argv[i] + 5);
        else if (strcmp(argv[i], "nodoom") == 0) printf("installed archives: skipped (no -Doom)\n");
        else if (strncmp(argv[i], "dump=", 5) == 0) dump_record(argv[i] + 5);   /* after doom=<dir> */

    if (failures) {
        fprintf(stderr, "asset_stage_fx_test: %d failure(s)\n", failures);
        return 1;
    }
    puts("asset_stage_fx_test: OK");
    return 0;
}
