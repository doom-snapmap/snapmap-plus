/* asset_stage_env_test.c -- the Asset Workbench "env" stage (asset_stage_env.c) through the ext 41 assets slot:
 * env decls resolved through inherit with the snapmap/base baseline, light materials and atlas-only light images,
 * the light colour flicker, light cookies decoded from BC4 atlas images, and table decls evaluated as the engine
 * evaluates them. Synthetic containers are written to %TEMP%; with doom=<game dir> every installed env, light and
 * table is also read (read-only). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/backend/imgpreview.c"
#include "../src/backend/asset_inspect.h"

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

/* ---- fixture writers (the plain .index layout imgpreview reads when no .pindex is present) ---- */

typedef struct { const char *type, *name; unsigned long long off; unsigned usz; } row_t;

static void put_le32(unsigned char *p, unsigned v)
{ p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); p[2] = (unsigned char)(v >> 16); p[3] = (unsigned char)(v >> 24); }
static void put_be32(unsigned char *p, unsigned v)
{ p[0] = (unsigned char)(v >> 24); p[1] = (unsigned char)(v >> 16); p[2] = (unsigned char)(v >> 8); p[3] = (unsigned char)v; }
static void put_be64(unsigned char *p, unsigned long long v)
{ for (int i = 7; i >= 0; --i) { p[i] = (unsigned char)v; v >>= 8; } }

static unsigned char g_idx[64 * 1024];

static size_t build_index(const row_t *rows, int n)
{
    memset(g_idx, 0, sizeof g_idx);
    g_idx[0] = 0x05; memcpy(g_idx + 1, "SER", 3);
    put_be32(g_idx + 0x20, (unsigned)n);
    size_t o = 0x28;
    for (int i = 0; i < n; ++i) {
        const char *f[3] = { rows[i].type, rows[i].name, "payload/path" };
        for (int k = 0; k < 3; ++k) {
            unsigned l = (unsigned)strlen(f[k]);
            put_le32(g_idx + o, l); o += 4;
            memcpy(g_idx + o, f[k], l); o += l;
        }
        put_be64(g_idx + o, rows[i].off);
        put_be32(g_idx + o + 8, rows[i].usz);
        put_be32(g_idx + o + 12, rows[i].usz);
        o += (i + 1 < n) ? 25 : 21;
    }
    return o;
}

static int write_file(const wchar_t *leaf, const void *bytes, size_t n)
{
    wchar_t p[MAX_PATH];
    _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls\\base\\%ls", g_root, leaf);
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
    _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls\\base\\%ls", g_root, leaf);
    DeleteFileW(p);
}

typedef struct { unsigned char b[96 * 1024]; size_t n; } blob_t;
static blob_t g_snap, g_camp;

static unsigned long long put(blob_t *bl, const void *bytes, size_t n)
{
    unsigned long long at = bl->n;
    memcpy(bl->b + bl->n, bytes, n);
    bl->n += n;
    return at;
}

/* A BC4 light image: 8x8 at 255, then a 4x4 mip at 128. */
static size_t make_bim(unsigned char *out, unsigned top, unsigned w0)
{
    size_t o = 0x2A;
    memset(out, 0, 0x2A);
    memcpy(out + 4, "\x07MIB", 4);
    put_le32(out + 0x20, 24);
    unsigned w = w0;
    for (unsigned level = 0; w >= 4; level++, w /= 2) {
        unsigned blocks = (w / 4) * (w / 4);
        put_be32(out + o, level); put_be32(out + o + 4, 0); put_be32(out + o + 8, w); put_be32(out + o + 12, w);
        put_be32(out + o + 16, blocks * 8);
        o += 20;
        for (unsigned b = 0; b < blocks; b++) {
            memset(out + o, 0, 8);
            out[o] = (unsigned char)(level ? top / 2 : top);
            o += 8;
        }
    }
    while (o < 0x48) out[o++] = 0;
    return o;
}

/* A 6-face BC4 cubemap: each face f has constant intensity vals[f] at w0 x w0. */
static size_t make_cube_bim(unsigned char *out, unsigned w0, const unsigned char vals[6])
{
    size_t o = 0x2A;
    unsigned blocks = (w0 / 4) * (w0 / 4);
    memset(out, 0, 0x2A);
    memcpy(out + 4, "\x07MIB", 4);
    put_le32(out + 0x20, 24);
    for (unsigned face = 0; face < 6; face++) {
        put_be32(out + o, 0); put_be32(out + o + 4, face); put_be32(out + o + 8, w0); put_be32(out + o + 12, w0);
        put_be32(out + o + 16, blocks * 8);
        o += 20;
        for (unsigned b = 0; b < blocks; b++) {
            memset(out + o, 0, 8);
            out[o] = vals[face];
            o += 8;
        }
    }
    return o;
}

/* A 16384x4 BC4 mip0 followed by a 4x4 mip1 to verify the 16384 dimension cap. */
static size_t make_16k_bim(unsigned char *out)
{
    size_t o = 0x2A;
    unsigned blocks0 = (16384u / 4u) * 1u;
    memset(out, 0, 0x2A);
    memcpy(out + 4, "\x07MIB", 4);
    put_le32(out + 0x20, 24);
    put_be32(out + o, 0); put_be32(out + o + 4, 0); put_be32(out + o + 8, 16384); put_be32(out + o + 12, 4);
    put_be32(out + o + 16, blocks0 * 8);
    o += 20;
    memset(out + o, 0, blocks0 * 8);
    o += blocks0 * 8;
    put_be32(out + o, 1); put_be32(out + o + 4, 0); put_be32(out + o + 8, 4); put_be32(out + o + 12, 4);
    put_be32(out + o + 16, 8);
    o += 20;
    memset(out + o, 0, 8);
    out[o] = 192;
    o += 8;
    return o;
}

#define ENV_DEFAULT \
    "{\n\trenderParms {\n\t\tfogColor\t\t{ 0.0, 0.0, 0.0, 0.0 }\n\t\tfogStart\t\t0.0\n\t\tfogEnd\t\t32000.0\n" \
    "\t\tfogDensity\t\t0.02\n\t\tbloomWeight0\t\t1.0\n\t\tcolorCorrectionMasterGain\t\t1.0\n\t\tfilmGrain\t\t0.014\n\t}\n}"
