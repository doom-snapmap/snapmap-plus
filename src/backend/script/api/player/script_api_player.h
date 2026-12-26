/* script_api_player.h -- Player Input (on.before_player_input / FilterUserCmd),
 * Player Physics & Movement (on.player_move / Evaluate + MovePlayer),
 * native 3D WaterMove swimming, impulses, gravity, and movement modes
 * for the DOOM 2016 Engine API (build 13954591, Vulkan and OpenGL).
 *
 * Lua hooks:
 *   on.before_player_input(key, fn(player, cmd))
 *   on.player_move(key, fn(player, move)) -> true skips default stock MovePlayer
 *
 * Lua player methods:
 *   ply:add_impulse(vec)                       -> bool
 *   ply:set_gravity(vec | scale)               -> bool
 *   ply:gravity([vec | scale])                 -> vec, scale (or bool when setting)
 *   ply:water_level()                          -> number (0..1)
 *   ply:set_water_level(level)                 -> bool (>0.425 triggers native WaterMove)
 *   ply:move_type()                            -> string
 *   ply:set_move_type(mode)                    -> bool
 *   ply:is_crouching()                         -> bool
 *   ply:is_on_ground()                         -> bool
 *   ply:view_angles()                          -> {pitch, yaw, roll}
 *   ply:set_view_angles(pitch, yaw, [roll])    -> bool
 *   ply:view_kick()                            -> {pitch, yaw, roll, fov}
 *   ply:set_view_kick({pitch, yaw, roll, fov}) -> bool
 *   ply:play_third_person_anim(anim [, opts])  -> bool
 *   ply:stop_third_person_anim([blend_out])    -> bool
 *   ply:third_person_anim_state()              -> table|nil
 *   ply:set_body_yaw(yaw_deg)                  -> bool
 *   ply:clear_body_yaw()                       -> bool
 */
#ifndef SH_SCRIPT_API_PLAYER_H
#define SH_SCRIPT_API_PLAYER_H

#include <stddef.h>
#include <stdint.h>
#include "../../../signatures.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct sh_player_3p_anim_opts {
    const char *anim;          /* MD6 alias / anim name (may be NULL when has_alias_id is 1) */
    uint16_t    alias_id;      /* numeric alias handle when has_alias_id is 1 */
    int         has_alias_id;  /* 1 when caller passed an integer alias */
    float       blend_in;      /* blend-in duration in seconds (default 0.067s ~= 4 frames at 60Hz) */
    float       rate;          /* playback rate scale (default 1.0f) */
    int         loop;          /* 0 = one-shot, 1 = loop */
    int         duration_ms;   /* -1 = natural clip length; >=0 explicit duration in ms */
    int         root_motion;   /* 1 = drive player motion via ApplyThirdPersonAnimDeltas */
    int         has_yaw;       /* 1 = apply decoupled body yaw for this clip */
    float       yaw_deg;       /* decoupled body yaw in degrees */
    uint32_t    flags;         /* extra thirdPersonFlags bits */
} sh_player_3p_anim_opts;

typedef struct sh_player_3p_anim_state {
    int      playing;          /* 1 while a 3P clip is active */
    double   elapsed;          /* elapsed seconds since playback start */
    double   duration;         /* total clip duration in seconds (0 when unknown/looping) */
    int      root_motion;      /* 1 when native root-motion delta driving is active */
    int      has_yaw;          /* 1 when body yaw is decoupled from camera view yaw */
    float    yaw_deg;          /* active decoupled body yaw in degrees */
    char     anim[128];        /* active scripted clip/alias name, or "" */
} sh_player_3p_anim_state;

typedef struct sh_demon_become_opts {
    int   has_health;
    float health;
    int   has_duration;
    float duration;
    int   has_camera_distance;
    float camera_distance;
    int   has_fov;
    float fov;
    int   spawn_state;
} sh_demon_become_opts;

