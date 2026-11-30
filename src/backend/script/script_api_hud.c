/* script_api_hud.c -- Renderer-agnostic 2D HUD overlay API (on.hud_paint).
 * Double-buffered command queue filled on the game thread and drained inside
 * idDebugHUDLocal::Render on Vulkan and OpenGL identically.
 * Pure half builds standalone under SH_SCRIPT_PURE. */
#include <windows.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "script_api_hud.h"
#include "script_api_common.h"

#ifndef SH_SCRIPT_PURE
#include "../backend_log.h"
#include "../engine_globals.h"
#include "../nav_preview.h"
#endif

#define SH_DRAW3D_MAX 2048

typedef struct sh_draw3d_line {
    float a[3];
    float b[3];
    float rgba[4];
    int   depth_test;
} sh_draw3d_line;

static sh_hud_op      g_stage[SH_HUD_OP_MAX];
static int            g_nstage;
static sh_hud_op      g_front[SH_HUD_OP_MAX];
static int            g_nfront;
static sh_draw3d_line g_d3d_stage[SH_DRAW3D_MAX];
static int            g_nd3d_stage;
static int            g_d3d_had_lines;
static SRWLOCK        g_hud_lock = SRWLOCK_INIT;
static float          g_screen_w = 1920.0f;
static float          g_screen_h = 1080.0f;
static int            g_hud_registered;
#ifndef SH_SCRIPT_PURE
static void         **g_render_world_slot;
#endif

void sh_script_hud_set_screen_size(float w, float h)
{
    if (w > 1.0f && h > 1.0f) { g_screen_w = w; g_screen_h = h; }
}

void sh_script_hud_reset(void)
{
    g_nstage = 0;
    g_nd3d_stage = 0;
    AcquireSRWLockExclusive(&g_hud_lock);
    g_nfront = 0;
    ReleaseSRWLockExclusive(&g_hud_lock);
#ifndef SH_SCRIPT_PURE
    if (g_d3d_had_lines) {
        sh_nav_preview_clear();
        g_d3d_had_lines = 0;
    }
#else
    g_d3d_had_lines = 0;
#endif
}

int sh_script_draw3d_line_count(void) { return g_nd3d_stage; }

int sh_script_hud_op_count(void)
{
    int n;
    AcquireSRWLockShared(&g_hud_lock);
    n = g_nfront;
    ReleaseSRWLockShared(&g_hud_lock);
    return n;
}

int sh_script_hud_copy_ops(sh_hud_op *out, int cap)
{
    int n;
    if (!out || cap <= 0) return 0;
    AcquireSRWLockShared(&g_hud_lock);
    n = g_nfront < cap ? g_nfront : cap;
    if (n > 0) memcpy(out, g_front, (size_t)n * sizeof(sh_hud_op));
    ReleaseSRWLockShared(&g_hud_lock);
    return n;
}

static void parse_rgba(lua_State *L, int idx, float out[4])
{
    int i;
    out[0] = out[1] = out[2] = out[3] = 1.0f;
    if (lua_type(L, idx) != LUA_TTABLE) return;
    for (i = 0; i < 4; i++) {
        lua_rawgeti(L, idx, i + 1);
        if (lua_type(L, -1) == LUA_TNUMBER) {
            double v = lua_tonumber(L, -1);
            if (v == v) {
                if (v < 0.0) v = 0.0;
                if (v > 1.0) v = 1.0;
                out[i] = (float)v;
            }
        }
        lua_pop(L, 1);
    }
}

static void push_rect_op(float x, float y, float w, float h, const float rgba[4])
{
    sh_hud_op *op;
    if (g_nstage >= SH_HUD_OP_MAX || w <= 0.0f || h <= 0.0f) return;
    op = &g_stage[g_nstage++];
    memset(op, 0, sizeof *op);
    op->kind = SH_HUD_OP_RECT;
    op->x = x; op->y = y; op->w = w; op->h = h;
    op->s2 = 1.0f; op->t2 = 1.0f;
    memcpy(op->rgba, rgba, sizeof op->rgba);
}

