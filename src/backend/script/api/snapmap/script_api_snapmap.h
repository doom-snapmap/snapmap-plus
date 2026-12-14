/* script_api_snapmap.h -- Universal SnapMap Action interception
 * (on.before_snapmap_action), Timeline playback control (play/stop/pause/resume/
 * seek/elapsed), and Encounter Manager linking (link_encounter) for Pillar 10.
 * Pure half builds standalone under SH_SCRIPT_PURE.
 *
 * Entity methods:
 *   e:link_encounter(encounter)    -> bool (idAI2::LinkToEncounter)
 *   e:timeline_play([activator])   -> bool
 *   e:timeline_stop()              -> bool
 *   e:timeline_pause()             -> bool
 *   e:timeline_resume()            -> bool
 *   e:timeline_seek(ms)            -> bool
 *   e:timeline_elapsed()           -> integer ms (-1 when stopped)
 *
 * Hook:
 *   on.before_snapmap_action(key, fn(action, activator, info))
 *     info = { def = ..., class = ... }
 *     Return false to suppress the SnapMap action's native execution.
 */
#ifndef SH_SCRIPT_API_SNAPMAP_H
#define SH_SCRIPT_API_SNAPMAP_H

#include <stddef.h>
#include <stdint.h>
#include "../../../signatures.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct sh_script_snapmap_engine {
    int (*link_encounter)(void *ai, void *encounter);
    int (*timeline_play)(void *ent, void *activator);
    int (*timeline_stop)(void *ent);
    int (*timeline_pause)(void *ent);
    int (*timeline_resume)(void *ent);
    int (*timeline_seek)(void *ent, int ms);
    int (*timeline_elapsed)(void *ent);
    int (*wired)(void *action, const char *def, void *target);
    void (*add_target)(void *action, void *target);
    void (*action_slot)(void *action, void *activator);
} sh_script_snapmap_engine;

int sh_script_snapmap_pin(const char *pin, char *def, size_t cap);
void sh_script_snapmap_wire(void *listener, void *activator);
void sh_script_snapmap_set_engine(const sh_script_snapmap_engine *engine);
void sh_script_snapmap_register(void);
void sh_script_snapmap_reset(void);

/* Pure dispatch helper (unit-testable): returns 0 if suppressed, 1 to run. */
int  sh_script_snapmap_action_check(uint32_t action_sid, uint32_t activator_sid,
                                    const char *def_name, const char *class_name,
                                    const char *text);

#ifndef SH_SCRIPT_PURE
int sh_script_snapmap_matches(void *entity, const char *def);
int sh_script_snapmap_install(const uint8_t *module_base);
#endif

#define SH_SM_RUN_ACTION_STOLEN  15u
#define SH_SM_LOGIC_FIRE_STOLEN  16u
#define SH_SM_TL_UPDATE_STOLEN   15u

/* idTarget_Timeline layout on build 13954591 (VK & GL identical). */
#define SH_TL_COMP_OFF         0xC88u
#define SH_TL_TRACKS_DATA_OFF  0x10u
#define SH_TL_TRACKS_COUNT_OFF 0x18u
#define SH_TL_TRACK_STRIDE     0x70u
#define SH_TL_TRACK_EVS_OFF    0x50u
#define SH_TL_TRACK_EV_CNT_OFF 0x58u
#define SH_TL_EVENT_STRIDE     0xD0u
#define SH_TL_NEXT_IDX_OFF     0x30u
#define SH_TL_START_TIME_OFF   0x48u

#ifdef __cplusplus
}
#endif

#endif /* SH_SCRIPT_API_SNAPMAP_H */