#define ENV_BASE \
    "{\n\tinherit {\n\t\tdefault\n\t}\n\t\n\trenderParms {\n\t\tfogColor\t\t\t{ 0.04, 0.04, 0.06 }\n" \
    "\t\tfogStart\t\t\t32000.0\n\t}\n}"
#define ENV_HAZY \
    "{\r\n\tinherit {\r\n\t\tdefault\r\n\t}\r\n\trenderParms {\r\n\t\tfogColor\t\t\t{ 0.75, 0.75, 0.75 }\r\n" \
    "\t\tfogScale\t\t\t0.000250\r\n\t\tbloomDustMap\t\t\ttextures/system/lens_dirt.tga$bc7\r\n\t}\r\n}"
#define ENV_EQ      "{\n\tallowOverride = false;\n\trenderParms {\n\t\tvignetteScale\t\t1.000\n\t}\n}"
#define ENV_CYCLE   "{\n\tinherit {\n\t\ttest/cycle\n\t}\n\trenderParms {\n\t\tfilmGrain\t\t0.1\n\t}\n}"
#define ENV_ORPHAN  "{\n\tinherit {\n\t\ttest/missing\n\t}\n\trenderParms {\n\t\tfilmGrain\t\t0.2\n\t}\n}"
#define ENV_EMPTY   "{\n}"
#define ENV_CAMP_DEFAULT "{\n\trenderParms {\n\t\tfogColor\t\t{ 1, 0, 0 }\n\t}\n}"
#define ENV_CAMP    "{\n\tinherit {\n\t\tdefault\n\t}\n\trenderParms {\n\t\tfilmGrain\t\t0.3\n\t}\n}"
#define ENV_BLOCKS  "{\n\tinherit {\n\t\tdefault\n\t}\n\trenderParms {\n\t\tfogStart\t\t100.0\n\t}\n\tfog {\n\t\theightScale\t\t0.05\n\t}\n\tsky {\n\t\tskyMap\t\t\"textures/sky/hell\"\n\t\tintensity\t\t2.5\n\t}\n\tpostProcess {\n\t\tbloom {\n\t\t\tthreshold\t\t0.8\n\t\t}\n\t}\n\tlighting {\n\t\tambientScale\t\t0.75\n\t}\n}"
#define ENV_D0      "{\n\trenderParms {\n\t\tfogStart\t\t10\n\t}\n}"
#define ENV_D1      "{\n\tinherit {\n\t\ttest/d0\n\t}\n\trenderParms {\n\t\tfogEnd\t\t20\n\t}\n}"
#define ENV_D2      "{\n\tinherit {\n\t\ttest/d1\n\t}\n}"
#define ENV_D3      "{\n\tinherit {\n\t\ttest/d2\n\t}\n}"
#define ENV_D4      "{\n\tinherit {\n\t\ttest/d3\n\t}\n}"
#define ENV_D5      "{\n\tinherit {\n\t\ttest/d4\n\t}\n}"
#define ENV_D6      "{\n\tinherit {\n\t\ttest/d5\n\t}\n}"
#define ENV_D7      "{\n\tinherit {\n\t\ttest/d6\n\t}\n}"
#define ENV_D8      "{\n\tinherit {\n\t\ttest/d7\n\t}\n\trenderParms {\n\t\tfilmGrain\t\t0.09\n\t}\n}"

#define T_KEYED   "{ min 0.7 max 1 left 0 right 1 {0:0, 0.5:1, 1:0} }"
#define T_BLINK   "{ { 0, 1 } }"
#define T_SNAP    "{ snap { 0, -0.3333, -0.6666, -0.6666 } }"
#define T_CLAMP   "{ clamp { 0, 1, 2 } }"
#define T_SPLINE  "{ spline min 0 max 1 left 0 right 5 {0:0, 0.5:1, 1:0} }"
#define T_BROKEN  "{ min x }"

#define L_FLICKER \
    "{\nlightprojectmap\t\"borderClamp uncompressed lights/test_cookie\"\nlightfalloffmap\t\"borderClamp uncompressed lights/test_falloff\"\n" \
    "lightcoloranimation_table\t\"flicker_keyed\"\nlightcoloranimation_timescale\t0.500000\ntemp2\t0.500000\ntemp3\ttime * temp2\n" \
    "temp4\tflicker_keyed[temp3]\nlightcolor.x\ttemp4 * lightcolor\nlightcolor.y\ttemp4 * lightcolor\nlightcolor.z\ttemp4 * lightcolor\n" \
    "lightsatlasmap\t_lightimageatlas\nlightprojatlasscalebias\t{ 0.250000, 0.500000, 0.500000, 0.000000 }\n" \
    "lightfalloffatlasscalebias\t{ 0.250000, 0.500000, 0.000000, 0.000000 }\n}\n"
#define L_BLEND \
    "{\nstageprogram\tcoloronly\nlightprojectmap\t\"borderClamp lights_blended/test_flare\"\ntemp1\tblink[time]\ntemp2\t0.5\n" \
    "temp3\ttemp1 * temp2\ntemp4\ttemp3 + 0.2\nlightcolor.xyz\ttemp4 * lightcolor\nlightcolor.w\t( temp1 - 1 ) * -1\n}\n"
#define L_RED \
    "{\nlightprojectmap\t\"lights/test_cookie\"\ntemp1\tblink[time]\nlightcolor.x\ttemp1 * lightcolor\n}\n"
#define L_STEADY "{\nlightprojectmap\t\"lights/test_cookie\"\ntemp1\t0.5\nlightcolor\ttemp1 * lightcolor\n}\n"
#define L_PARM \
    "{\nlightprojectmap\t\"lights/test_cookie\"\nlightcolor.x\tparm3 * lightcolor\nlightrotation\ttime * 4\n}\n"
#define L_SOUND \
    "{\nlightprojectmap\t\"lights/test_cookie\"\nlightcolor\tsound * lightcolor\n}\n"
#define L_MATH \
    "{\nlightprojectmap\t\"lights/test_cookie\"\ntemp1\tsinTable[time * 0.5]\ntemp2\tcosTable[time * 0.5]\n" \
    "temp3\tsquareTable[time]\ntemp4\tsawtoothTable[time]\n" \
    "lightcolor.x\tclamp(abs(temp1), min(0.2, 0.5), max(0.8, 0.4)) * parm0\n" \
    "lightcolor.y\t(0.5 + 0.5 * temp2) * parm11\n" \
    "lightcolor.z\tclamp(0.5 * (temp3 + 1) * temp4, 0, 1)\n}\n"