static int l_hud_rect(lua_State *L)
{
    float x = (float)luaL_checknumber(L, 1);
    float y = (float)luaL_checknumber(L, 2);
    float w = (float)luaL_checknumber(L, 3);
    float h = (float)luaL_checknumber(L, 4);
    float c[4];
    parse_rgba(L, 5, c);
    push_rect_op(x, y, w, h, c);
    return 0;
}

static int l_hud_outline(lua_State *L)
{
    float x = (float)luaL_checknumber(L, 1);
    float y = (float)luaL_checknumber(L, 2);
    float w = (float)luaL_checknumber(L, 3);
    float h = (float)luaL_checknumber(L, 4);
    float t = (float)luaL_optnumber(L, 5, 2.0);
    float c[4];
    if (t < 1.0f) t = 1.0f;
    parse_rgba(L, 6, c);
    push_rect_op(x, y, w, t, c);
    push_rect_op(x, y + h - t, w, t, c);
    push_rect_op(x, y + t, t, h - 2.0f * t, c);
    push_rect_op(x + w - t, y + t, t, h - 2.0f * t, c);
    return 0;
}

static int l_hud_bar(lua_State *L)
{
    float x = (float)luaL_checknumber(L, 1);
    float y = (float)luaL_checknumber(L, 2);
    float w = (float)luaL_checknumber(L, 3);
    float h = (float)luaL_checknumber(L, 4);
    float frac = (float)luaL_checknumber(L, 5);
    float fg[4], bg[4];
    if (frac < 0.0f) frac = 0.0f;
    if (frac > 1.0f) frac = 1.0f;
    parse_rgba(L, 6, fg);
    if (lua_type(L, 7) == LUA_TTABLE) parse_rgba(L, 7, bg);
    else { bg[0] = 0.0f; bg[1] = 0.0f; bg[2] = 0.0f; bg[3] = 0.55f; }
    push_rect_op(x, y, w, h, bg);
    if (frac > 0.0f) push_rect_op(x, y, w * frac, h, fg);
    return 0;
}

static int l_hud_image(lua_State *L)
{
    float x = (float)luaL_checknumber(L, 1);
    float y = (float)luaL_checknumber(L, 2);
    float w = (float)luaL_checknumber(L, 3);
    float h = (float)luaL_checknumber(L, 4);
    const char *mat = luaL_checkstring(L, 5);
    float c[4];
    sh_hud_op *op;
    if (g_nstage >= SH_HUD_OP_MAX || w <= 0.0f || h <= 0.0f || !mat || !mat[0]) return 0;
    parse_rgba(L, 6, c);
    op = &g_stage[g_nstage++];
    memset(op, 0, sizeof *op);
    op->kind = SH_HUD_OP_IMAGE;
    op->x = x; op->y = y; op->w = w; op->h = h;
    op->s1 = 0.0f; op->t1 = 0.0f; op->s2 = 1.0f; op->t2 = 1.0f;
    if (lua_type(L, 7) == LUA_TTABLE) {
        lua_rawgeti(L, 7, 1); if (lua_isnumber(L, -1)) op->s1 = (float)lua_tonumber(L, -1); lua_pop(L, 1);
        lua_rawgeti(L, 7, 2); if (lua_isnumber(L, -1)) op->t1 = (float)lua_tonumber(L, -1); lua_pop(L, 1);
        lua_rawgeti(L, 7, 3); if (lua_isnumber(L, -1)) op->s2 = (float)lua_tonumber(L, -1); lua_pop(L, 1);
        lua_rawgeti(L, 7, 4); if (lua_isnumber(L, -1)) op->t2 = (float)lua_tonumber(L, -1); lua_pop(L, 1);
    }
    memcpy(op->rgba, c, sizeof op->rgba);
    strncpy_s(op->text, sizeof op->text, mat, _TRUNCATE);
    return 0;
}

