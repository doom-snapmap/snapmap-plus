/* script_api_weapon.h -- Scripted Weapons (SWEP) hooks, 1P idHands action/anim
 * hooks, ammo reflection, named submesh show/hide, muzzle pose, and weapon
 * variant/mod swap for the DOOM 2016 Engine API (build 13954591, VK & GL).
 *
 * Hooks (0% overhead on stock weapons when no mod registers a hook):
 *   on.weapon_deploy(key, fn(player, weapon_decl))
 *   on.weapon_holster(key, fn(player, old_decl, new_decl)) -> false cancels switch
 *   on.weapon_fire(key, fn(player, weapon_decl, info)) -> false suppresses stock shot
 *
 * Player methods:
 *   ply:active_weapon()                           -> string | nil
 *   ply:has_weapon(def)                           -> bool
 *   ply:weapons()                                 -> table of decl names
 *   ply:give_weapon(def)                          -> bool
 *   ply:take_weapon(def)                          -> bool
 *   ply:select_weapon(def)                        -> bool
 *   ply:has_perk(def)                             -> bool
 *   ply:perk_active(def)                          -> bool
 *   ply:hands_play_action(action_or_anim [,opts]) -> bool
 *   ply:hands_state()                             -> table | nil
 *   ply:weapon_set_submesh(mesh, vis [, slot])    -> bool
 *   ply:weapon_ammo([ammo_name])                  -> count, max_count, reserve
 *   ply:set_weapon_ammo(amount [, ammo_name])     -> bool
 *   ply:swap_weapon_variant(weapon_decl [, opts]) -> bool
 *   ply:weapon_muzzle_pos([slot])                 -> pos, forward
 *   ply:weapon_state()                            -> table | nil
 */
#ifndef SH_SCRIPT_API_WEAPON_H
#define SH_SCRIPT_API_WEAPON_H

#include <stddef.h>
#include <stdint.h>
#include "script_node.h"
#include "../signatures.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 1P model slots matching idHands::ShowHideItemMesh (1=left, 2=right, 3=head)
 * plus 0 for the arms model (idHands::handsRenderModel at +0x2B8). */
#define SH_HANDS_SLOT_HANDS  0
#define SH_HANDS_SLOT_LEFT   1
#define SH_HANDS_SLOT_RIGHT  2
#define SH_HANDS_SLOT_HEAD   3

/* Action request kinds for hands_play_action(). */
#define SH_HANDS_REQ_PENDING_ACTION  0
#define SH_HANDS_REQ_CUSTOM_ANIM     1
#define SH_HANDS_REQ_ANIMWEB_STATE   2
#define SH_HANDS_REQ_CLEAR           3

typedef struct sh_hands_action_req {
    int         kind;               /* SH_HANDS_REQ_* */
    int         action_id;          /* idHands::handsAction_t (0..56) */
    int         custom_anim;        /* idHands::PlayCustomAnim arg 1 */
    int         custom_weapon_anim; /* idHands::PlayCustomAnim arg 2 */
    const char *subweb;             /* idAnimator_AnimWeb::ChangeState subweb */
    const char *state;              /* idAnimator_AnimWeb::ChangeState state */
    int         flags;              /* ChangeState flags (default 0) */
    int         blend_frames;       /* ChangeState blend frames (default -1) */
} sh_hands_action_req;

typedef struct sh_hands_state_info {
    int  state_id;          /* idHands::handsState_t (-1..18) */
    int  pending_action_id; /* idHands::handsAction_t (0..56) */
    char weapon[256];       /* active weapon decl name, or "" */
    char subweb[128];       /* idAnimWebHands active subweb name, or "" */
    char node[128];         /* idAnimWebHands active state name, or "" */
} sh_hands_state_info;

typedef struct sh_weapon_ammo_info {
    int count;     /* current ammo count */
    int max_count; /* max capacity of that ammo item */
    int reserve;   /* reserve pool count (or same as count when single-pool) */
} sh_weapon_ammo_info;