#define L_MANY_TABLES \
    "{\nlightprojectmap\t\"lights/test_cookie\"\n" \
    "t1\tflicker_keyed[time]\nt2\tblink[time]\nt3\tsnapper[time]\nt4\tclamped[time]\nt5\tsplined[time]\nt6\tsinTable[time]\n" \
    "lightcolor\tclamp(t1 + t2 + t3 + t4 + t5 + t6, 0, 1)\n}\n"
#define L_UNKNOWN \
    "{\nlightprojectmap\t\"lights/test_cookie\"\nlightcolor.x\tbogusVar * lightcolor\n}\n"
#define L_CUBE \
    "{\nlightprojectmap\t\"lights/test_cube\"\n}\n"

static void write_fixtures(void)
{
    static unsigned char bim[512], bim2[512], cube[512], bim16k[40 * 1024];
    static const unsigned char cube_vals[6] = { 40, 80, 120, 160, 200, 240 };
    static char env_big[8192];
    size_t bl = make_bim(bim, 255, 8), bl2 = make_bim(bim2, 64, 4);
    size_t cbl = make_cube_bim(cube, 4, cube_vals);
    size_t big16l = make_16k_bim(bim16k);
    /* Build an env decl with 220 renderParms (> old 192 cap). */
    {
        size_t p = 0;
        p += (size_t)_snprintf_s(env_big + p, sizeof env_big - p, _TRUNCATE, "{\n\trenderParms {\n");
        for (int i = 0; i < 220; i++)
            p += (size_t)_snprintf_s(env_big + p, sizeof env_big - p, _TRUNCATE, "\t\tcustomParm%03d\t%d\n", i, i);
        p += (size_t)_snprintf_s(env_big + p, sizeof env_big - p, _TRUNCATE, "\t}\n}\n");
    }
    sh_imgpreview_shutdown();
    g_snap.n = g_camp.n = 0;
#define S(text) put(&g_snap, text, sizeof text - 1), (unsigned)(sizeof text - 1)
#define C(text) put(&g_camp, text, sizeof text - 1), (unsigned)(sizeof text - 1)
    const row_t snap[] = {
        { "env", "default", S(ENV_DEFAULT) },
        { "env", "snapmap/base", S(ENV_BASE) },
        { "env", "test/hazy", S(ENV_HAZY) },
        { "env", "test/eq", S(ENV_EQ) },
        { "env", "test/cycle", S(ENV_CYCLE) },
        { "env", "test/orphan", S(ENV_ORPHAN) },
        { "env", "test/empty", S(ENV_EMPTY) },
        { "env", "test/blocks", S(ENV_BLOCKS) },
        { "env", "test/d0", S(ENV_D0) },
        { "env", "test/d1", S(ENV_D1) },
        { "env", "test/d2", S(ENV_D2) },
        { "env", "test/d3", S(ENV_D3) },
        { "env", "test/d4", S(ENV_D4) },
        { "env", "test/d5", S(ENV_D5) },
        { "env", "test/d6", S(ENV_D6) },
        { "env", "test/d7", S(ENV_D7) },
        { "env", "test/d8", S(ENV_D8) },
        { "env", "test/big", put(&g_snap, env_big, strlen(env_big)), (unsigned)strlen(env_big) },
        { "table", "flicker_keyed", S(T_KEYED) },
        { "table", "blink", S(T_BLINK) },
        { "table", "snapper", S(T_SNAP) },
        { "table", "clamped", S(T_CLAMP) },
        { "table", "splined", S(T_SPLINE) },
        { "table", "broken", S(T_BROKEN) },
        { "material", "lights/test_flicker", S(L_FLICKER) },
        { "material", "lights_blended/test_blend", S(L_BLEND) },
        { "material", "lights/test_red", S(L_RED) },
        { "material", "lights/test_parm", S(L_PARM) },
        { "material", "lights/test_steady", S(L_STEADY) },
        { "material", "lights/test_sound", S(L_SOUND) },
        { "material", "lights/test_math", S(L_MATH) },
        { "material", "lights/test_many_tables", S(L_MANY_TABLES) },
        { "material", "lights/test_unknown", S(L_UNKNOWN) },
        { "material", "lights/test_cube_mat", S(L_CUBE) },
        { "lightatlas", "lights/test_cookie", put(&g_snap, bim, bl), (unsigned)bl },
        { "lightatlas", "lights/test_atlasonly", put(&g_snap, bim2, bl2), (unsigned)bl2 },
        { "lightatlas", "lights/test_cube", put(&g_snap, cube, cbl), (unsigned)cbl },
        { "lightatlas", "lights/test_16k", put(&g_snap, bim16k, big16l), (unsigned)big16l }
    };
    const row_t camp[] = {
        { "env", "default", C(ENV_CAMP_DEFAULT) },
        { "env", "campaign/only", C(ENV_CAMP) }
    };
#undef S
#undef C
    CHECK(write_file(L"snap_gameresources.resources", g_snap.b, g_snap.n));
    CHECK(write_file(L"snap_gameresources.index", g_idx, build_index(snap, (int)(sizeof snap / sizeof snap[0]))));
    CHECK(write_file(L"gameresources.resources", g_camp.b, g_camp.n));
    CHECK(write_file(L"gameresources.index", g_idx, build_index(camp, (int)(sizeof camp / sizeof camp[0]))));
}

/* ---- slot helpers ---- */

static char *inspect(int kind, const char *name, const char *action, const char *args, int *ok)
{
    sh_assets_call call;
    memset(&call, 0, sizeof call);
    call.op = SH_ASSETS_INSPECT; call.kind = kind; call.name = name; call.stage = "env"; call.action = action;
    call.args = args;
    *ok = sh_assets_slot(NULL, &call);
    return call.out;
}

static int has(const char *s, const char *part) { return s && strstr(s, part) != NULL; }

/* The first number after `key` in s (for sample arrays: index i of the array). */
static double num_at(const char *s, const char *key, int index)
{
    const char *p = s ? strstr(s, key) : NULL;
    if (!p) return NAN;
    p += strlen(key);
    while (*p == ' ' || *p == ':' || *p == '[') p++;
    for (int i = 0; i < index; i++) {
        p = strchr(p, ',');
        if (!p) return NAN;
        p++;
    }
    return strtod(p, NULL);
}

static int close_to(double a, double b) { return fabs(a - b) < 1e-3; }