static int l_hud_text(lua_State *L)
{
    float x = (float)luaL_checknumber(L, 1);
    float y = (float)luaL_checknumber(L, 2);
    const char *s = luaL_checkstring(L, 3);
    float c[4];
    float scale = (float)luaL_optnumber(L, 5, 1.0);
    sh_hud_op *op;
    if (g_nstage >= SH_HUD_OP_MAX || !s || !s[0]) return 0;
    if (scale < 0.25f) scale = 0.25f;
    if (scale > 8.0f) scale = 8.0f;
    parse_rgba(L, 4, c);
    op = &g_stage[g_nstage++];
    memset(op, 0, sizeof *op);
    op->kind = SH_HUD_OP_TEXT;
    op->x = x; op->y = y;
    op->scale = scale;
    memcpy(op->rgba, c, sizeof op->rgba);
    strncpy_s(op->text, sizeof op->text, s, _TRUNCATE);
    return 0;
}

static int push_hud_ctx(lua_State *L, void *ctx)
{
    (void)ctx;
    lua_newtable(L);
    lua_pushnumber(L, g_screen_w); lua_setfield(L, -2, "width");
    lua_pushnumber(L, g_screen_h); lua_setfield(L, -2, "height");
    lua_pushcfunction(L, l_hud_rect);    lua_setfield(L, -2, "rect");
    lua_pushcfunction(L, l_hud_outline); lua_setfield(L, -2, "outline");
    lua_pushcfunction(L, l_hud_bar);     lua_setfield(L, -2, "bar");
    lua_pushcfunction(L, l_hud_image);   lua_setfield(L, -2, "image");
    lua_pushcfunction(L, l_hud_text);    lua_setfield(L, -2, "text");
    return 1;
}

static void push_d3d_line(const float a[3], const float b[3], const float rgba[4], int depth_test)
{
    sh_draw3d_line *l;
    if (g_nd3d_stage >= SH_DRAW3D_MAX) return;
    l = &g_d3d_stage[g_nd3d_stage++];
    memcpy(l->a, a, sizeof l->a);
    memcpy(l->b, b, sizeof l->b);
    memcpy(l->rgba, rgba, sizeof l->rgba);
    l->depth_test = depth_test;
}

static int l_draw3d_line(lua_State *L)
{
    float a[3], b[3], c[4];
    int depth;
    sh_script_api_check_vec(L, 1, "draw3d.line", "from", a);
    sh_script_api_check_vec(L, 2, "draw3d.line", "to", b);
    parse_rgba(L, 3, c);
    depth = lua_isnoneornil(L, 4) ? 1 : lua_toboolean(L, 4);
    push_d3d_line(a, b, c, depth);
    return 0;
}

static int l_draw3d_box(lua_State *L)
{
    float center[3], half[3], c[4];
    float v[8][3];
    static const int edges[12][2] = {
        {0,1},{1,3},{3,2},{2,0}, {4,5},{5,7},{7,6},{6,4}, {0,4},{1,5},{2,6},{3,7}
    };
    int i, depth;
    sh_script_api_check_vec(L, 1, "draw3d.box", "center", center);
    sh_script_api_check_vec(L, 2, "draw3d.box", "half_extents", half);
    parse_rgba(L, 3, c);
    depth = lua_isnoneornil(L, 4) ? 1 : lua_toboolean(L, 4);
    for (i = 0; i < 8; i++) {
        v[i][0] = center[0] + ((i & 1) ? half[0] : -half[0]);
        v[i][1] = center[1] + ((i & 2) ? half[1] : -half[1]);
        v[i][2] = center[2] + ((i & 4) ? half[2] : -half[2]);
    }
    for (i = 0; i < 12; i++) push_d3d_line(v[edges[i][0]], v[edges[i][1]], c, depth);
    return 0;
}

