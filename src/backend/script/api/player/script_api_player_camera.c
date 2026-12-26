/* script_api_player_camera.c -- Camera override (on.camera / CalcView), 3rd-person
 * body visibility & animation control, 1P hands toggle, and cinematic camera
 * switching + fades. Pure half builds standalone under SH_SCRIPT_PURE. */
#include <windows.h>
#include <math.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include "script_api_camera.h"
#include "../../script_api_common.h"

#ifndef SH_SCRIPT_PURE
#include "../../../backend_log.h"
#include "../../../entity.h"
#include "../../../hook.h"
#include "../../script_api_reflect.h"
#endif

static const sh_script_camera_engine *g_ce_cam;
static int g_cam_registered;
static void *volatile g_drawviewer_player;
static void *volatile g_cam_override_player;
static void *volatile g_first_person_local_player;
static SRWLOCK g_cam_snap_lock = SRWLOCK_INIT;
static sh_camera_snapshot g_cam_snap, g_player_snap;
static struct {
    sh_script_handle owner, camera;
    uint32_t saved, touched;
} g_view;

static int local_viewer(void *ply)
{
    return ply && g_ce_cam && ply == sh_script_api_local_player();
}

static void restore_view(void)
{
    void *ply = g_view.owner ? sh_script_handle_entity(g_view.owner) : NULL;
    if (local_viewer(ply)) {
        void *cam = g_view.camera ? sh_script_handle_entity(g_view.camera) : NULL;
        if (cam && g_ce_cam->release_camera) g_ce_cam->release_camera(ply, cam);
        if (g_view.touched && g_ce_cam->set_fp_hands) {
            uint32_t hide = g_view.touched & g_view.saved;
            uint32_t show = g_view.touched & ~g_view.saved;
            if (hide) g_ce_cam->set_fp_hands(ply, 0, 0, hide);
            if (show) g_ce_cam->set_fp_hands(ply, 1, 0, show);
        }
    }
    memset(&g_view, 0, sizeof g_view);
}
#ifndef SH_SCRIPT_PURE
static void restore_hands_axis(void);
#endif

void sh_script_camera_set_engine(const sh_script_camera_engine *engine) { g_ce_cam = engine; }

void sh_script_camera_reset(void)
{
    restore_view();
#ifndef SH_SCRIPT_PURE
    restore_hands_axis();
#endif
    g_drawviewer_player = NULL;
    g_cam_override_player = NULL;
    InterlockedExchangePointer(&g_first_person_local_player, NULL);
    AcquireSRWLockExclusive(&g_cam_snap_lock);
    memset(&g_cam_snap, 0, sizeof g_cam_snap);
    memset(&g_player_snap, 0, sizeof g_player_snap);
    ReleaseSRWLockExclusive(&g_cam_snap_lock);
}

void sh_script_camera_publish(const sh_camera_snapshot *snap)
{
    AcquireSRWLockExclusive(&g_cam_snap_lock);
    g_cam_snap = *snap;
    if (snap->camera_id == SH_SCRIPT_SPAWN_ID_NONE) g_player_snap = *snap;
    ReleaseSRWLockExclusive(&g_cam_snap_lock);
}

int sh_script_camera_snapshot(sh_camera_snapshot *out)
{
    int ok;
    if (!out) return 0;
    AcquireSRWLockShared(&g_cam_snap_lock);
    *out = g_cam_snap;
    ok = g_cam_snap.valid;
    ReleaseSRWLockShared(&g_cam_snap_lock);
    return ok;
}

static void *check_player_cam(lua_State *L, int arg, const char *call)
{
    void *ent = sh_script_api_entity(L, arg, call, NULL);
    if (!ent || sh_script_api_kind(ent) != SH_SCRIPT_KIND_PLAYER) return NULL;
    return ent;
}

static int l_third_person_body(lua_State *L)
{
    void *ply = check_player_cam(L, 1, "third_person_body");
    const sh_script_engine *e = sh_script_api_engine();
    void *body;
    uint32_t sid;
    sh_script_handle h;
    if (!ply || !g_ce_cam || !g_ce_cam->third_person_body || !e || !e->spawn_id) {
        lua_pushnil(L);
        return 1;
    }
    body = g_ce_cam->third_person_body(ply);
    if (!body) { lua_pushnil(L); return 1; }
    sid = e->spawn_id(body);
    if (sid == SH_SCRIPT_SPAWN_ID_NONE) { lua_pushnil(L); return 1; }
    h = sh_script_handles_find(sid, NULL);
    if (!h) h = sh_script_handles_ref(sid);
    sh_script_push_entity(L, h);
    return 1;
}

static int view_owner(void *ply)
{
    sh_script_handle owner;
    if (!local_viewer(ply) || !(owner = sh_script_api_handle_of(ply))) return 0;
    if (owner != g_view.owner) restore_view();
    g_view.owner = owner;
    return 1;
}

static double option(lua_State *L, int idx, const char *call, const char *key, double fallback)
{
    if (lua_isnoneornil(L, idx)) return fallback;
    if (!lua_istable(L, idx)) sh_script_refuse(L, "%s needs an options table", call);
    lua_getfield(L, idx, key);
    if (!lua_isnil(L, -1)) fallback = sh_script_api_check_number(L, -1, call, key);
    lua_pop(L, 1);
    return fallback;
}

static int l_fp_hands(lua_State *L)
{
    void *ply = check_player_cam(L, 1, "fp_hands");
    uint32_t mask;
    if (!local_viewer(ply) || !g_ce_cam->fp_reasons || !g_ce_cam->fp_reasons(ply, &mask)) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushboolean(L, mask == 0);
    lua_pushinteger(L, mask);
    return 2;
}