#define SNAP(k) ((k) | SH_ASSET_FLAG_SNAPMAP)
#define CAMP(k) ((k) | SH_ASSET_FLAG_CAMPAIGN)

static void check_env(void)
{
    int ok = 0;
    char *o = inspect(SNAP(SH_ASSET_ENV), "test/hazy", "env_info", "{}", &ok);
    CHECK(ok);
    CHECK(has(o, "\"name\":\"test/hazy\"") && has(o, "\"source\":\"snapmap\""));
    CHECK(has(o, "\"inherits\":[\"default\"]") && has(o, "\"chain\":[\"test/hazy\",\"default\"]"));
    CHECK(has(o, "\"missingParent\":false"));
    /* Own parms only in "own"; the parent's fill "effective". */
    CHECK(has(o, "\"own\":{\"fogColor\":[0.75,0.75,0.75],\"fogScale\":0.00025,\"bloomDustMap\":\"textures/system/lens_dirt.tga$bc7\"}"));
    CHECK(has(o, "\"effective\":{\"fogColor\":[0.75,0.75,0.75],\"fogStart\":0,\"fogEnd\":32000,\"fogDensity\":0.02"));
    CHECK(has(o, "\"images\":[{\"key\":\"bloomDustMap\",\"name\":\"textures/system/lens_dirt.tga$bc7\",\"listed\":false}]"));
    /* The editor's default environment, resolved the same way. */
    CHECK(has(o, "\"baseline\":{\"name\":\"snapmap/base\",\"source\":\"snapmap\",\"effective\":{\"fogColor\":[0.04,0.04,0.06],\"fogStart\":32000,\"fogEnd\":32000"));
    sh_iface_text_free(o);

    o = inspect(SNAP(SH_ASSET_ENV), "test/hazy", "env_info", "{\"baseline\":false}", &ok);
    CHECK(ok && has(o, "\"baseline\":null"));
    sh_iface_text_free(o);

    o = inspect(SNAP(SH_ASSET_ENV), "test/eq", "env_info", "{}", &ok);
    CHECK(ok && has(o, "\"allowOverride\":false") && has(o, "\"own\":{\"vignetteScale\":1}") && has(o, "\"chain\":[\"test/eq\"]"));
    sh_iface_text_free(o);

    o = inspect(SNAP(SH_ASSET_ENV), "test/cycle", "env_info", "{}", &ok);
    CHECK(ok && has(o, "\"chain\":[\"test/cycle\"]") && has(o, "\"missingParent\":false"));
    sh_iface_text_free(o);

    o = inspect(SNAP(SH_ASSET_ENV), "test/orphan", "env_info", "{}", &ok);
    CHECK(ok && has(o, "\"missingParent\":true") && has(o, "\"effective\":{\"filmGrain\":0.2}"));
    sh_iface_text_free(o);

    o = inspect(SNAP(SH_ASSET_ENV), "test/empty", "env_info", "{}", &ok);
    CHECK(!ok && has(o, "no settings"));
    sh_iface_text_free(o);

    /* A Campaign-only env inherits the Campaign copy of its parent. */
    o = inspect(CAMP(SH_ASSET_ENV), "campaign/only", "env_info", "{}", &ok);
    CHECK(ok && has(o, "\"source\":\"campaign\"") && has(o, "\"effective\":{\"fogColor\":[1,0,0],\"filmGrain\":0.3}"));
    CHECK(has(o, "\"baseline\":{\"name\":\"snapmap/base\""));
    sh_iface_text_free(o);

    o = inspect(SNAP(SH_ASSET_TABLE), "blink", "env_info", "{}", &ok);
    CHECK(!ok && has(o, "not an environment"));
    sh_iface_text_free(o);
    o = inspect(SNAP(SH_ASSET_ENV), "test/none", "env_info", "{}", &ok);
    CHECK(!ok && has(o, "not in the game's files"));
    sh_iface_text_free(o);

    /* Multi-block env: fog, sky, postProcess (nested), lighting all parsed and reported alongside renderParms. */
    o = inspect(SNAP(SH_ASSET_ENV), "test/blocks", "env_info", "{\"baseline\":false}", &ok);
    CHECK(ok && has(o, "\"blocks\":{") && has(o, "\"fog\":{\"heightScale\":0.05}"));
    CHECK(has(o, "\"sky\":{\"skyMap\":\"textures/sky/hell\",\"intensity\":2.5}"));
    CHECK(has(o, "\"postProcess\":{\"bloom/threshold\":0.8}") && has(o, "\"lighting\":{\"ambientScale\":0.75}"));
    CHECK(has(o, "\"key\":\"skyMap\",\"name\":\"textures/sky/hell\""));
    sh_iface_text_free(o);

    /* Deep inherit chain (9 levels, past the old 6-level cap). */
    o = inspect(SNAP(SH_ASSET_ENV), "test/d8", "env_info", "{\"baseline\":false}", &ok);
    CHECK(ok && has(o, "\"chain\":[\"test/d8\",\"test/d7\",\"test/d6\",\"test/d5\",\"test/d4\",\"test/d3\",\"test/d2\",\"test/d1\",\"test/d0\"]"));
    CHECK(has(o, "\"fogStart\":10") && has(o, "\"fogEnd\":20") && has(o, "\"filmGrain\":0.09"));
    sh_iface_text_free(o);

    /* Over 192 renderParms (220 parms): no longer truncated. */
    o = inspect(SNAP(SH_ASSET_ENV), "test/big", "env_info", "{\"baseline\":false}", &ok);
    CHECK(ok && has(o, "\"truncated\":false") && has(o, "\"customParm219\":219"));
    sh_iface_text_free(o);
}