typedef struct sh_weapon_state_info {
    char  weapon[256];      /* active weapon decl name, or "" */
    int   fire_mode;        /* 0 = primary, 1 = secondary */
    int   zoomed;           /* 1 while weapon zoom is active */
    float zoom_fraction;    /* player zoom fraction (0..1) */
    float heat;             /* current weapon heat */
    float heat_glow;        /* weapon heat glow intensity */
    int   overheat_ms;      /* remaining overheat time in ms (>0 means overheated) */
    int   cooling_delay_ms; /* remaining cooling delay in ms */
    float charge;           /* current weapon charge */
    int   charge_state;     /* charge state enum (2 or 3 means charging) */
    float spin_degs;        /* barrel spin angle in degrees */
    float spin_dps;         /* barrel spin rate in degrees per second */
} sh_weapon_state_info;

typedef struct sh_script_weapon_engine {
    int (*active_weapon)(void *player, char *out, size_t cap);
    int (*give_weapon)(void *player, const char *decl_name);
    int (*select_weapon)(void *player, const char *decl_name);
    /* Phase 4 Lane P2: 1P idHands, submesh, ammo, variant swap, muzzle pose. */
    int (*hands_play_action)(void *player, const sh_hands_action_req *req);
    int (*hands_clear_action)(void *player);
    int (*hands_state)(void *player, sh_hands_state_info *out);
    int (*weapon_set_submesh)(void *player, int slot, const char *mesh_name, int visible, int *out_prev);
    int (*weapon_ammo)(void *player, const char *ammo_name, sh_weapon_ammo_info *out);
    int (*set_weapon_ammo)(void *player, const char *ammo_name, int amount);
    int (*swap_weapon_variant)(void *player, const char *decl_name, int instant, int give, int take_old);
    int (*weapon_muzzle_pos)(void *player, int slot, float out_pos[3], float out_fwd[3]);
    int (*weapon_state)(void *player, sh_weapon_state_info *out);
    int (*remove_weapon)(void *player, const char *decl_name, void *decl_ptr);
    int (*has_weapon)(void *player, const char *decl_name);
    int (*weapons)(void *player, char out[][256], int max_weapons);
    int (*set_weapon_ammo_for)(void *player, const char *weapon_decl, const char *ammo_name, int amount);
    int (*has_perk)(void *player, const char *decl_name);
    int (*perk_active)(void *player, const char *decl_name);
    int (*weapon_spin_impulse)(void *player, float dps, float target_degs_delta);
} sh_script_weapon_engine;

void sh_script_weapon_set_engine(const sh_script_weapon_engine *engine);
void sh_script_weapon_register(void);

/* Mandatory map-end teardown: restores every script-toggled 1P submesh override,
 * clears any script-triggered idHands pending action, and drops pending variant
 * take_old removals and deferred post-equip actions so Vanilla Play stays clean. */
void sh_script_weapon_reset(void);

/* Per-frame game-thread flush for deferred variant swap take_old removals and
 * deferred post-equip ammo/submesh/hands-action application. */
void sh_script_weapon_tick(void);
int  sh_script_weapon_queue_take(uint32_t spawn_id, void *old_wep, void *old_decl, const char *old_name);
void sh_script_weapon_cancel_take(uint32_t spawn_id, void *wep, void *decl, const char *name);
int  sh_script_weapon_pending_takes(void);
int  sh_script_weapon_pending_swaps(void);

/* Pure idHands::handsAction_t / handsState_t enum helpers. */
int         sh_hands_parse_action(const char *name);
const char *sh_hands_action_name(int action_id);
const char *sh_hands_state_name(int state_id);

/* Pure dispatch helpers for on.weapon_fire(ply, weapon_decl, info): returns 1 to
 * allow stock firing, 0 if a handler returned false to suppress stock firing. */
int  sh_script_weapon_fire_check(uint64_t ply_h, const char *weapon_decl);
int  sh_script_weapon_fire_check_ex(uint64_t ply_h, const char *weapon_decl, int fire_mode, int is_hologram);
int  sh_script_weapon_is_hologram_fp(const void *fp);
int  sh_script_weapon_fire_mode_of(const void *weapon);