static int l_set_fp_hands(lua_State *L)
{
    void *ply = check_player_cam(L, 1, "set_fp_hands");
    double transition = option(L, 3, "set_fp_hands", "transition", 0);
    double reason = option(L, 3, "set_fp_hands", "reason", 4);
    uint32_t mask = 0, bit;
    int ok = 0;
    if (!lua_isboolean(L, 2)) return sh_script_refuse(L, "set_fp_hands needs true or false");
    if (!(transition >= 0 && transition <= 4 && floor(transition) == transition))
        return sh_script_refuse(L, "set_fp_hands needs a transition from 0 to 4");
    if (reason != 2 && reason != 4 && reason != 8)
        return sh_script_refuse(L, "set_fp_hands needs reason 2, 4 or 8");
    bit = (uint32_t)reason;
    if (view_owner(ply) && g_ce_cam->set_fp_hands && g_ce_cam->fp_reasons &&
        g_ce_cam->fp_reasons(ply, &mask)) {
        ok = g_ce_cam->set_fp_hands(ply, lua_toboolean(L, 2), (int)transition, bit);
        if (ok) {
            g_view.saved |= mask & bit & ~g_view.touched;
            g_view.touched |= bit;
        }
    }
    lua_pushboolean(L, ok);
    return 1;
}

/* Both camera families supply GetCameraView at slot 13, but the SnapMap
 * class derives directly from idEntity in the engine. */
static int is_camera(void *cam)
{
    int kind = sh_script_api_handle_kind(cam);
    return kind == SH_API_KIND_CAMERA || kind == SH_API_KIND_SNAPMAP_CAMERA;
}

static void *control_camera(void *ply)
{
    void *cam = local_viewer(ply) && g_ce_cam->camera ? g_ce_cam->camera(ply) : NULL;
    return cam && is_camera(cam) ? cam : NULL;
}

static int l_camera(lua_State *L)
{
    sh_script_api_push_engine_entity(L, control_camera(check_player_cam(L, 1, "camera")));
    return 1;
}

/* The next script can project a point before the next render. Restore the
 * last normal view only when the control stack is empty. A previous camera
 * underneath this one must supply its own frame. */
static void camera_transition(void *ply)
{
    void *active = g_ce_cam->camera ? g_ce_cam->camera(ply) : NULL;
    AcquireSRWLockExclusive(&g_cam_snap_lock);
    if (active) memset(&g_cam_snap, 0, sizeof g_cam_snap);
    else g_cam_snap = g_player_snap;
    ReleaseSRWLockExclusive(&g_cam_snap_lock);
}

static int change_camera(void *ply, void *cam, int release)
{
    int ok;
    if (!view_owner(ply)) return 0;
    if (!cam) {
        ok = g_ce_cam->reset_camera && g_ce_cam->reset_camera(ply);
        if (ok) { g_view.camera = 0; camera_transition(ply); }
        return ok;
    }
    if (!is_camera(cam)) return 0;
    if (release) {
        int current = control_camera(ply) == cam;
        ok = g_ce_cam->release_camera && g_ce_cam->release_camera(ply, cam);
        if (ok && g_view.camera == sh_script_api_handle_of(cam)) g_view.camera = 0;
        /* Map logic can have activated this camera before the script. */
        if (ok && current) camera_transition(ply);
        return ok;
    }
    if (control_camera(ply) == cam) return 1;
    if (g_view.camera) {
        void *old = sh_script_handle_entity(g_view.camera);
        if (old && (!g_ce_cam->release_camera || !g_ce_cam->release_camera(ply, old))) return 0;
        g_view.camera = 0;
        camera_transition(ply);
    }
    ok = g_ce_cam->set_camera && g_ce_cam->set_camera(ply, cam);
    if (ok) {
        g_view.camera = sh_script_api_handle_of(cam);
        camera_transition(ply);
    }
    return ok;
}

static int player_camera(lua_State *L, int release)
{
    const char *call = release ? "release_camera" : "set_camera";
    void *ply = check_player_cam(L, 1, call);
    int reset = lua_isnoneornil(L, 2);
    void *cam = reset ? NULL : sh_script_api_entity(L, 2, call, NULL);
    lua_pushboolean(L, (reset || cam) && change_camera(ply, cam, release));
    return 1;
}

static int l_set_camera(lua_State *L) { return player_camera(L, 0); }
static int l_release_camera(lua_State *L) { return player_camera(L, 1); }

static int camera_control(lua_State *L, int release)
{
    const char *call = release ? "deactivate" : "activate";
    void *cam = sh_script_api_entity(L, 1, call, NULL);
    void *ply = lua_isnoneornil(L, 2) ? sh_script_api_local_player() : check_player_cam(L, 2, call);
    lua_pushboolean(L, cam && change_camera(ply, cam, release));
    return 1;
}

static int l_camera_activate(lua_State *L) { return camera_control(L, 0); }
static int l_snapmap_camera_activate(lua_State *L) { return camera_control(L, 0); }
static int l_camera_deactivate(lua_State *L) { return camera_control(L, 1); }
static int l_snapmap_camera_deactivate(lua_State *L) { return camera_control(L, 1); }

/* GetCameraView can advance a camera. Read the finished local frame instead
 * of asking slot 13 to evaluate the camera a second time. */