static void check_tables(void)
{
    int ok = 0;
    char *o = inspect(SH_ASSET_ENV, "test/hazy", "table_samples", "{\"table\":\"blink\",\"count\":4}", &ok);
    CHECK(ok && has(o, "\"samples\":[0,0.25,0.5,0.75]") && has(o, "\"points\":[[0,0],[1,1]]"));
    sh_iface_text_free(o);

    o = inspect(SH_ASSET_ENV, "test/hazy", "table_samples", "{\"table\":\"flicker_keyed\",\"count\":4}", &ok);
    CHECK(ok && has(o, "\"min\":0.7,\"max\":1,\"left\":0,\"right\":1"));
    CHECK(close_to(num_at(o, "\"samples\"", 0), 0.7) && close_to(num_at(o, "\"samples\"", 1), 0.85) &&
          close_to(num_at(o, "\"samples\"", 2), 1.0) && close_to(num_at(o, "\"samples\"", 3), 0.85));
    sh_iface_text_free(o);

    /* Snap holds the previous point; values below 0 are renormalised into min/max; x is fitted to the period. */
    o = inspect(SH_ASSET_ENV, "test/hazy", "table_samples", "{\"table\":\"snapper\",\"count\":4}", &ok);
    CHECK(ok && has(o, "\"snap\":true") && close_to(num_at(o, "\"min\"", 0), -0.6666) && close_to(num_at(o, "\"max\"", 0), 0.0));
    CHECK(close_to(num_at(o, "\"samples\"", 1), 0.0) && close_to(num_at(o, "\"samples\"", 2), -0.3333));
    sh_iface_text_free(o);

    /* A clamped list is fitted to (n-1)/n and holds its ends. */
    o = inspect(SH_ASSET_ENV, "test/hazy", "table_samples", "{\"table\":\"clamped\",\"count\":10}", &ok);
    CHECK(ok && has(o, "\"clamp\":true") && close_to(num_at(o, "\"max\"", 0), 2.0));
    CHECK(close_to(num_at(o, "\"samples\"", 5), 1.5) && close_to(num_at(o, "\"samples\"", 9), 2.0));
    sh_iface_text_free(o);

    o = inspect(SH_ASSET_ENV, "test/hazy", "table_samples", "{\"table\":\"splined\",\"count\":4}", &ok);
    CHECK(ok && has(o, "\"spline\":true") && has(o, "\"right\":5") && close_to(num_at(o, "\"samples\"", 2), 1.0));
    sh_iface_text_free(o);

    o = inspect(SH_ASSET_ENV, "test/hazy", "table_samples", "{\"table\":\"broken\"}", &ok);
    CHECK(!ok && has(o, "could not be read as a curve"));
    sh_iface_text_free(o);
    o = inspect(SH_ASSET_ENV, "test/hazy", "table_samples", "{\"table\":\"nothing_here\"}", &ok);
    CHECK(!ok && has(o, "no table named"));
    sh_iface_text_free(o);
    o = inspect(SH_ASSET_ENV, "test/hazy", "table_samples", "{}", &ok);
    CHECK(!ok && has(o, "Choose a table"));
    sh_iface_text_free(o);

    o = inspect(SH_ASSET_ENV, "test/hazy", "table_list", "{\"filter\":\"FLICK\"}", &ok);
    CHECK(ok && has(o, "\"names\":[\"flicker_keyed\"]") && has(o, "\"total\":1"));
    sh_iface_text_free(o);
    o = inspect(SH_ASSET_ENV, "test/hazy", "table_list", "{}", &ok);
    CHECK(ok && has(o, "\"total\":6"));
    sh_iface_text_free(o);
}

static int b64_dec_val(char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    return c == '+' ? 62 : c == '/' ? 63 : -1;
}

static size_t decode_pixels_b64(const char *json, unsigned char *out, size_t cap)
{
    const char *p = json ? strstr(json, "\"pixels\":\"") : NULL;
    size_t n = 0;
    if (!p) return 0;
    p += strlen("\"pixels\":\"");
    while (p[0] && p[1] && p[2] && p[3] && p[0] != '"') {
        int a = b64_dec_val(p[0]), b = b64_dec_val(p[1]);
        int c = p[2] == '=' ? 0 : b64_dec_val(p[2]), d = p[3] == '=' ? 0 : b64_dec_val(p[3]);
        if (a < 0 || b < 0 || c < 0 || d < 0) break;
        if (n < cap) out[n++] = (unsigned char)((a << 2) | (b >> 4));
        if (p[2] != '=' && n < cap) out[n++] = (unsigned char)((b << 4) | (c >> 2));
        if (p[3] != '=' && n < cap) out[n++] = (unsigned char)((c << 6) | d);
        p += 4;
    }
    return n;
}

