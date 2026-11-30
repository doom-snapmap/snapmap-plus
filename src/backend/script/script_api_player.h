/* script_api_player.h -- Player Input (on.player_input / FilterUserCmd),
 * Player Physics & Movement (on.player_move / Evaluate + MovePlayer),
 * native 3D WaterMove swimming, impulses, gravity, and movement modes
 * for the DOOM 2016 Engine API (build 13954591, Vulkan and OpenGL).
 *
 * Lua hooks:
 *   on.player_input(key, fn(player, cmd))
 *   on.player_move(key, fn(player, move)) -> true skips default stock MovePlayer
 *
 * Lua player methods:
 *   ply:add_impulse(vec)                 -> bool
 *   ply:set_gravity(vec | scale)         -> bool
 *   ply:gravity([vec | scale])           -> vec, scale (or bool when setting)
 *   ply:water_level()                    -> number (0..1)
 *   ply:set_water_level(level)           -> bool (>0.425 triggers native WaterMove)
 *   ply:move_type()                      -> string
 *   ply:set_move_type(mode)              -> bool
 *   ply:is_crouching()                   -> bool
 *   ply:is_on_ground()                   -> bool
 *   ply:view_angles()                    -> {pitch, yaw, roll}
 *   ply:set_view_angles(pitch, yaw, [roll]) -> bool
 */
#ifndef SH_SCRIPT_API_PLAYER_H
#define SH_SCRIPT_API_PLAYER_H

#include <stddef.h>
#include <stdint.h>
#include "../signatures.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct sh_script_player_engine {
    int (*add_impulse)(void *player, const float impulse[3]);
    int (*set_velocity)(void *player, const float vel[3]);
    int (*get_velocity)(void *player, float out[3]);
    int (*set_gravity_vec)(void *player, const float g[3]);
    int (*set_gravity_scale)(void *player, float scale);
    int (*get_gravity)(void *player, float vec_out[3], float *scale_out);
    int (*get_water_level)(void *player, float *out);
    int (*set_water_level)(void *player, float level);
    int (*get_move_type)(void *player, int *out);
    int (*set_move_type)(void *player, int mode);
    int (*is_crouching)(void *player, int *out);
    int (*is_on_ground)(void *player, int *out);
    int (*get_view_angles)(void *player, float out[3]);
    int (*set_view_angles)(void *player, const float ang[3]);
} sh_script_player_engine;

void sh_script_player_set_engine(const sh_script_player_engine *engine);
void sh_script_player_register(void);
void sh_script_player_reset(void);

/* Button name <-> usercmdButton_t bitmask conversion (pure, testable). */
uint32_t sh_script_player_button_bit(const char *name);
int      sh_script_player_move_type_id(const char *name);
const char *sh_script_player_move_type_name(int id);
/* Pure dispatch helper for on.player_input(player, cmd) (also used by FilterUserCmd detour). */
void     sh_script_player_dispatch_ucmd(uint64_t ply_h, int *forward, int *right, int *up,
                                        uint32_t *buttons, int *inhibited);

#ifndef SH_SCRIPT_PURE
int sh_script_player_install(const uint8_t *module_base);
#endif

enum sh_player_sig {
    SH_PLAYER_SIG_FILTER_USERCMD,
    SH_PLAYER_SIG_PHYSICS_EVALUATE,
    SH_PLAYER_SIG_SET_LIN_VEL,
    SH_PLAYER_SIG_SET_GRAVITY,
    SH_PLAYER_SIG_APPLY_IMPULSE,
    SH_PLAYER_SIG_COUNT
};
extern const sig_entry SH_PLAYER_SIGNATURES[];

/* Verified build 13954591 detour windows (both renderers). */
#define SH_PLAYER_FILTER_CMD_STOLEN     15
#define SH_PLAYER_EVAL_STOLEN           18
#define SH_PLAYER_EVAL_RIP_LOAD         11

/* Verified build 13954591 idPhysics_Player offsets (both renderers). */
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