/* Per-player one-shot pickup intro bringup override modes (pure). */
#define SH_INTRO_DEFAULT   0
#define SH_INTRO_FORCE_ON  1
#define SH_INTRO_FORCE_OFF 2

void sh_script_weapon_arm_intro(void *player, const void *weapon_decl, const char *weapon_name, int mode);
void sh_script_weapon_cancel_intro(void *player, const void *weapon_decl, const char *weapon_name);
int  sh_script_weapon_consume_intro(void *player, const void *weapon_decl, const char *weapon_name, int *out_mode);
int  sh_script_weapon_query_intro(void *player, const void *weapon, const void *weapon_decl, const char *weapon_name,
                                  int played_intro, int *out_mode, int *out_first_hit);
void sh_script_weapon_clear_intro_overrides(void);
int  sh_script_weapon_intro_override_count(void);

/* Per-player granted weapon sh_props store (pure; captured on pickup / Give Weapon and
 * propagated across swap_weapon_variant so mod swaps preserve spawner custom properties). */
void                    sh_script_weapon_set_props(uint32_t spawn_id, const char *weapon_decl,
                                                   const sh_node_prop_bag *bag);
void                    sh_script_weapon_copy_props(uint32_t spawn_id, const char *from_decl,
                                                    const char *to_decl);
const sh_node_prop_bag *sh_script_weapon_get_props(uint32_t spawn_id, const char *weapon_decl);
void                    sh_script_weapon_clear_props(void);

#ifndef SH_SCRIPT_PURE
int  sh_script_weapon_install(const uint8_t *module_base);
/* Called at every Play begin (scripted or unscripted) to clear stale intro overrides
 * and lazily install the pickup/GiveWeapon/intro bringup detours. */
void sh_script_weapon_play_begin(void);
#endif

enum sh_weapon_sig {
    SH_WEAP_SIG_SELECT_WEAPON,
    SH_WEAP_SIG_UPDATE_WEAPON,
    SH_WEAP_SIG_INIT_FOR_FIRE,
    SH_WEAP_SIG_HANDS_SET_PENDING_ACTION,
    SH_WEAP_SIG_HANDS_PLAY_CUSTOM_ANIM,
    SH_WEAP_SIG_HANDS_CLEAR_PENDING_ACTION,
    SH_WEAP_SIG_HANDS_GET_STATE,
    SH_WEAP_SIG_HANDS_SELECT_WEAPON,
    SH_WEAP_SIG_HANDS_SHOW_HIDE_ITEM_MESH,
    SH_WEAP_SIG_MODEL_GET_MESH_INDEX,
    SH_WEAP_SIG_HANDS_ITEM_GET_MUZZLE_POS,
    SH_WEAP_SIG_HANDS_WEB_CHANGE_STATE,
    SH_WEAP_SIG_INVENTORY_FIND_BY_DECL,
    SH_WEAP_SIG_INVENTORY_GET_ITEM,
    SH_WEAP_SIG_WEAPON_GET_AMMO_ITEM,
    SH_WEAP_SIG_PLAYER_GET_ZOOM_FRACTION,
    SH_WEAP_SIG_PLAYER_CLEAR_ZOOM,
    SH_WEAP_SIG_HANDS_SHOULD_PLAY_INTRO,
    SH_WEAP_SIG_GIVE_ITEM_DO_ACTION,
    SH_WEAP_SIG_USEABLE_ITEM_GIVE_INV,
    SH_WEAP_SIG_COUNT
};
extern const sig_entry SH_WEAPON_SIGNATURES[];

/* Verified build 13954591 detour windows (both renderers). */
#define SH_WEAP_SELECT_STOLEN            14
#define SH_WEAP_UPDATE_STOLEN            19
#define SH_WEAP_INIT_FOR_FIRE_STOLEN     14
#define SH_WEAP_SHOULD_INTRO_STOLEN      17
#define SH_WEAP_SHOULD_INTRO_CMP_OFF     10
#define SH_WEAP_GIVE_ITEM_STOLEN         16
#define SH_WEAP_USEABLE_GIVE_STOLEN      15