struct sh_skin_list;
typedef struct sh_script_player_engine {
    int (*add_impulse)(void *player, const float impulse[3], int body, const float *point);
    int (*set_velocity)(void *player, const float vel[3]);
    int (*get_velocity)(void *player, float out[3]);
    int (*set_gravity_vec)(void *player, const float g[3]);
    int (*set_gravity_scale)(void *player, float scale);
    int (*get_gravity)(void *player, float vec_out[3], float *scale_out);
    int (*get_water_level)(void *player, float *out);
    int (*set_water_level)(void *player, float level);
    int (*get_move_type)(void *player, int *out);
    /* The game works the movement mode out again on every movement update; noclip is the one input to that a
     * script holds. */
    int (*set_noclip)(void *player, int on);
    int (*is_crouching)(void *player, int *out);
    int (*is_on_ground)(void *player, int *out);
    int (*get_view_angles)(void *player, float out[3]);
    /* Native 3P clip playback, root-motion & decoupled body yaw (Phase 4 P1). */
    int (*play_3p_anim)(void *player, const sh_player_3p_anim_opts *opts);
    int (*stop_3p_anim)(void *player, float blend_out_sec);
    int (*get_3p_anim_state)(void *player, sh_player_3p_anim_state *out);
    int (*set_body_yaw)(void *player, float yaw_deg);
    int (*clear_body_yaw)(void *player);
    void (*reset_3p)(void);
    /* Native idPlayer::weaponKickComponent offsets (camera + 1P hands + real bullet aim). */
    int (*set_view_kick)(void *player, int active, float pitch, float yaw, float roll, float fov);
    int (*get_view_kick)(void *player, float out[4]);
    void (*reset_view_kick)(void);
    /* Physical local keyboard query (1 when virtual key `vk` is held on the active foreground game window). */
    int (*key_down)(int vk);
    int (*invulnerability)(void *player, int *enabled, int *end_ms);
    int (*set_invulnerability)(void *player, float seconds, int enabled, int end_ms);
    const char *(*skin_current)(void *);
    int (*skin_apply)(void *, const char *, const char *);
    const struct sh_skin_list *(*skin_available)(void);
    void *(*become_demon)(void *player, const char *entity_def, const sh_demon_become_opts *opts);
    int   (*revert_demon)(void *player);
    void *(*demon_entity)(void *player);
    void *(*demon_owner)(void *demon);
    int   (*set_demon_camera)(void *demon, float distance, int duration_ms, int has_fov, float fov, int fov_ms);
    int   (*set_root_motion)(void *demon, float power);
    int   (*play_torso_anim)(void *demon, const char *anim, int blend_ms, int additive);
    int   (*set_view_angles)(void *player, const float ang[3]);
} sh_script_player_engine;

void sh_script_player_observe_attack(void (*observer)(void *, int));
int sh_script_player_observe_move_command(void (*observer)(void *, int));
int sh_script_player_ground_speed(void *player, int *ground, float *speed);
int sh_script_player_crouch_state(void *player, int *value);
void sh_script_player_set_engine(const sh_script_player_engine *engine);
typedef struct sh_player_event {
    void *player, *other;
    const char *item, *action;
    int count, first, flag_a, flag_b;
    void *sync;
} sh_player_event;
int sh_script_player_event(int kind, const sh_player_event *event);
int sh_script_player_throw_event(void *player, const char *item, int indexed_count, int before);

void sh_script_player_register(void);
void sh_script_player_reset(void);
void sh_script_player_3p_reset(void);
void sh_script_player_kick_reset(void);

/* Pure helpers for 3P body facing math and blend-frame conversion (testable). */
int  sh_script_player_blend_frames(double blend_sec);
void sh_script_player_yaw_axis(float yaw_deg, float axis_out[9]);
void sh_script_player_yaw_quat(float yaw_deg, float quat_out[4]);

/* Button name <-> usercmdButton_t bitmask conversion (pure, testable). */
uint32_t sh_script_player_button_bit(const char *name);
int      sh_script_player_key_vk(const char *name);
int      sh_script_player_move_type_id(const char *name);
const char *sh_script_player_move_type_name(int id);
/* Pure dispatch helper for on.before_player_input(player, cmd) (also used by FilterUserCmd detour). */
void     sh_script_player_dispatch_ucmd(uint64_t ply_h, int *forward, int *right, int *up,
                                        uint32_t *buttons, int *inhibited);