static void check_lights(void)
{
    int ok = 0;
    char *o = inspect(SNAP(SH_ASSET_LIGHT), "lights/test_flicker", "light_info", "{}", &ok);
    CHECK(ok);
    CHECK(has(o, "\"rowKind\":\"material\"") && has(o, "\"blend\":\"standard\"") && has(o, "\"stageProgram\":\"\""));
    CHECK(has(o, "\"projection\":\"lights/test_cookie\"") && has(o, "\"projectionFlags\":\"borderClamp uncompressed\""));
    CHECK(has(o, "\"falloff\":\"lights/test_falloff\"") && has(o, "\"falloffImage\":null"));
    CHECK(has(o, "\"image\":{\"name\":\"lights/test_cookie\",\"type\":\"lightatlas\",\"source\":\"snapmap\",\"width\":8,\"height\":8,\"mips\":2,\"format\":\"BC4\"}"));
    CHECK(has(o, "\"atlasWidth\":32,\"atlasHeight\":16,\"x\":16,\"y\":0"));
    CHECK(has(o, "\"animation\":{\"table\":\"flicker_keyed\",\"timescale\":0.5}"));
    CHECK(has(o, "\"animatesTransform\":false"));
    /* lightcolor = flicker_keyed[time * 0.5]: one cycle lasts two seconds, starting at min. */
    CHECK(has(o, "\"flicker\":{\"duration\":2,\"rate\":0.5,\"samples\":[0.7,"));
    CHECK(!has(o, "\"r\":[") && has(o, "\"colorExpression\":\"animated\""));
    CHECK(close_to(num_at(o, "\"flicker\":{\"duration\":2,\"rate\":0.5,\"samples\"", 120), 1.0));
    CHECK(has(o, "\"tables\":[{\"name\":\"flicker_keyed\""));
    sh_iface_text_free(o);

    o = inspect(SNAP(SH_ASSET_LIGHT), "lights_blended/test_blend", "light_info", "{}", &ok);
    CHECK(ok && has(o, "\"blend\":\"blended\"") && has(o, "\"stageProgram\":\"coloronly\""));
    CHECK(has(o, "\"image\":null") && has(o, "\"flicker\":{\"duration\":1,\"rate\":1,\"samples\":[0.2,"));
    /* t = 0.5 s: blink = 0.5, so 0.5 * 0.5 + 0.2. */
    CHECK(close_to(num_at(o, "\"samples\"", 120), 0.45));
    CHECK(has(o, "\"tables\":[{\"name\":\"blink\""));
    sh_iface_text_free(o);

    /* One channel animates: the per-channel curves are reported. */
    o = inspect(SNAP(SH_ASSET_LIGHT), "lights/test_red", "light_info", "{}", &ok);
    CHECK(ok && has(o, "\"r\":[0,") && has(o, "\"g\":[1,1,"));
    sh_iface_text_free(o);

    /* parm3 now defaults to neutral 1.0 -> steady evaluation with usesParms flagged. */
    o = inspect(SNAP(SH_ASSET_LIGHT), "lights/test_parm", "light_info", "{}", &ok);
    CHECK(ok && has(o, "\"flicker\":null") && has(o, "\"tables\":[]") && has(o, "\"animatesTransform\":true"));
    CHECK(has(o, "\"colorExpression\":\"steady\"") && has(o, "\"usesParms\":true"));
    sh_iface_text_free(o);
    o = inspect(SNAP(SH_ASSET_LIGHT), "lights/test_steady", "light_info", "{}", &ok);
    CHECK(ok && has(o, "\"flicker\":null,\"colorExpression\":\"steady\""));
    sh_iface_text_free(o);

    /* Sound-driven flicker simulates oscillation instead of failing unreadable. */
    o = inspect(SNAP(SH_ASSET_LIGHT), "lights/test_sound", "light_info", "{}", &ok);
    CHECK(ok && has(o, "\"colorExpression\":\"animated\"") && has(o, "\"soundDriven\":true") && has(o, "\"flicker\":{"));
    sh_iface_text_free(o);

    /* Built-in wave tables (sinTable/cosTable/squareTable/sawtoothTable) + math functions + parm0/parm11. */
    o = inspect(SNAP(SH_ASSET_LIGHT), "lights/test_math", "light_info", "{}", &ok);
    CHECK(ok && has(o, "\"colorExpression\":\"animated\"") && has(o, "\"usesParms\":true") && has(o, "\"r\":["));
    CHECK(close_to(num_at(o, "\"r\"", 0), 0.2) && close_to(num_at(o, "\"g\"", 0), 1.0));
    sh_iface_text_free(o);

    /* 5 archive tables (> old cap of 4) + built-in sinTable all evaluate cleanly. */
    o = inspect(SNAP(SH_ASSET_LIGHT), "lights/test_many_tables", "light_info", "{}", &ok);
    CHECK(ok && has(o, "\"colorExpression\":\"animated\"") && has(o, "\"name\":\"splined\""));
    sh_iface_text_free(o);

    /* Genuinely unknown identifier still reports unreadable. */
    o = inspect(SNAP(SH_ASSET_LIGHT), "lights/test_unknown", "light_info", "{}", &ok);
    CHECK(ok && has(o, "\"flicker\":null,\"colorExpression\":\"unreadable\""));
    sh_iface_text_free(o);

    /* 6-face cubemap horizontal-cross layout + 16384-px mip cap. */
    o = inspect(SNAP(SH_ASSET_LIGHT), "lights/test_cube_mat", "light_info", "{}", &ok);
    CHECK(ok && has(o, "\"faces\":6,\"cubemap\":true"));
    sh_iface_text_free(o);
    o = inspect(SNAP(SH_ASSET_LIGHT), "lights/test_cube_mat", "light_cookie", "{\"max\":128}", &ok);
    CHECK(ok && has(o, "\"cubemap\":true,\"faces\":6,\"layout\":\"horizontal_cross\",\"faceWidth\":4,\"faceHeight\":4"));
    CHECK(has(o, "\"w\":16,\"h\":12,\"channels\":1"));
    {
        unsigned char px[16 * 12];
        size_t got = decode_pixels_b64(o, px, sizeof px);
        /* Verify horizontal-cross placement: +Y (120) top; -X (80), +Z (200), +X (40), -Z (240) mid; -Y (160) bottom. */
        CHECK(got == 16 * 12);
        CHECK(px[0 * 16 + 0] == 0 && px[0 * 16 + 4] == 120 && px[0 * 16 + 8] == 0);
        CHECK(px[4 * 16 + 0] == 80 && px[4 * 16 + 4] == 200 && px[4 * 16 + 8] == 40 && px[4 * 16 + 12] == 240);
        CHECK(px[8 * 16 + 0] == 0 && px[8 * 16 + 4] == 160 && px[8 * 16 + 12] == 0);
    }
    sh_iface_text_free(o);
    o = inspect(SH_ASSET_LIGHT, "lights/test_16k", "light_info", "{}", &ok);
    CHECK(ok && has(o, "\"width\":16384,\"height\":4,\"mips\":2,\"format\":\"BC4\""));
    sh_iface_text_free(o);
    o = inspect(SH_ASSET_LIGHT, "lights/test_16k", "light_cookie", "{\"max\":16}", &ok);
    CHECK(ok && has(o, "\"width\":16384,\"height\":4,\"w\":4,\"h\":4,\"channels\":1"));
    sh_iface_text_free(o);

    /* An atlas-only light (listed under Lights through its qualifier kind). */
    o = inspect(SH_ASSET_LIGHT, "lights/test_atlasonly", "light_info", "{}", &ok);
    CHECK(ok && has(o, "\"rowKind\":\"lightatlas\"") && has(o, "\"projection\":\"lights/test_atlasonly\""));
    CHECK(has(o, "\"width\":4,\"height\":4,\"mips\":1,\"format\":\"BC4\""));
    sh_iface_text_free(o);

    o = inspect(SNAP(SH_ASSET_ENV), "test/hazy", "light_info", "{}", &ok);
    CHECK(!ok && has(o, "not a light"));
    sh_iface_text_free(o);

    /* Cookies: the largest mip within max, grey bytes as base64. */
    o = inspect(SNAP(SH_ASSET_LIGHT), "lights/test_flicker", "light_cookie", "{}", &ok);
    CHECK(ok && has(o, "\"name\":\"lights/test_cookie\"") && has(o, "\"format\":\"BC4\""));
    CHECK(has(o, "\"w\":8,\"h\":8,\"channels\":1,\"pixels\":\"////////"));
    sh_iface_text_free(o);
    o = inspect(SNAP(SH_ASSET_LIGHT), "lights/test_flicker", "light_cookie", "{\"max\":16,\"image\":\"lights/test_cookie\"}", &ok);
    CHECK(ok && has(o, "\"w\":8,\"h\":8"));
    sh_iface_text_free(o);
    o = inspect(SNAP(SH_ASSET_LIGHT), "lights/test_flicker", "light_cookie", "{\"max\":16,\"image\":\"lights/test_atlasonly\"}", &ok);
    CHECK(ok && has(o, "\"w\":4,\"h\":4,\"channels\":1,\"pixels\":\"QEBA"));
    sh_iface_text_free(o);
    o = inspect(SH_ASSET_LIGHT, "lights/test_atlasonly", "light_cookie", "{}", &ok);
    CHECK(ok && has(o, "\"name\":\"lights/test_atlasonly\""));
    sh_iface_text_free(o);
    o = inspect(SNAP(SH_ASSET_LIGHT), "lights/test_flicker", "light_cookie", "{\"image\":\"lights/nope\"}", &ok);
    CHECK(!ok && has(o, "is not in the game's files"));
    sh_iface_text_free(o);
    o = inspect(SNAP(SH_ASSET_LIGHT), "lights_blended/test_blend", "light_cookie", "{}", &ok);
    CHECK(!ok && has(o, "is not in the game's files"));
    sh_iface_text_free(o);
}