static int camera_frame(lua_State *L, int fov_only)
{
    void *cam = sh_script_api_entity(L, 1, fov_only ? "fov" : "view", NULL);
    const sh_script_engine *e = sh_script_api_engine();
    sh_camera_snapshot snap;
#ifndef SH_SCRIPT_PURE
    sh_script_camera_want_view();
#endif
    if (!cam || !e || !e->spawn_id || control_camera(sh_script_api_local_player()) != cam ||
        !sh_script_camera_snapshot(&snap) || snap.camera_id != e->spawn_id(cam)) {
        lua_pushnil(L);
        return 1;
    }
    if (fov_only) {
        lua_pushnumber(L, snap.fov_x);
        lua_pushnumber(L, snap.fov_y);
        return 2;
    }
    lua_createtable(L, 0, 6);
    sh_script_api_push_vec(L, snap.origin); lua_setfield(L, -2, "origin");
    sh_script_api_push_vec(L, snap.axis); lua_setfield(L, -2, "forward");
    sh_script_api_push_vec(L, snap.axis + 3); lua_setfield(L, -2, "left");
    sh_script_api_push_vec(L, snap.axis + 6); lua_setfield(L, -2, "up");
    lua_pushnumber(L, snap.fov_x); lua_setfield(L, -2, "fov");
    lua_pushnumber(L, snap.fov_y); lua_setfield(L, -2, "fov_y");
    return 1;
}

static int l_camera_view(lua_State *L) { return camera_frame(L, 0); }
static int l_snapmap_camera_view(lua_State *L) { return camera_frame(L, 0); }
static int l_camera_fov(lua_State *L) { return camera_frame(L, 1); }
static int l_snapmap_camera_fov(lua_State *L) { return camera_frame(L, 1); }