static int l_draw3d_sphere(lua_State *L)
{
    float center[3], c[4];
    float r = (float)luaL_checknumber(L, 2);
    int segs = (int)luaL_optinteger(L, 4, 16);
    int i, depth;
    const double two_pi = 6.28318530717958647692;
    sh_script_api_check_vec(L, 1, "draw3d.sphere", "center", center);
    parse_rgba(L, 3, c);
    depth = lua_isnoneornil(L, 5) ? 1 : lua_toboolean(L, 5);
    if (r <= 0.0f) return 0;
    if (segs < 6) segs = 6;
    if (segs > 48) segs = 48;
    for (i = 0; i < segs; i++) {
        double a0 = two_pi * (double)i / (double)segs;
        double a1 = two_pi * (double)(i + 1) / (double)segs;
        float c0 = (float)cos(a0) * r, s0 = (float)sin(a0) * r;
        float c1 = (float)cos(a1) * r, s1 = (float)sin(a1) * r;
        float p0[3], p1[3];
        /* XY ring */
        p0[0] = center[0] + c0; p0[1] = center[1] + s0; p0[2] = center[2];
        p1[0] = center[0] + c1; p1[1] = center[1] + s1; p1[2] = center[2];
        push_d3d_line(p0, p1, c, depth);
        /* XZ ring */
        p0[0] = center[0] + c0; p0[1] = center[1]; p0[2] = center[2] + s0;
        p1[0] = center[0] + c1; p1[1] = center[1]; p1[2] = center[2] + s1;
        push_d3d_line(p0, p1, c, depth);
        /* YZ ring */
        p0[0] = center[0]; p0[1] = center[1] + c0; p0[2] = center[2] + s0;
        p1[0] = center[0]; p1[1] = center[1] + c1; p1[2] = center[2] + s1;
        push_d3d_line(p0, p1, c, depth);
    }
    return 0;
}

static int l_draw3d_arrow(lua_State *L)
{
    float a[3], b[3], c[4], dir[3], side[3], up[3], head[3], len;
    int depth;
    sh_script_api_check_vec(L, 1, "draw3d.arrow", "from", a);
    sh_script_api_check_vec(L, 2, "draw3d.arrow", "to", b);
    parse_rgba(L, 3, c);
    depth = lua_isnoneornil(L, 4) ? 1 : lua_toboolean(L, 4);
    push_d3d_line(a, b, c, depth);
    dir[0] = b[0] - a[0]; dir[1] = b[1] - a[1]; dir[2] = b[2] - a[2];
    len = sqrtf(dir[0]*dir[0] + dir[1]*dir[1] + dir[2]*dir[2]);
    if (len > 1e-4f) {
        float h = len * 0.2f;
        if (h > 0.35f) h = 0.35f;
        dir[0] /= len; dir[1] /= len; dir[2] /= len;
        up[0] = 0.0f; up[1] = 0.0f; up[2] = (fabsf(dir[2]) < 0.9f) ? 1.0f : 0.0f;
        if (up[2] == 0.0f) up[0] = 1.0f;
        side[0] = dir[1]*up[2] - dir[2]*up[1];
        side[1] = dir[2]*up[0] - dir[0]*up[2];
        side[2] = dir[0]*up[1] - dir[1]*up[0];
        head[0] = b[0] - dir[0]*h + side[0]*h*0.5f;
        head[1] = b[1] - dir[1]*h + side[1]*h*0.5f;
        head[2] = b[2] - dir[2]*h + side[2]*h*0.5f;
        push_d3d_line(b, head, c, depth);
        head[0] = b[0] - dir[0]*h - side[0]*h*0.5f;
        head[1] = b[1] - dir[1]*h - side[1]*h*0.5f;
        head[2] = b[2] - dir[2]*h - side[2]*h*0.5f;
        push_d3d_line(b, head, c, depth);
    }
    return 0;
}

static void open_draw3d_global(lua_State *L)
{
    lua_newtable(L);
    lua_pushcfunction(L, l_draw3d_line);   lua_setfield(L, -2, "line");
    lua_pushcfunction(L, l_draw3d_box);    lua_setfield(L, -2, "box");
    lua_pushcfunction(L, l_draw3d_sphere); lua_setfield(L, -2, "sphere");
    lua_pushcfunction(L, l_draw3d_arrow);  lua_setfield(L, -2, "arrow");
    lua_setglobal(L, "draw3d");
}