/* Verified build 13954591 struct offsets (identical on Vulkan and OpenGL). */
#define SH_PLAYER_ZOOM_FLAGS_OFF         0x0CE46u
#define SH_PLAYER_HANDS_OFF              0x17078u
#define SH_PLAYER_ZOOM_FRAC_OFF          0x1AAA0u
#define SH_PLAYER_PERK_COMP_OFF          0x45B80u
#define SH_PLAYER_VT_IS_INCAP            0x0178u
#define SH_PLAYER_VT_IS_DEAD             0x06C8u
#define SH_DECL_AMMO_SHARED_POOL_OFF     0x0338u
#define SH_DECL_WEAPON_USE_INTRO_OFF     0x0628u
#define SH_PERK_COMP_AVAIL_LIST_OFF      0x0028u
#define SH_PERK_COMP_AVAIL_NUM_OFF       0x0030u
#define SH_PERK_COMP_ACTIVE_LIST_OFF     0x0058u
#define SH_PERK_COMP_ACTIVE_NUM_OFF      0x0060u
#define SH_PERK_ACTIVE_INFO_STRIDE       0x0010u
#define SH_HANDS_SUBWEB_TABLE_OFF        0x0290u
#define SH_HANDS_SUBWEB_STRIDE           0x00B0u
#define SH_HANDS_SUBWEB_INTRO_NODE_OFF   0x000Cu
#define SH_HANDS_OWNER_OFF               0x02B0u
#define SH_HANDS_MODEL_OFF               0x02B8u
#define SH_HANDS_WEB_OFF                 0x3248u
#define SH_HANDS_WEB_DECL_OFF            0x3558u
#define SH_HANDS_WEB_NODE_OFF            0x36ACu
#define SH_HANDS_DEST_STATE_OFF          0x3B28u
#define SH_HANDS_RIGHT_ITEM_OFF          0x5ED8u
#define SH_HANDS_LEFT_ITEM_OFF           0x92A8u
#define SH_HANDS_HEAD_ITEM_OFF           0xC678u
#define SH_HANDS_PENDING_ACTION_OFF      0x102E0u
#define SH_HANDS_FLAGS_INTRO_OFF         0x10378u
#define SH_HANDS_ITEM_MODEL_OFF          0x0070u
#define SH_MODEL_VISIBLE_MASK_OFF        0x0EE8u
#define SH_WEAPON_SUBWEB_BASE_OFF        0x0204u
#define SH_WEAPON_SUBWEB_MODE_STRIDE     0x0022u
#define SH_WEAPON_SPIN_DEGS_OFF          0x0838u
#define SH_WEAPON_SPIN_DPS_OFF           0x083Cu
#define SH_WEAPON_SPIN_TARGET_DEGS_OFF   0x0840u
#define SH_WEAPON_PLAYER_OWNER_OFF       0x0860u
#define SH_WEAPON_FIRE_MODE_OFF          0x08D4u
#define SH_WEAPON_INIT_FIRE_MODE_OFF     0x08D8u
#define SH_WEAPON_ZOOMED_OFF             0x14A0u
#define SH_WEAPON_HEAT_GLOW_OFF          0x153Cu
#define SH_WEAPON_HEAT_OFF               0x1540u
#define SH_WEAPON_OVERHEAT_MS_OFF        0x1544u
#define SH_WEAPON_COOLING_DELAY_OFF      0x1548u
#define SH_WEAPON_PLAYED_INTRO_OFF       0x1555u
#define SH_WEAPON_CHARGE_STATE_OFF       0x1760u
#define SH_WEAPON_CHARGE_OFF             0x1768u
#define SH_FIREPARMS_HOLOGRAM_OFF        0x01E2u
#define SH_GIVE_ITEM_DECL_OFF            0x0CA8u
#define SH_USEABLE_COMP_OWNER_PTR_OFF    0x0010u
#define SH_USEABLE_COMP_DECL_OFF         0x0030u
#define SH_ENTITY_EVENT_LINKS_OFF        0x0020u

#ifdef __cplusplus
}
#endif

#endif /* SH_SCRIPT_API_WEAPON_H */