/* Samples local physical modifier keys on a co-op client and sends an edge update to the host when changed. */
void     sh_script_player_sync_client_mods(void);

#ifndef SH_SCRIPT_PURE
int sh_script_player_install(const uint8_t *module_base);
#endif

/* Verified build 13954591 detour windows (both renderers). */
#define SH_PLAYER_FILTER_CMD_STOLEN         15
#define SH_PLAYER_EVAL_STOLEN               18
#define SH_PLAYER_EVAL_RIP_LOAD             11
#define SH_PLAYER_HANDLE_3P_STOLEN          14
#define SH_PLAYER_APPLY_3P_DELTAS_STOLEN    16
#define SH_PLAYER_APPLY_3P_DELTAS_RIP_LOAD  9
#define SH_PLAYER_UPDATE_KICK_STOLEN        18

/* Verified build 13954591 idPlayer::weaponKickComponent fallback offsets (both renderers). */
#define SH_PLAYER_KICK_COMP_OFF             0xCED0u
#define SH_KICK_YAW_REL                     0x188u
#define SH_KICK_PITCH_REL                   0x18Cu
#define SH_KICK_ROLL_REL                    0x190u
#define SH_KICK_FOV_REL                     0x194u

/* Verified build 13954591 idPlayer / idAlignedEntity 3P anim & yaw fallbacks (both renderers). */
#define SH_PLAYER_3P_BODY_OFF               0xD180u
#define SH_PLAYER_MP_PREV_QUAT_OFF          0x45A60u
#define SH_PLAYER_MP_CUR_QUAT_OFF           0x45A70u
#define SH_ALIGNED_CACHED_ANIM_OFF          0x3DB0u
#define SH_ALIGNED_MODEL_DEF_OFF            0x0E90u
#define SH_ALIGNED_BASE_ANIM_OFF            0x5038u
#define SH_ALIGNED_BASE_DURATION_REL        0x04u
#define SH_ALIGNED_BASE_START_TIME_REL      0x24u
#define SH_ALIGNED_3P_FLAGS_OFF             0x5484u
#define SH_ALIGNED_ENABLED_OFF              0x5488u

/* idAlignedEntity::thirdPersonFlags bit definitions (verified from HandleThirdPersonAnim). */
#define SH_3P_FLAG_ALIGN_TO_PLAYER          0x01u
#define SH_3P_FLAG_APPLY_DELTAS             0x02u
#define SH_3P_FLAG_CLIP_TRACE               0x04u
#define SH_3P_FLAG_SKIP_ONE_FRAME           0x08u

/* The engine's pmtype_t values a script may ask for; the names of all twelve are k_move_types. */
#define SH_MOVE_TYPE_NORMAL             0
#define SH_MOVE_TYPE_NOCLIP             4

/* Verified build 13954591 idPhysics_Player offsets (both renderers). The movement type and the view angles are
 * what the player's last movement update put there: it sets both on every pass, the type from the player's state
 * and the angles from the player controller. */
#define SH_PHYS_GRAVITY_VEC_OFF         0x44u
#define SH_PHYS_WATER_LEVEL_OFF         0x94u
#define SH_PHYS_ORIGIN_OFF              0x1AB8u
#define SH_PHYS_VELOCITY_OFF            0x1AC4u
#define SH_PHYS_MOVE_TYPE_OFF           0x1B2Cu
#define SH_PHYS_MOVE_FLAGS_OFF          0x1B30u
#define SH_PHYS_GRAVITY_SCALE_OFF       0x1E2Cu
#define SH_PHYS_VIEW_ANGLES_OFF         0x2040u
#define SH_PHYS_WALKING_OFF             0x2076u

/* Verified build 13954591 usercmd_t layout (0x3C bytes). */
#define SH_UCMD_INHIBITED_OFF           0x05u
#define SH_UCMD_BUTTONS_OFF             0x08u
#define SH_UCMD_FORWARD_OFF             0x0Cu
#define SH_UCMD_RIGHT_OFF               0x0Du
#define SH_UCMD_UP_OFF                  0x0Eu

#ifdef __cplusplus
}
#endif

#endif /* SH_SCRIPT_API_PLAYER_H */