void sh_script_hud_tick(void)
{
    if (sh_script_hook_active(SH_SCRIPT_HOOK_HUD_PAINT)) {
        g_nstage = 0;
        sh_script_hook_dispatch(SH_SCRIPT_HOOK_HUD_PAINT, push_hud_ctx, NULL, NULL);
        AcquireSRWLockExclusive(&g_hud_lock);
        g_nfront = g_nstage;
        if (g_nfront > 0) memcpy(g_front, g_stage, (size_t)g_nfront * sizeof(sh_hud_op));
        ReleaseSRWLockExclusive(&g_hud_lock);
    } else if (g_nfront) {
        AcquireSRWLockExclusive(&g_hud_lock);
        g_nfront = 0;
        ReleaseSRWLockExclusive(&g_hud_lock);
    }
#ifndef SH_SCRIPT_PURE
    if (g_nd3d_stage > 0 && g_render_world_slot) {
        void *rw = NULL;
        __try { rw = *g_render_world_slot; }
        __except (EXCEPTION_EXECUTE_HANDLER) { rw = NULL; }
        if (rw) {
            int i;
            sh_nav_preview_begin(rw);
            for (i = 0; i < g_nd3d_stage; i++)
                sh_nav_preview_add_line_ex(g_d3d_stage[i].a, g_d3d_stage[i].b,
                                           g_d3d_stage[i].rgba, g_d3d_stage[i].depth_test);
            sh_nav_preview_publish();
            g_d3d_had_lines = 1;
        }
        g_nd3d_stage = 0;
    } else if (g_d3d_had_lines) {
        sh_nav_preview_clear();
        g_d3d_had_lines = 0;
    }
#endif
}

void sh_script_hud_register(void)
{
    if (g_hud_registered) return;
    g_hud_registered = 1;
    sh_script_api_add_opener(open_draw3d_global);
    sh_script_api_add_closer(sh_script_hud_reset);
    sh_script_api_add_ticker(sh_script_hud_tick);
}

/* ============================================================ engine side */
#ifndef SH_SCRIPT_PURE

typedef void (*debug_hud_render_fn)(void *debug_hud, void *gui);
typedef void (*draw_stretch_pic_fn)(void *gui, float x, float y, float z, float w, float h,
                                    float s1, float t1, float s2, float t2, void *mat);
typedef void (*draw_small_str_fn)(void *gui, float x, float y, const char *text,
                                  const float rgba[4], unsigned char force_color, float scale);

static debug_hud_render_fn g_orig_hud_render;
static draw_stretch_pic_fn g_fn_stretch_pic;
static draw_small_str_fn   g_fn_small_str;
static void              **g_debug_hud_ptr_addr;
static void               *g_expected_hud_render;
static int                 g_hud_vtable_hooked;

static int av_only(unsigned long code)
{
    return code == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}

static uint32_t pack_rgba(const float c[4])
{
    uint32_t r = (uint32_t)(c[0] * 255.0f + 0.5f);
    uint32_t g = (uint32_t)(c[1] * 255.0f + 0.5f);
    uint32_t b = (uint32_t)(c[2] * 255.0f + 0.5f);
    uint32_t a = (uint32_t)(c[3] * 255.0f + 0.5f);
    if (r > 255) r = 255; if (g > 255) g = 255; if (b > 255) b = 255; if (a > 255) a = 255;
    return r | (g << 8) | (b << 16) | (a << 24);
}

