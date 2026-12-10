/* script_api_camera.h -- Camera override (on.camera / CalculateRenderView),
 * local 3rd-person body presentation (drawviewer / viewID=0), 3P animation
 * override (on.player_anim), 1P hands visibility, and SnapMap/Cinematic camera
 * switching (SetControl / ReleaseControl / ResetControl / FadeTo / Letterbox). */
#ifndef SH_SCRIPT_API_CAMERA_H
#define SH_SCRIPT_API_CAMERA_H

#include <stddef.h>
#include <stdint.h>
#include "../../../signatures.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct sh_script_camera_engine {
    void *(*third_person_body)(void *player);
    int   (*set_fp_hands)(void *player, int enable);
    int   (*set_camera)(void *player, void *cam_ent);
    int   (*release_camera)(void *player, void *cam_ent);
    int   (*reset_camera)(void *player);
    int   (*fade_screen)(void *player, float dur_sec, const float from_rgba[4], const float to_rgba[4], float hold_sec);
    int   (*fade_letterbox)(void *player, float dur_sec, float from_ratio, float to_ratio);
} sh_script_camera_engine;

typedef struct sh_camera_snapshot {
    float origin[3];
    float axis[9];
    float fov_x;
    float fov_y;
    int   valid;
} sh_camera_snapshot;

void sh_script_camera_set_engine(const sh_script_camera_engine *engine);
void sh_script_camera_register(void);
void sh_script_camera_reset(void);
int  sh_script_camera_snapshot(sh_camera_snapshot *out);

#ifndef SH_SCRIPT_PURE
int  sh_script_camera_install(const uint8_t *module_base);
int sh_script_camera_want_view(void);
void *sh_script_camera_first_person_player(void);
#endif

enum sh_camera_sig {
    SH_CAM_SIG_CALC_RENDER_VIEW,
    SH_CAM_SIG_SET_FOV,
    SH_CAM_SIG_PRESENT_3P_BODY,
    SH_CAM_SIG_ANIM_PRESENT,
    SH_CAM_SIG_UPDATE_3P_ANIM,
    SH_CAM_SIG_ENABLE_FP_HANDS,
    SH_CAM_SIG_SET_CONTROL,
    SH_CAM_SIG_RELEASE_CONTROL,
    SH_CAM_SIG_RESET_CONTROL,
    SH_CAM_SIG_FADE_TO,
    SH_CAM_SIG_FADE_LETTERBOX,
    SH_CAM_SIG_COUNT
};
extern const sig_entry SH_CAMERA_SIGNATURES[];

/* Verified build 13954591 detour windows (both renderers). */
#define SH_CAM_CALC_RV_STOLEN       16
#define SH_CAM_CALC_RV_RIP_LOAD     9
#define SH_CAM_PRESENT_3P_STOLEN    14
#define SH_CAM_UPDATE_3P_STOLEN     18

/* Verified build 13954591 idRenderView offsets (both renderers). */
#define SH_RV_VIEW_ID_OFF           0x64u
#define SH_RV_FOV_X_OFF             0x70u
#define SH_RV_FOV_Y_OFF             0x74u
#define SH_RV_ORIGIN_OFF            0xC0u
#define SH_RV_AXIS_OFF              0xCCu

#ifdef __cplusplus
}
#endif

#endif /* SH_SCRIPT_API_CAMERA_H */