static void fade_color(lua_State *L, const char *key, float out[4])
{
    int i;
    out[0] = out[1] = out[2] = 0;
    out[3] = 1;
    if (lua_isnoneornil(L, 3)) return;
    lua_getfield(L, 3, key);
    if (!lua_isnil(L, -1)) {
        if (!lua_istable(L, -1)) sh_script_refuse(L, "fade_screen needs an RGBA table for %s", key);
        for (i = 0; i < 4; i++) {
            lua_rawgeti(L, -1, i + 1);
            if (!lua_isnil(L, -1)) out[i] = (float)sh_script_api_check_number(L, -1, "fade_screen", key);
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);
}

static int l_fade_screen(lua_State *L)
{
    void *ply = check_player_cam(L, 1, "fade_screen");
    double dur = sh_script_api_check_number(L, 2, "fade_screen", "duration");
    double hold = option(L, 3, "fade_screen", "hold", 0);
    double priority = option(L, 3, "fade_screen", "priority", 0);
    float from_c[4], to_c[4];
    if (!(dur >= 0 && hold >= 0 && priority >= INT_MIN && priority <= INT_MAX && floor(priority) == priority))
        return sh_script_refuse(L, "fade_screen needs non-negative times and an integer priority");
    fade_color(L, "from", from_c);
    fade_color(L, "to", to_c);
    lua_pushboolean(L, local_viewer(ply) && g_ce_cam->fade_screen &&
                    g_ce_cam->fade_screen(ply, (float)dur, from_c, to_c, (float)hold, (int)priority));
    return 1;
}

static int l_fade_letterbox(lua_State *L)
{
    void *ply = check_player_cam(L, 1, "fade_letterbox");
    double dur = sh_script_api_check_number(L, 2, "fade_letterbox", "duration");
    double from_r = sh_script_api_check_number(L, 3, "fade_letterbox", "from ratio");
    double to_r = sh_script_api_check_number(L, 4, "fade_letterbox", "to ratio");
    lua_pushboolean(L, (local_viewer(ply) && g_ce_cam->fade_letterbox)
                    ? g_ce_cam->fade_letterbox(ply, (float)dur, (float)from_r, (float)to_r) : 0);
    return 1;
}

#include "script_api_player_camera.gen.h"

void sh_script_camera_register(void)
{
    if (g_cam_registered) return;
    g_cam_registered = 1;
    sh_script_api_add_rows(k_api_player_camera, K_API_PLAYER_CAMERA_COUNT);
    sh_script_api_add_closer(sh_script_camera_reset);
}

/* ============================================================ engine side */
#ifndef SH_SCRIPT_PURE

int sh_script_camera_local(uint32_t spawn_id, int activate)
{
    const sh_script_engine *e = sh_script_api_engine();
    void *cam = e && e->resolve ? e->resolve(spawn_id) : NULL;
    return cam && change_camera(sh_script_api_local_player(), cam, !activate);
}

typedef unsigned char (*get_view_fn)(void *, void *, void *);
typedef void *(*calc_rv_fn)(void *player);
typedef void  (*set_fov_fn)(void *rv, float fov);
typedef void  (*present_3p_fn)(void *player);
typedef void  (*anim_present_fn)(void *ent);
typedef void  (*update_3p_anim_fn)(void *player);
typedef void  (*enable_fp_hands_fn)(void *player, unsigned char enable, int hands_type, uint32_t mask);
typedef void  (*set_ctrl_fn)(void *player, void *cam);
typedef void  (*rel_ctrl_fn)(void *player, void *cam);
typedef void  (*rst_ctrl_fn)(void *player);
typedef void  (*fade_to_fn)(void *pv, float dur, const float from_rgba[4], const float to_rgba[4], int prio, float hold);
typedef void  (*fade_lb_fn)(void *pv, float dur, float from_r, float to_r);
typedef void *(*get_pv_fn)(void *player);

static calc_rv_fn        g_fn_calc_rv;
static set_fov_fn        g_fn_set_fov;
static present_3p_fn     g_fn_present_3p;
static anim_present_fn   g_fn_anim_present;
static update_3p_anim_fn g_fn_update_3p;
static enable_fp_hands_fn g_fn_enable_hands;
static set_ctrl_fn       g_fn_set_ctrl;
static rel_ctrl_fn       g_fn_rel_ctrl;
static rst_ctrl_fn       g_fn_rst_ctrl;
static fade_to_fn        g_fn_fade_to;
static fade_lb_fn        g_fn_fade_lb;
static get_pv_fn         g_fn_get_pv;

static void *g_fn_get_view, *g_tramp_get_view;
static void *g_tramp_calc_rv;
static void *g_tramp_present_3p;
static void *g_tramp_update_3p;
static int   g_cam_hooked;
static int   g_anim_hooked;

static uint32_t g_body_off, g_pv_off;
static int      g_cam_layout_tried;

static int av_only(unsigned long code)
{
    return code == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}

static void resolve_cam_layout(void)
{
    const sh_rf_host *h;
    sh_rf_field f;
    if (g_cam_layout_tried) return;
    g_cam_layout_tried = 1;
    h = sh_script_reflect_host();
    if (h && sh_rf_find_field(h, "idPlayer", "thirdPersonBody", &f)) g_body_off = f.offset + 8u;
    else g_body_off = 0xD180u; /* verified build 13954591 fallback */
    if (h && sh_rf_find_field(h, "idPlayer", "playerView", &f)) g_pv_off = f.offset;
    if (!g_pv_off && g_fn_calc_rv) {
        const uint8_t *p = (const uint8_t *)g_fn_calc_rv;
        if (p[0x20] == 0x48 && p[0x21] == 0x8B && p[0x22] == 0xD9 && p[0x23] == 0xE8) {
            int32_t disp;
            memcpy(&disp, p + 0x24, sizeof disp);
            g_fn_get_pv = (get_pv_fn)(p + 0x28 + (intptr_t)disp);
        }
    }
}

static void *ce_player_view(void *player)
{
    resolve_cam_layout();
    if (!player) return NULL;
    if (g_fn_get_pv) return g_fn_get_pv(player);
    return g_pv_off ? (uint8_t *)player + g_pv_off : NULL;
}

static void *ce_third_person_body(void *player)
{
    void *body = NULL;
    resolve_cam_layout();
    if (!player || !g_body_off) return NULL;
    __try { body = *(void *const *)((const uint8_t *)player + g_body_off); }
    __except (av_only(GetExceptionCode())) { body = NULL; }
    return body;
}

static void *ce_camera(void *player)
{
    typedef void *(*control_fn)(void *);
    __try { return ((control_fn)(*(void ***)player)[111])(player); }
    __except (av_only(GetExceptionCode())) { return NULL; }
}

static int ce_fp_reasons(void *player, uint32_t *mask)
{
    __try { memcpy(mask, (uint8_t *)player + 0xc2a0, sizeof *mask); return 1; }
    __except (av_only(GetExceptionCode())) { return 0; }
}

static int ce_set_fp_hands(void *player, int enable, int transition, uint32_t reason)
{
    if (!player || !g_fn_enable_hands) return 0;
    __try { g_fn_enable_hands(player, enable ? 1 : 0, transition, reason); return 1; }
    __except (av_only(GetExceptionCode())) { return 0; }
}

static int ce_set_camera(void *player, void *cam_ent)
{
    if (!player || !cam_ent || !g_fn_set_ctrl) return 0;
    if (!sh_script_camera_want_view() || !g_tramp_get_view) return 0;
    __try { g_fn_set_ctrl(player, cam_ent); return ce_camera(player) == cam_ent; }
    __except (av_only(GetExceptionCode())) { return 0; }
}

static int ce_release_camera(void *player, void *cam_ent)
{
    if (!player || !cam_ent || !g_fn_rel_ctrl) return 0;
    __try { g_fn_rel_ctrl(player, cam_ent); return ce_camera(player) != cam_ent; }
    __except (av_only(GetExceptionCode())) { return 0; }
}

static int ce_reset_camera(void *player)
{
    if (!player || !g_fn_rst_ctrl) return 0;
    __try { g_fn_rst_ctrl(player); return 1; }
    __except (av_only(GetExceptionCode())) { return 0; }
}

static int ce_fade_screen(void *player, float dur, const float from_rgba[4], const float to_rgba[4], float hold, int priority)
{
    void *pv;
    if (!player || !g_fn_fade_to) return 0;
    __try {
        pv = ce_player_view(player);
        if (!pv) return 0;
        g_fn_fade_to(pv, dur, from_rgba, to_rgba, priority, hold);
        return 1;
    } __except (av_only(GetExceptionCode())) { return 0; }
}

static int ce_fade_letterbox(void *player, float dur, float from_r, float to_r)
{
    void *pv;
    if (!player || !g_fn_fade_lb) return 0;
    __try {
        pv = ce_player_view(player);
        if (!pv) return 0;
        g_fn_fade_lb(pv, dur, from_r, to_r);
        return 1;
    } __except (av_only(GetExceptionCode())) { return 0; }
}

/* ---- angles <-> 3x3 idMat3 (rows: forward, left, up) ---- */

static void axis_to_angles(const float axis[9], float ang[3])
{
    const double rad2deg = 57.29577951308232;
    double fx = axis[0], fy = axis[1], fz = axis[2];
    double horiz = sqrt(fx * fx + fy * fy);
    ang[0] = (float)(atan2(-fz, horiz) * rad2deg);
    ang[1] = (float)(atan2(fy, fx) * rad2deg);
    ang[2] = (float)(atan2(axis[5], axis[8]) * rad2deg);
}

static void angles_to_axis(const float ang[3], float axis[9])
{
    const double deg2rad = 0.017453292519943295;
    double p = ang[0] * deg2rad, y = ang[1] * deg2rad, r = ang[2] * deg2rad;
    double sp = sin(p), cp = cos(p), sy = sin(y), cy = cos(y), sr = sin(r), cr = cos(r);
    axis[0] = (float)(cp * cy);                    axis[1] = (float)(cp * sy);                    axis[2] = (float)(-sp);
    axis[3] = (float)(sr * sp * cy - cr * sy);     axis[4] = (float)(sr * sp * sy + cr * cy);     axis[5] = (float)(sr * cp);
    axis[6] = (float)(cr * sp * cy + sr * sy);     axis[7] = (float)(cr * sp * sy - sr * cy);     axis[8] = (float)(cr * cp);
}

static sh_script_handle handle_for_ply_cam(void *player)
{
    const sh_script_engine *e = sh_script_api_engine();
    uint32_t sid;
    sh_script_handle h;
    if (!player || !e || !e->spawn_id) return 0;
    sid = e->spawn_id(player);
    if (sid == SH_SCRIPT_SPAWN_ID_NONE) return 0;
    h = sh_script_handles_find(sid, NULL);
    return h ? h : sh_script_handles_ref(sid);
}

typedef struct cam_hook_ctx {
    sh_script_handle ply_h;
    float origin[3];
    float axis[9];
    float angles[3];
    float fov;
    int drawviewer;
    float hands_axis[9];
    float hands_offset[3];
    int has_origin, has_axis, has_fov, has_drawviewer, has_hands_axis, has_hands_offset;
} cam_hook_ctx;

static int push_cam(lua_State *L, void *raw)
{
    cam_hook_ctx *c = (cam_hook_ctx *)raw;
    sh_script_push_entity(L, c->ply_h);
    lua_newtable(L);
    sh_script_api_push_vec(L, c->origin); lua_setfield(L, -2, "origin");
    lua_newtable(L);
    lua_pushnumber(L, c->angles[0]); lua_setfield(L, -2, "pitch");
    lua_pushnumber(L, c->angles[1]); lua_setfield(L, -2, "yaw");
    lua_pushnumber(L, c->angles[2]); lua_setfield(L, -2, "roll");
    lua_setfield(L, -2, "angles");
    lua_pushnumber(L, c->fov); lua_setfield(L, -2, "fov");
    lua_pushboolean(L, c->drawviewer); lua_setfield(L, -2, "drawviewer");
    return 2;
}

static int consume_cam(lua_State *L, int base, int nret, void *raw)
{
    cam_hook_ctx *c = (cam_hook_ctx *)raw;
    if (nret <= 0 || lua_type(L, base) != LUA_TTABLE) return 0;
    lua_getfield(L, base, "origin");
    if (lua_type(L, -1) == LUA_TTABLE) {
        lua_getfield(L, -1, "x"); c->origin[0] = (float)lua_tonumber(L, -1); lua_pop(L, 1);
        lua_getfield(L, -1, "y"); c->origin[1] = (float)lua_tonumber(L, -1); lua_pop(L, 1);
        lua_getfield(L, -1, "z"); c->origin[2] = (float)lua_tonumber(L, -1); lua_pop(L, 1);
        c->has_origin = 1;
    }
    lua_pop(L, 1);
    lua_getfield(L, base, "angles");
    if (lua_type(L, -1) == LUA_TTABLE) {
        lua_getfield(L, -1, "pitch"); c->angles[0] = (float)lua_tonumber(L, -1); lua_pop(L, 1);
        lua_getfield(L, -1, "yaw");   c->angles[1] = (float)lua_tonumber(L, -1); lua_pop(L, 1);
        lua_getfield(L, -1, "roll");  c->angles[2] = (float)lua_tonumber(L, -1); lua_pop(L, 1);
        angles_to_axis(c->angles, c->axis);
        c->has_axis = 1;
    }
    lua_pop(L, 1);
    lua_getfield(L, base, "hands_angles");
    if (lua_type(L, -1) == LUA_TTABLE) {
        static const char *const names[] = { "pitch", "yaw", "roll" };
        float angles[3];
        int i;
        for (i = 0; i < 3; ++i) {
            lua_getfield(L, -1, names[i]);
            angles[i] = (float)lua_tonumber(L, -1);
            lua_pop(L, 1);
        }
        if (isfinite(angles[0]) && isfinite(angles[1]) && isfinite(angles[2])) {
            angles_to_axis(angles, c->hands_axis);
            c->has_hands_axis = 1;
        }
    }
    lua_pop(L, 1);
    lua_getfield(L, base, "hands_offset");
    if (lua_type(L, -1) == LUA_TTABLE) {
        static const char *const names[] = { "x", "y", "z" };
        float off[3];
        int i;
        for (i = 0; i < 3; ++i) {
            lua_getfield(L, -1, names[i]);
            off[i] = (float)lua_tonumber(L, -1);
            lua_pop(L, 1);
        }
        if (isfinite(off[0]) && isfinite(off[1]) && isfinite(off[2]) &&
            fabsf(off[0]) <= 64.0f && fabsf(off[1]) <= 64.0f && fabsf(off[2]) <= 64.0f) {
            memcpy(c->hands_offset, off, sizeof off);
            c->has_hands_offset = 1;
        }
    }
    lua_pop(L, 1);
    lua_getfield(L, base, "fov");
    if (lua_type(L, -1) == LUA_TNUMBER) {
        double f = lua_tonumber(L, -1);
        if (f >= 10.0 && f <= 170.0) { c->fov = (float)f; c->has_fov = 1; }
    }
    lua_pop(L, 1);
    lua_getfield(L, base, "drawviewer");
    if (lua_type(L, -1) == LUA_TBOOLEAN) {
        c->drawviewer = lua_toboolean(L, -1);
        c->has_drawviewer = 1;
    }
    lua_pop(L, 1);
    return 1; /* first camera override wins */
}

static void capture_render_view(void *player, const void *rv)
{
    sh_camera_snapshot snap;
    if (!rv) return;
    memset(&snap, 0, sizeof snap);
    __try {
        if (player != sh_entity_local_player()) return;
        {
            const sh_script_engine *e = sh_script_api_engine();
            void *cam = ce_camera(player);
            snap.camera_id = cam && e && e->spawn_id ? e->spawn_id(cam) : SH_SCRIPT_SPAWN_ID_NONE;
            int view_id = *(const int *)((const uint8_t *)rv + SH_RV_VIEW_ID_OFF);
            int entity_num = *(const int *)((const uint8_t *)player + 0x08u);
            InterlockedExchangePointer(&g_first_person_local_player, view_id == entity_num + 1 ? player : NULL);
        }
        memcpy(snap.origin, (const uint8_t *)rv + SH_RV_ORIGIN_OFF, sizeof snap.origin);
        memcpy(snap.axis, (const uint8_t *)rv + SH_RV_AXIS_OFF, sizeof snap.axis);
        snap.fov_x = *(const float *)((const uint8_t *)rv + SH_RV_FOV_X_OFF);
        snap.fov_y = *(const float *)((const uint8_t *)rv + SH_RV_FOV_Y_OFF);
        snap.valid = (snap.fov_x >= 10.0f && snap.fov_x <= 170.0f &&
                      snap.fov_y >= 10.0f && snap.fov_y <= 170.0f);
    } __except (av_only(GetExceptionCode())) {
        snap.valid = 0;
    }
    sh_script_camera_publish(&snap);
}

/* The first-person render callback owns this overlay for one local view. */
static sh_script_handle g_hands_owner;
static uint32_t g_hands_axis_offset;
static float g_hands_base[9], g_hands_applied[9];
static sh_script_handle g_hands_trans_owner;
static uint32_t g_hands_trans_offset;
static float g_hands_trans_base[3], g_hands_trans_applied[3];

static void restore_hands_axis(void)
{
    if (g_hands_owner) {
        uint8_t *p = sh_script_handle_entity(g_hands_owner);
        g_hands_owner = 0;
        if (local_viewer(p)) {
            __try {
                void *axis = p + g_hands_axis_offset;
                if (!memcmp(axis, g_hands_applied, sizeof g_hands_applied))
                    memcpy(axis, g_hands_base, sizeof g_hands_base);
            } __except (av_only(GetExceptionCode())) { }
        }
    }
    if (g_hands_trans_owner) {
        uint8_t *p = sh_script_handle_entity(g_hands_trans_owner);
        g_hands_trans_owner = 0;
        if (local_viewer(p)) {
            __try {
                void *trans = p + g_hands_trans_offset;
                if (!memcmp(trans, g_hands_trans_applied, sizeof g_hands_trans_applied))
                    memcpy(trans, g_hands_trans_base, sizeof g_hands_trans_base);
            } __except (av_only(GetExceptionCode())) { }
        }
    }
}

static void apply_hands_offset(void *player, const cam_hook_ctx *ctx)
{
    float *base;
    int k;
    if (!g_hands_trans_offset) {
        const sh_rf_host *host = sh_script_reflect_host();
        sh_rf_field hands, trans;
        if (!host || !sh_rf_find_field(host, "idPlayer", "hands", &hands) ||
            !sh_rf_find_field(host, "idHands", "extraWorldTranslation", &trans) ||
            trans.size != sizeof g_hands_trans_base || hands.size < trans.size || trans.offset > hands.size - trans.size)
            return;
        g_hands_trans_offset = hands.offset + trans.offset;
    }
    base = (float *)((uint8_t *)player + g_hands_trans_offset);
    memcpy(g_hands_trans_base, base, sizeof g_hands_trans_base);
    for (k = 0; k < 3; ++k) {
        float w = ctx->axis[0 + k] * ctx->hands_offset[0]
                + ctx->axis[3 + k] * ctx->hands_offset[1]
                + ctx->axis[6 + k] * ctx->hands_offset[2];
        g_hands_trans_applied[k] = g_hands_trans_base[k] + w;
    }
    memcpy(base, g_hands_trans_applied, sizeof g_hands_trans_applied);
    g_hands_trans_owner = ctx->ply_h;
}

static void apply_hands_axis(void *player, const cam_hook_ctx *ctx)
{
    float *base;
    int row, col;
    if (!g_hands_axis_offset) {
        const sh_rf_host *host = sh_script_reflect_host();
        sh_rf_field hands, axis;
        if (!host || !sh_rf_find_field(host, "idPlayer", "hands", &hands) ||
            !sh_rf_find_field(host, "idHands", "extraWorldRotation", &axis) ||
            axis.size != sizeof g_hands_base || hands.size < axis.size || axis.offset > hands.size - axis.size)
            return;
        g_hands_axis_offset = hands.offset + axis.offset;
    }
    base = (float *)((uint8_t *)player + g_hands_axis_offset);
    memcpy(g_hands_base, base, sizeof g_hands_base);
    for (row = 0; row < 3; ++row) {
        const float *r = ctx->hands_axis + row * 3;
        for (col = 0; col < 3; ++col)
            g_hands_applied[row * 3 + col] = r[0]*base[col] + r[1]*base[3+col] + r[2]*base[6+col];
    }
    memcpy(base, g_hands_applied, sizeof g_hands_applied);
    g_hands_owner = ctx->ply_h;
}

/* Player slot 13 delegates to the external controller's GetCameraView.
 * On success the engine skips CalculateRenderView. Sample the actual
 * output once, after the controller and the player finish processing it. */
static unsigned char detour_get_view(void *player, void *viewer, void *rv)
{
    unsigned char ok = ((get_view_fn)g_tramp_get_view)(player, viewer, rv);
    if (ok && player && rv && ce_camera(player)) capture_render_view(player, rv);
    return ok;
}

static void *detour_calc_rv(void *player)
{
    void *rv = ((calc_rv_fn)g_tramp_calc_rv)(player);
    if (!sh_script_on_owner_thread()) {
        if (player && rv) capture_render_view(player, rv);
        return rv;
    }
    if (!local_viewer(player)) return rv;
    restore_hands_axis();
    if (!rv) return rv;
    if (!sh_script_hook_active(SH_SCRIPT_HOOK_CAMERA)) {
        if (g_drawviewer_player == player) g_drawviewer_player = NULL;
        if (g_cam_override_player == player) g_cam_override_player = NULL;
        capture_render_view(player, rv);
        return rv;
    }
    {
        cam_hook_ctx ctx;
        memset(&ctx, 0, sizeof ctx);
        ctx.ply_h = handle_for_ply_cam(player);
        if (!ctx.ply_h) { capture_render_view(player, rv); return rv; }
        __try {
            memcpy(ctx.origin, (const uint8_t *)rv + SH_RV_ORIGIN_OFF, sizeof ctx.origin);
            memcpy(ctx.axis, (const uint8_t *)rv + SH_RV_AXIS_OFF, sizeof ctx.axis);
            axis_to_angles(ctx.axis, ctx.angles);
            ctx.fov = *(const float *)((const uint8_t *)rv + SH_RV_FOV_X_OFF);
            if (!(ctx.fov >= 10.0f && ctx.fov <= 170.0f)) ctx.fov = 90.0f;
            ctx.drawviewer = (*(const int *)((const uint8_t *)rv + SH_RV_VIEW_ID_OFF) == 0);
        } __except (av_only(GetExceptionCode())) { capture_render_view(player, rv); return rv; }

        if (sh_script_hook_dispatch(SH_SCRIPT_HOOK_CAMERA, push_cam, consume_cam, &ctx)) {
            __try {
                if (ctx.has_hands_axis && !ctx.drawviewer) apply_hands_axis(player, &ctx);
                if (ctx.has_hands_offset && !ctx.drawviewer) apply_hands_offset(player, &ctx);
                if (ctx.has_origin) memcpy((uint8_t *)rv + SH_RV_ORIGIN_OFF, ctx.origin, sizeof ctx.origin);
                if (ctx.has_axis)   memcpy((uint8_t *)rv + SH_RV_AXIS_OFF, ctx.axis, sizeof ctx.axis);
                if (ctx.has_fov) {
                    const float deg2half = 3.14159265358979323846f / 360.0f;
                    float old_x = *(const float *)((const uint8_t *)rv + SH_RV_FOV_X_OFF);
                    float old_y = *(const float *)((const uint8_t *)rv + SH_RV_FOV_Y_OFF);
                    float ratio = (old_x > 1.0f && old_y > 1.0f)
                                  ? (tanf(old_y * deg2half) / tanf(old_x * deg2half))
                                  : (9.0f / 16.0f);
                    float new_y = atanf(tanf(ctx.fov * deg2half) * ratio) / deg2half;
                    *(float *)((uint8_t *)rv + SH_RV_FOV_X_OFF) = ctx.fov;
                    *(float *)((uint8_t *)rv + SH_RV_FOV_Y_OFF) = new_y;
                }
                if (ctx.has_drawviewer) {
                    int ent_num = *(const int *)((const uint8_t *)player + 0x08u);
                    *(int *)((uint8_t *)rv + SH_RV_VIEW_ID_OFF) = ctx.drawviewer ? 0 : (ent_num + 1);
                    g_drawviewer_player = ctx.drawviewer ? player : NULL;
                }
                g_cam_override_player = (ctx.has_origin || (ctx.has_drawviewer && ctx.drawviewer)) ? player : NULL;
            } __except (av_only(GetExceptionCode())) { /* ignore */ }
        } else {
            if (g_drawviewer_player == player) g_drawviewer_player = NULL;
            if (g_cam_override_player == player) g_cam_override_player = NULL;
        }
    }
    capture_render_view(player, rv);
    return rv;
}

static void detour_present_3p(void *player)
{
    ((present_3p_fn)g_tramp_present_3p)(player);
    if (sh_script_on_owner_thread() && g_drawviewer_player == player && g_fn_anim_present && local_viewer(player)) {
        void *body = ce_third_person_body(player);
        if (body) {
            __try { g_fn_anim_present(body); }
            __except (av_only(GetExceptionCode())) { /* ignore */ }
        }
    }
}

typedef struct anim_hook_ctx {
    sh_script_handle ply_h;
    sh_script_handle body_h;
    int suppress;
} anim_hook_ctx;

static int push_anim(lua_State *L, void *raw)
{
    anim_hook_ctx *c = (anim_hook_ctx *)raw;
    sh_script_push_entity(L, c->ply_h);
    if (c->body_h) sh_script_push_entity(L, c->body_h);
    else lua_pushnil(L);
    return 2;
}

static int consume_anim(lua_State *L, int base, int nret, void *raw)
{
    if (nret > 0 && lua_type(L, base) == LUA_TBOOLEAN && !lua_toboolean(L, base)) {
        ((anim_hook_ctx *)raw)->suppress = 1;
        return 1;
    }
    return 0;
}

static void detour_update_3p_anim(void *player)
{
    if (player && sh_script_hook_active(SH_SCRIPT_HOOK_PLAYER_ANIM) && sh_script_on_owner_thread()) {
        anim_hook_ctx ctx;
        void *body = ce_third_person_body(player);
        ctx.ply_h = handle_for_ply_cam(player);
        ctx.body_h = body ? handle_for_ply_cam(body) : 0;
        ctx.suppress = 0;
        if (ctx.ply_h && sh_script_hook_dispatch(SH_SCRIPT_HOOK_PLAYER_ANIM, push_anim, consume_anim, &ctx) && ctx.suppress)
            return;
    }
    ((update_3p_anim_fn)g_tramp_update_3p)(player);
}

static void want_cam_hooks(void)
{
    if (g_cam_hooked || !g_fn_calc_rv) return;
    g_tramp_calc_rv = hook_prepare_rip_load((void *)g_fn_calc_rv, (void *)detour_calc_rv,
                                            SH_CAM_CALC_RV_STOLEN, SH_CAM_CALC_RV_RIP_LOAD);
    if (!g_tramp_calc_rv || hook_commit(g_tramp_calc_rv) != B2_PATCH_OK) {
        if (g_tramp_calc_rv) { hook_unpatch(g_tramp_calc_rv); g_tramp_calc_rv = NULL; }
        return;
    }
    if (g_fn_get_view) {
        g_tramp_get_view = hook_prepare(g_fn_get_view, (void *)detour_get_view, SH_CAM_GET_VIEW_STOLEN);
        if (g_tramp_get_view && hook_commit(g_tramp_get_view) != B2_PATCH_OK) {
            hook_unpatch(g_tramp_get_view);
            g_tramp_get_view = NULL;
        }
    }
    if (g_fn_present_3p) {
        g_tramp_present_3p = hook_prepare((void *)g_fn_present_3p, (void *)detour_present_3p, SH_CAM_PRESENT_3P_STOLEN);
        if (g_tramp_present_3p && hook_commit(g_tramp_present_3p) != B2_PATCH_OK) {
            hook_unpatch(g_tramp_present_3p);
            g_tramp_present_3p = NULL;
        }
    }
    g_cam_hooked = 1;
    backend_log("SCRIPTS: camera and 3P body hooks installed");
}

int sh_script_camera_want_view(void) { want_cam_hooks(); return g_cam_hooked; }

void *sh_script_camera_first_person_player(void)
{
    return InterlockedCompareExchangePointer(&g_first_person_local_player, NULL, NULL);
}

int sh_script_camera_hud_view_pose(const void *player, float out_origin[3], float out_axis[9])
{
    sh_camera_snapshot cam;
    if (!player || !out_origin || !out_axis) return 0;
    if (!sh_script_hook_active(SH_SCRIPT_HOOK_CAMERA)) return 0;
    if (player != sh_entity_local_player()) return 0;
    if (g_drawviewer_player != player && g_cam_override_player != player) return 0;
    if (!sh_script_camera_snapshot(&cam) || !cam.valid) return 0;
    memcpy(out_origin, cam.origin, sizeof cam.origin);
    memcpy(out_axis, cam.axis, sizeof cam.axis);
    return 1;
}

static void want_anim_hook(void)
{
    if (g_anim_hooked || !g_fn_update_3p) return;
    g_tramp_update_3p = hook_prepare((void *)g_fn_update_3p, (void *)detour_update_3p_anim, SH_CAM_UPDATE_3P_STOLEN);
    if (g_tramp_update_3p && hook_commit(g_tramp_update_3p) == B2_PATCH_OK) {
        g_anim_hooked = 1;
        backend_log("SCRIPTS: player 3P animation hook (UpdateThirdPersonAnim) installed");
    } else if (g_tramp_update_3p) {
        hook_unpatch(g_tramp_update_3p);
        g_tramp_update_3p = NULL;
    }
}

static const sh_script_camera_engine k_cam_engine = {
    ce_third_person_body, ce_set_fp_hands, ce_set_camera, ce_release_camera,
    ce_reset_camera, ce_fade_screen, ce_fade_letterbox, ce_camera, ce_fp_reasons
};

int sh_script_camera_install(const uint8_t *module_base)
{
    sig_result r;
    if (!module_base) return 0;
    if (sh_sig_resolve_id(module_base, SH_SIG_PlayerGetCameraView, &r) == SIG_OK)
        g_fn_get_view = (void *)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_PlayerCalcRenderView, &r) == SIG_OK)
        g_fn_calc_rv = (calc_rv_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_RenderViewSetFOV, &r) == SIG_OK)
        g_fn_set_fov = (set_fov_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_PlayerPresent3PBody, &r) == SIG_OK)
        g_fn_present_3p = (present_3p_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_AnimatedEntityPresent, &r) == SIG_OK)
        g_fn_anim_present = (anim_present_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_PlayerUpdate3PAnim, &r) == SIG_OK)
        g_fn_update_3p = (update_3p_anim_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_PlayerEnableFPHands, &r) == SIG_OK)
        g_fn_enable_hands = (enable_fp_hands_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_PlayerSetControl, &r) == SIG_OK)
        g_fn_set_ctrl = (set_ctrl_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_PlayerReleaseControl, &r) == SIG_OK)
        g_fn_rel_ctrl = (rel_ctrl_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_PlayerResetControl, &r) == SIG_OK)
        g_fn_rst_ctrl = (rst_ctrl_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_PlayerViewFadeTo, &r) == SIG_OK)
        g_fn_fade_to = (fade_to_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_PlayerViewFadeLetterbox, &r) == SIG_OK)
        g_fn_fade_lb = (fade_lb_fn)r.addr;
    sh_script_camera_set_engine(&k_cam_engine);
    sh_script_camera_register();
    sh_script_set_hook_wanted(SH_SCRIPT_HOOK_CAMERA, want_cam_hooks);
    sh_script_set_hook_wanted(SH_SCRIPT_HOOK_PLAYER_ANIM, want_anim_hook);
    return (g_fn_get_view && g_fn_calc_rv && g_fn_present_3p && g_fn_update_3p) ? 1 : 0;
}

#endif /* SH_SCRIPT_PURE */