static void detour_debug_hud_render(void *debug_hud, void *gui)
{
    if (g_orig_hud_render) g_orig_hud_render(debug_hud, gui);
    if (!gui || !g_fn_stretch_pic || !g_fn_small_str) return;
    if (sh_script_hud_op_count() <= 0) return;
    {
        sh_hud_op ops[256];
        int i, n;
        const sh_script_engine *e = sh_script_api_engine();
        void *white_mat = (e && e->decl) ? e->decl("material", "_white") : NULL;
        AcquireSRWLockShared(&g_hud_lock);
        n = g_nfront;
        if (n > 256) n = 256;
        if (n > 0) memcpy(ops, g_front, (size_t)n * sizeof(sh_hud_op));
        ReleaseSRWLockShared(&g_hud_lock);
        __try {
            for (i = 0; i < n; i++) {
                const sh_hud_op *op = &ops[i];
                if (op->kind == SH_HUD_OP_RECT && white_mat) {
                    *(uint32_t *)((uint8_t *)gui + SH_HUD_GUI_COLOR_OFF) = pack_rgba(op->rgba);
                    g_fn_stretch_pic(gui, op->x, op->y, 0.0f, op->w, op->h, 0.0f, 0.0f, 1.0f, 1.0f, white_mat);
                } else if (op->kind == SH_HUD_OP_IMAGE && e && e->decl) {
                    void *mat = e->decl("material", op->text);
                    if (!mat) mat = white_mat;
                    if (mat) {
                        *(uint32_t *)((uint8_t *)gui + SH_HUD_GUI_COLOR_OFF) = pack_rgba(op->rgba);
                        g_fn_stretch_pic(gui, op->x, op->y, 0.0f, op->w, op->h,
                                         op->s1, op->t1, op->s2, op->t2, mat);
                    }
                } else if (op->kind == SH_HUD_OP_TEXT) {
                    g_fn_small_str(gui, op->x, op->y, op->text, op->rgba, 1, op->scale);
                }
            }
        } __except (av_only(GetExceptionCode())) {
            /* keep renderer safe */
        }
    }
}

static void want_hud_hook(void)
{
    void *inst, **vt;
    DWORD old_prot = 0;
    if (g_hud_vtable_hooked || !g_debug_hud_ptr_addr || !g_expected_hud_render) return;
    __try {
        inst = *g_debug_hud_ptr_addr;
        if (!inst) return;
        vt = *(void ***)inst;
        if (!vt || vt[1] != g_expected_hud_render) return;
        if (!VirtualProtect(&vt[1], sizeof(void *), PAGE_READWRITE, &old_prot)) return;
        g_orig_hud_render = (debug_hud_render_fn)vt[1];
        InterlockedExchangePointer(&vt[1], (void *)detour_debug_hud_render);
        VirtualProtect(&vt[1], sizeof(void *), old_prot, &old_prot);
        g_hud_vtable_hooked = 1;
        backend_log("SCRIPTS: renderer-agnostic 2D HUD overlay hook (idDebugHUDLocal::Render) installed");
    } __except (av_only(GetExceptionCode())) {
        /* ignore */
    }
}

int sh_script_hud_install(const uint8_t *module_base)
{
    sig_result r_ov, r_dr, r_sp, r_ss;
    if (!module_base) return 0;
    if (sig_resolve_one(module_base, &SH_HUD_SIGNATURES[SH_HUD_SIG_DRAW_STRETCH_PIC], &r_sp) == SIG_OK)
        g_fn_stretch_pic = (draw_stretch_pic_fn)r_sp.addr;
    if (sig_resolve_one(module_base, &SH_HUD_SIGNATURES[SH_HUD_SIG_DRAW_SMALL_STRING], &r_ss) == SIG_OK)
        g_fn_small_str = (draw_small_str_fn)r_ss.addr;
    if (sig_resolve_one(module_base, &SH_HUD_SIGNATURES[SH_HUD_SIG_RENDER_OVERLAYS], &r_ov) == SIG_OK &&
        sig_resolve_one(module_base, &SH_HUD_SIGNATURES[SH_HUD_SIG_DEBUG_HUD_RENDER], &r_dr) == SIG_OK) {
        const uint8_t *site = (const uint8_t *)r_ov.addr + SH_HUD_OVERLAYS_DEBUG_HUD_OFF;
        if (site[0] == 0x48 && site[1] == 0x8B && site[2] == 0x05) {
            int32_t disp = 0;
            memcpy(&disp, site + 3, 4);
            g_debug_hud_ptr_addr = (void **)(site + 7 + disp);
            g_expected_hud_render = (void *)r_dr.addr;
        }
    }
    g_render_world_slot = (void **)glb_resolve(module_base, "render_world_slot", NULL);
    sh_script_hud_register();
    sh_script_set_hook_wanted(SH_SCRIPT_HOOK_HUD_PAINT, want_hud_hook);
    return (g_fn_stretch_pic && g_fn_small_str && g_debug_hud_ptr_addr) ? 1 : 0;
}

#endif /* SH_SCRIPT_PURE */