static void check_stage_listing(void)
{
    sh_assets_call call;
    memset(&call, 0, sizeof call);
    call.op = SH_ASSETS_STAGES;
    CHECK(sh_assets_slot(NULL, &call));
    CHECK(has(call.out, "{\"id\":\"env\",\"actions\":[\"env_info\",\"light_info\",\"light_cookie\",\"table_samples\",\"table_list\"]}"));
    sh_iface_text_free(call.out);
    int ok = 0;
    char *o = inspect(SH_ASSET_ENV, "test/hazy", "nope", "{}", &ok);
    CHECK(!ok && has(o, "no action named"));
    sh_iface_text_free(o);
}

/* ---- the installed archives ---- */

static int count_lines(const char *s) { int n = 0; for (; s && *s; s++) n += *s == '\n'; return n; }

typedef int (*row_fn)(int kind, const char *name, void *ctx);

static int each_name(int kind, row_fn fn, void *ctx)
{
    char *list = sh_imgpreview_list(kind);
    int n = 0;
    for (const char *p = list; p && *p; ) {
        const char *e = strchr(p, '\n');
        size_t l = e ? (size_t)(e - p) : strlen(p);
        char name[512];
        if (l && l < sizeof name) {
            memcpy(name, p, l); name[l] = 0;
            n += fn(kind, name, ctx);
        }
        p = e ? e + 1 : p + l;
    }
    sh_iface_text_free(list);
    return n;
}

typedef struct {
    int ok, bad, blended, atlas, flicker, tables, inherits, steady, unreadable, empty, truncated, extra_blocks;
    double worst_ms;
    char worst[256];
} sweep_t;

static int sweep_env(int kind, const char *name, void *ctx)
{
    sweep_t *s = (sweep_t *)ctx;
    int ok = 0;
    ULONGLONG t0 = GetTickCount64();
    char *o = inspect(kind, name, "env_info", "{}", &ok);
    double ms = (double)(GetTickCount64() - t0);
    if (ms > s->worst_ms) { s->worst_ms = ms; strncpy_s(s->worst, sizeof s->worst, name, _TRUNCATE); }
    if (ok && has(o, "\"effective\":{\"") && has(o, "\"blocks\":{") && has(o, "\"baseline\":{\"name\":\"snapmap/base\"") && !has(o, "\"missingParent\":true")) s->ok++;
    else { s->bad++; if (s->bad < 6) fprintf(stderr, "env_info failed: %s: %.200s\n", name, o ? o : "(null)"); }
    if (has(o, "\"chain\":[\"") && !has(o, "\"inherits\":[]")) s->inherits++;
    if (has(o, "\"truncated\":true")) s->truncated++;
    {
        const char *bp = o ? strstr(o, "\"blocks\":{\"renderParms\":{") : NULL;
        if (bp) {
            const char *end = strstr(bp, "},\"");
            if (end && strncmp(end, "},\"images\"", 10) != 0) s->extra_blocks++;
        }
    }
    sh_iface_text_free(o);
    return 1;
}

static int sweep_light(int kind, const char *name, void *ctx)
{
    sweep_t *s = (sweep_t *)ctx;
    int ok = 0;
    ULONGLONG t0 = GetTickCount64();
    char *o = inspect(kind, name, "light_info", "{}", &ok);
    double ms = (double)(GetTickCount64() - t0);
    if (ms > s->worst_ms) { s->worst_ms = ms; strncpy_s(s->worst, sizeof s->worst, name, _TRUNCATE); }
    if (ok) s->ok++;
    else { s->bad++; if (s->bad < 6) fprintf(stderr, "light_info failed: %s: %.200s\n", name, o ? o : "(null)"); }
    s->blended += has(o, "\"blend\":\"blended\"");
    s->atlas += has(o, "\"rowKind\":\"lightatlas\"");
    s->flicker += has(o, "\"flicker\":{");
    s->tables += !has(o, "\"tables\":[]");
    s->steady += has(o, "\"colorExpression\":\"steady\"");
    if (has(o, "\"colorExpression\":\"unreadable\"")) {
        s->unreadable++;
        fprintf(stderr, "light colour not evaluated: %s\n", name);
    }
    sh_iface_text_free(o);
    return 1;
}

static int sweep_table(int kind, const char *name, void *ctx)
{
    sweep_t *s = (sweep_t *)ctx;
    char args[600];
    int ok = 0;
    (void)kind;
    _snprintf_s(args, sizeof args, _TRUNCATE, "{\"table\":\"%s\",\"count\":64}", name);
    char *o = inspect(SH_ASSET_ENV, "default", "table_samples", args, &ok);
    if (ok) s->ok++;
    s->empty += has(o, "\"empty\":true");
    if (!ok) { s->bad++; if (s->bad < 6) fprintf(stderr, "table_samples failed: %s: %s\n", name, o ? o : "(null)"); }
    sh_iface_text_free(o);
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

    /* Every env: 75 SnapMap and 150 Campaign-only, each resolved through its parents with the baseline. */
    char *snapEnv = sh_imgpreview_list(SNAP(SH_ASSET_ENV)), *campEnv = sh_imgpreview_list(CAMP(SH_ASSET_ENV));
    int snapN = count_lines(snapEnv), campN = count_lines(campEnv);
    sh_iface_text_free(snapEnv); sh_iface_text_free(campEnv);
    printf("installed env: %d SnapMap, %d Campaign-only\n", snapN, campN);
    CHECK(snapN == 75 && campN == 150);
    sweep_t env = {0};
    each_name(SNAP(SH_ASSET_ENV), sweep_env, &env);
    each_name(CAMP(SH_ASSET_ENV), sweep_env, &env);
    printf("installed env_info: %d ok, %d failed, %d inherit, %d truncated, %d with extra blocks, slowest %.0f ms (%s)\n",
           env.ok, env.bad, env.inherits, env.truncated, env.extra_blocks, env.worst_ms, env.worst);
    CHECK(env.ok == 225 && env.bad == 0 && env.truncated == 0 && env.inherits > 100);

    int ok = 0;
    char *o = inspect(SNAP(SH_ASSET_ENV), "snapmap/snap_noir", "env_info", "{}", &ok);
    CHECK(ok && has(o, "\"colorCorrectionMasterGain\":1.5") && has(o, "\"HDRSaturation\":0") &&
          has(o, "\"bloomDustMap\":\"textures/system/lens_dirt.tga$bc7\""));
    sh_iface_text_free(o);
    o = inspect(SNAP(SH_ASSET_ENV), "snapmap/hazy_02", "env_info", "{}", &ok);
    CHECK(ok && has(o, "\"chain\":[\"snapmap/hazy_02\",\"default\"]") && has(o, "\"fogScale\":0.00025") &&
          has(o, "\"fogEnd\":32000") && has(o, "\"own\":{\"envBlendTime\":1.2,\"fogColor\":[0.75,0.75,0.75],\"fogScale\":0.00025}"));
    CHECK(has(o, "\"baseline\":{\"name\":\"snapmap/base\",\"source\":\"snapmap\",\"effective\":{") &&
          has(o, "\"maxViewDistance\":60000"));
    sh_iface_text_free(o);
    o = inspect(CAMP(SH_ASSET_ENV), "mp/modes/ball_vision", "env_info", "{}", &ok);
    if (ok) CHECK(has(o, "\"allowOverride\":false"));
    sh_iface_text_free(o);

    /* Every light row, both containers: materials under lights/ and lights_blended/, and atlas-only images. */
    sweep_t li = {0};
    each_name(SNAP(SH_ASSET_LIGHT), sweep_light, &li);
    each_name(CAMP(SH_ASSET_LIGHT), sweep_light, &li);
    printf("installed light_info: %d ok, %d failed, %d blended, %d atlas-only, %d with flicker, %d steady, %d not "
           "evaluated, %d with tables, slowest %.0f ms (%s)\n", li.ok, li.bad, li.blended, li.atlas, li.flicker, li.steady,
           li.unreadable, li.tables, li.worst_ms, li.worst);
    /* 204 listed light rows (lights/, lights_blended/ and 47 atlas-only images); every colour expression evaluates. */
    CHECK(li.bad == 0 && li.ok == 204 && li.blended >= 10 && li.atlas >= 40 && li.flicker >= 80 && li.unreadable == 0);

    o = inspect(SNAP(SH_ASSET_LIGHT), "lights/biground1_flicker", "light_info", "{}", &ok);
    CHECK(ok && has(o, "\"projection\":\"lights/biground1\"") && has(o, "\"falloff\":\"lights/gausLight\""));
    CHECK(has(o, "\"width\":128,\"height\":128,\"mips\":6,\"format\":\"BC4\""));
    CHECK(has(o, "\"atlasWidth\":4096,\"atlasHeight\":2048,\"x\":1664,\"y\":0"));
    CHECK(has(o, "\"falloffImage\":{\"name\":\"lights/gauslight\"") && has(o, "\"colorExpression\":\"animated\""));
    CHECK(has(o, "\"animation\":{\"table\":\"flaretable_01_light\",\"timescale\":0.37}"));
    /* flaretable_01_light: min 0.7 max 1, first point 0.704268 -> 0.7 + 0.3 * 0.704268. */
    CHECK(has(o, "\"tables\":[{\"name\":\"flaretable_01_light\"") && close_to(num_at(o, "\"flicker\":{\"duration\"", 0), 1.0 / 0.37));
    CHECK(close_to(num_at(o, "\"rate\":0.37,\"samples\"", 0), 0.7 + 0.3 * 0.704268));
    sh_iface_text_free(o);
    o = inspect(SNAP(SH_ASSET_LIGHT), "lights/biground1_flicker", "light_cookie", "{}", &ok);
    CHECK(ok && has(o, "\"w\":128,\"h\":128,\"channels\":1"));
    sh_iface_text_free(o);

    /* Every table decl parses as a curve. */
    sweep_t tb = {0};
    each_name(SH_ASSET_TABLE, sweep_table, &tb);
    printf("installed table_samples: %d ok (%d empty), %d failed\n", tb.ok, tb.empty, tb.bad);
    CHECK(tb.ok > 800 && tb.bad == 0 && tb.empty == 2);
    o = inspect(SH_ASSET_ENV, "default", "table_samples", "{\"table\":\"fir_brightness\",\"count\":4}", &ok);
    CHECK(ok && has(o, "\"empty\":true") && has(o, "\"samples\":[0,0,0,0]"));
    sh_iface_text_free(o);
    sh_imgpreview_shutdown();
}

int main(int argc, char **argv)
{
    wchar_t tmp[MAX_PATH], p[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    _snwprintf_s(g_root, MAX_PATH, _TRUNCATE, L"%lsabenv-%lu", tmp, GetCurrentProcessId());
    CreateDirectoryW(g_root, NULL);
    _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls\\base", g_root);
    CreateDirectoryW(p, NULL);

    write_fixtures();
    check_env();
    check_tables();
    check_lights();
    check_stage_listing();
    sh_imgpreview_shutdown();

    remove_file(L"snap_gameresources.resources"); remove_file(L"snap_gameresources.index");
    remove_file(L"gameresources.resources");      remove_file(L"gameresources.index");
    RemoveDirectoryW(p);
    RemoveDirectoryW(g_root);

    for (int i = 1; i < argc; ++i)
        if (strncmp(argv[i], "doom=", 5) == 0) check_installed(argv[i] + 5);
        else if (strcmp(argv[i], "nodoom") == 0) printf("installed archives: skipped (no -Doom)\n");

    if (failures) {
        fprintf(stderr, "asset_stage_env_test: %d failure(s)\n", failures);
        return 1;
    }
    puts("asset_stage_env_test: OK");
    return 0;
}
