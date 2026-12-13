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
    int         flags;              /* interruptPath_t; legacy Lua name flags */
    int         blend_frames;       /* interruptBlend_t; legacy Lua name blend_frames */
    int         hold_state;         /* request owns the subsequent transition */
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
    int separate_reserve; /* independent storage, even when the two counts match */
} sh_weapon_ammo_info;

typedef void *(*sh_weapon_find_item_fn)(void *inventory, const void *decl);
typedef void *(*sh_weapon_inv_get_item_fn)(void *inventory, int index);
typedef int (*sh_weapon_is_weapon_fn)(void *item);
typedef int (*sh_weapon_is_weapon_decl_fn)(const void *decl);
typedef void *(*sh_weapon_cast_fn)(void *obj);
typedef int (*sh_weapon_clip_size_fn)(void *weapon, int mode);

/* Bound a newly granted weapon's independent clip items to their native effective
 * capacities. A pre-existing weapon or a failed acquisition changes no ammo. */
void sh_weapon_finish_acquisition(void *before, void *weapon, void *inventory,
                                  sh_weapon_find_item_fn find_item, sh_weapon_clip_size_fn clip_size);

typedef void (*sh_weapon_reload_fn)(void *weapon, int mode, void *inventory);
typedef int (*sh_weapon_reload_amount_fn)(void *weapon);
typedef int (*sh_weapon_authored_pair_fn)(const void *weapon_decl, const void *ammo_decl);

/* Exact 0x20-byte layout of idHudWeaponSelectorInfo::weaponData_t (build 13954591, VK & GL). */
typedef struct sh_wheel_slot {
    int32_t     ammo_count;   /* +0x00 */
    uint32_t    pad04;        /* +0x04 */
    const void *weapon_decl;  /* +0x08 */
    const void *master_decl;  /* +0x10 */
    uint8_t     uses_ammo;    /* +0x18 */
    uint8_t     low_ammo;     /* +0x19 */
    uint8_t     out_of_ammo;  /* +0x1a */
    uint8_t     owned;        /* +0x1b */
    uint32_t    pad1c;        /* +0x1c */
} sh_wheel_slot;

/* Pure weapon-wheel helpers (Bug 1: custom weapons on wheel & gamepad QuickFlip). */
int sh_weapon_wheel_alloc_slot(const sh_wheel_slot *slots, int *num_weapons, const void *weapon_decl);
int sh_weapon_wheel_compute_ammo(int uses_ammo, int has_clip, int no_ammo_cache,
                                 int clip_count, int reserve_count,
                                 int low_warn_count, int hide_warnings,
                                 uint8_t *out_low, uint8_t *out_empty);
const void *sh_weapon_wheel_resolve_wedge(const sh_wheel_slot *slots, int num_weapons, int page, int wedge);

/* Pure idAmmoItem::GetMaxCount cap helper (Bug 2: private magazine clip vs reserve stack). */
int sh_weapon_ammo_clip_max_count(void *item, int native_max, void *inventory, int inv_count,
                                  sh_weapon_inv_get_item_fn get_item, sh_weapon_is_weapon_fn is_weapon,
                                  sh_weapon_clip_size_fn clip_size, sh_weapon_authored_pair_fn authored_pair);

typedef struct {
    const void *decl;
    int count, count_specifier, rand_count;
    unsigned char force_count;
    unsigned char pad[3];
} sh_weapon_pickup_entry;

typedef unsigned char (*sh_weapon_pickup_gate_fn)(void *component, void *actor);
int sh_weapon_pickup_alternate(const void *component, void *equipped, void *inventory,
                               sh_weapon_find_item_fn find_item, sh_weapon_clip_size_fn clip_size,
                               sh_weapon_authored_pair_fn same_mod, sh_weapon_pickup_entry *out);
unsigned char sh_weapon_pickup_gate(void *component, void *actor, const sh_weapon_pickup_entry *entry,
                                    sh_weapon_pickup_gate_fn original);
int sh_weapon_pickup_component_valid(const void *component, sh_weapon_is_weapon_decl_fn is_weapon_decl);
int sh_weapon_prepare_select_by_decl(const void *decl, void *inventory, sh_weapon_find_item_fn find_item,
                                     sh_weapon_is_weapon_decl_fn is_weapon_decl,
                                     sh_weapon_cast_fn cast_weapon, sh_weapon_is_weapon_fn is_weapon);

/* At the hands' automatic switch decision, count the active authored magazine
 * and its independent reserve before choosing the native reload action. */
void *sh_weapon_empty_magazine_reserve(void *weapon, void *inventory, sh_weapon_find_item_fn find_item,
                                     sh_weapon_clip_size_fn clip_size, sh_weapon_authored_pair_fn authored_pair);

/* Run the accepted native reload. When both items survive with unchanged counts,
 * complete the transfer only for an independent magazine and ammo from the same mod. */
void sh_weapon_reload_for_mode(void *weapon, int mode, void *inventory, sh_weapon_reload_fn original,
                              sh_weapon_find_item_fn find_item, sh_weapon_clip_size_fn clip_size,
                              sh_weapon_reload_amount_fn reload_amount, sh_weapon_authored_pair_fn authored_pair);

typedef struct sh_weapon_state_info {
    char  weapon[256];      /* active weapon decl name, or "" */
    int   fire_mode;        /* 0 = primary, 1 = secondary */
    int   shot_count;       /* successful native shots in this fire mode, -1 if unavailable */
    int   zoomed;           /* 1 while weapon zoom is active */
    float zoom_fraction;    /* player zoom fraction (0..1) */
    float spread;           /* current weapon spread in degrees, -1 if unavailable */
    float heat;             /* current weapon heat */
    float heat_glow;        /* weapon heat glow intensity */
    int   overheat_ms;      /* remaining overheat time in ms (>0 means overheated) */
    int   cooling_delay_ms; /* remaining cooling delay in ms */
    float charge;           /* current weapon charge */
    int   charge_state;     /* charge state enum (2 or 3 means charging) */
    float spin_degs;        /* barrel spin angle in degrees */
    float spin_dps;         /* barrel spin rate in degrees per second */
} sh_weapon_state_info;

/* The two 28-byte idInterpolate<float, gameTime_t> tracks on each player. */
typedef struct sh_zoom_track {
    int start, duration;
    float inverse, from, to;
    int sampled;
    float value;
} sh_zoom_track;

int sh_weapon_retime_zoom(sh_zoom_track *fov, sh_zoom_track *blend, int now,
                          int enter_ms, int exit_ms);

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
    int (*retime_weapon_zoom)(void *player, int enter_ms, int exit_ms);
    int (*remove_weapon)(void *player, const char *decl_name, void *decl_ptr);
    int (*has_weapon)(void *player, const char *decl_name);
    int (*weapons)(void *player, char out[][256], int max_weapons);
    int (*set_weapon_ammo_for)(void *player, const char *weapon_decl, const char *ammo_name, int amount);
    int (*has_perk)(void *player, const char *decl_name);
    int (*perk_active)(void *player, const char *decl_name);
    int (*weapon_spin_impulse)(void *player, float dps, float target_degs_delta);
    int (*weapon_magazine)(void *player, int *loaded, int *capacity, int *reserve);
    int (*weapon_set_render_parm)(void *player, int slot, const char *parm_name, const float v[4]);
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
int  sh_script_weapon_install_cook_duration(const uint8_t *module_base);
/* Called at every Play begin (scripted or unscripted) to clear stale intro overrides
 * and lazily install the pickup/GiveWeapon/intro bringup detours. */
void sh_script_weapon_play_begin(void);
#endif

/* Reflected idDeclAnimWebNode::idModelInfo (build 13954591, both renderers). */
typedef struct sh_cook_model {
    short index;
    unsigned char reserved[6];
    const char *equation;
    unsigned char tree_fields[16];
    int num_aliases;
    unsigned char rest[28];
} sh_cook_model;
int sh_weapon_cook_model(const sh_cook_model *models, int count, short requested);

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
    SH_WEAP_SIG_GET_CLIP_SIZE,
    SH_WEAP_SIG_RELOAD_FOR_MODE,
    SH_WEAP_SIG_AMMO_PER_RELOAD,
    SH_WEAP_SIG_TRACER_MANAGER_ADD,
    SH_WEAP_SIG_RENDER_TRACER_ADD,
    SH_WEAP_SIG_PICKUP_VTABLE,
    SH_WEAP_SIG_HANDS_CAN_ZOOM,
    SH_WEAP_SIG_PLAYER_SPREAD,
    SH_WEAP_SIG_UPDATE_SPREAD,
    SH_WEAP_SIG_HANDS_SELECT_WEAPON_INSTANTLY,
    SH_WEAP_SIG_PLAYER_ON_WEAPON_SELECTED,
    SH_WEAP_SIG_APPLY_WEAPON_CUSTOMIZATION,
    SH_WEAP_SIG_HANDS_SWITCH_ON_EMPTY,
    SH_WEAP_SIG_HANDS_QUEUE_RELOAD,
    SH_WEAP_SIG_UPDATE_RESERVE_CALL,
    SH_WEAP_SIG_COOK_NODE_LENGTH,
    SH_WEAP_SIG_HANDS_COOK_CALL,
    SH_WEAP_SIG_WEB_SUBWEB_INDEX,
    SH_WEAP_SIG_WEB_STATE_INDEX,
    SH_WEAP_SIG_WEB_NODE_INDEX,
    SH_WEAP_SIG_PLAYER_HUD_UPDATE_INFO,
    SH_WEAP_SIG_WEAPON_SELECT_QUICK_FLIP,
    SH_WEAP_SIG_AMMO_GET_MAX_COUNT,
    SH_WEAP_SIG_LEVEL_STATS_FIND_OR_ADD,
    SH_WEAP_SIG_SELECT_WEAPON_BY_DECL,
    SH_WEAP_SIG_COUNT
};
extern const sig_entry SH_WEAPON_SIGNATURES[];

/* Verified build 13954591 detour windows (both renderers). */
#define SH_WEAP_TRACER_MANAGER_OFF       0x988u
#define SH_WEAP_TRACER_CATCHUP_OFF       0x150u
#define SH_WEAP_TRACER_MANAGER_STOLEN    15
#define SH_WEAP_RENDER_TRACER_STOLEN     14
#define SH_WEAP_RENDER_TRACER_CMP_OFF    4

int sh_weapon_first_person_tracer_owner(const void *manager, const void *weapon,
                                       const void *local_player, const void *first_person_player);
const void *sh_weapon_tracer_scope(const void *hidden_model);
int sh_weapon_submit_tracer_model(const void *model);

/* Names have already passed the owning script's resource-name resolver. */
int sh_weapon_set_tracer_visibility(const char *name, int visible);
int sh_weapon_hides_tracers(const char *name);
void sh_weapon_clear_tracer_visibility(const char *salt);

#define SH_WEAP_UPDATE_SPREAD_STOLEN 14
float sh_weapon_motion_step(float prior, int ticks, int return_ticks, float rate, float threshold,
                            float speed_ratio, int moving, int ground, int full_zoom, int shots, float shot_fraction);
#define SH_WEAP_SPREAD_STOLEN    17
#define SH_WEAP_SPREAD_CMP_OFF   10
typedef struct {
    int start, duration;
    float inverse, from, to;
    int sample;
    float value;
} sh_weapon_spread_curve;
void sh_weapon_spread_return(sh_weapon_spread_curve *kick, float full_range, int full_ticks);
float sh_weapon_spread_value(float result, float base, float kick, float pose_min,
                            float standing_range, float pose_range);

#define SH_WEAP_SELECT_STOLEN            14
#define SH_WEAP_UPDATE_STOLEN            19
#define SH_WEAP_INIT_FOR_FIRE_STOLEN     14
#define SH_WEAP_SHOULD_INTRO_STOLEN      17
#define SH_WEAP_SHOULD_INTRO_CMP_OFF     10
#define SH_WEAP_GIVE_ITEM_STOLEN         16
#define SH_WEAP_USEABLE_GIVE_STOLEN      15
#define SH_WEAP_GET_AMMO_ITEM_STOLEN     15
#define SH_PLAYER_INVENTORY_OFF          0x9900u
#define SH_WEAP_SWITCH_EMPTY_STOLEN      14
#define SH_WEAP_SWITCH_EMPTY_CALL_OFF    9
#define SH_WEAP_RELOAD_STOLEN            15
#define SH_WEAP_HANDS_CAN_ZOOM_STOLEN    16
#define SH_WEAP_APPLY_CUSTOM_STOLEN      15
#define SH_WEAP_HUD_UPDATE_STOLEN        14
#define SH_WEAP_QUICK_FLIP_STOLEN        14
#define SH_WEAP_AMMO_MAX_STOLEN          14
#define SH_WEAP_AMMO_MAX_CALL_OFF        9
#define SH_WEAP_LEVEL_STATS_STOLEN       16
#define SH_WEAP_LEVEL_STATS_RESIZE_OFF   0x98u
#define SH_WEAP_LEVEL_STATS_ENTRY_STRIDE 0x50u
#define SH_WEAP_LEVEL_STATS_MAX_CAP      1024
#define SH_WEAP_SELECT_DECL_STOLEN       15
#define SH_WEAP_SELECT_DECL_CAST_OFF     0x16Bu
#define SH_DECL_STATE_OFF                0x002Cu
#define SH_DECL_STATE_BAD_MASK           0x07u   /* bit 0 failed, bit 1 unloaded, bit 2 MakeDefault */

static __inline int sh_weapon_decode_select_decl_cast(const uint8_t *fn, const uint8_t **out_cast)
{
    uint32_t raw;
    if (!fn || !out_cast || fn[SH_WEAP_SELECT_DECL_CAST_OFF] != 0xE8u) return 0;
    raw = (uint32_t)fn[SH_WEAP_SELECT_DECL_CAST_OFF + 1] |
          ((uint32_t)fn[SH_WEAP_SELECT_DECL_CAST_OFF + 2] << 8) |
          ((uint32_t)fn[SH_WEAP_SELECT_DECL_CAST_OFF + 3] << 16) |
          ((uint32_t)fn[SH_WEAP_SELECT_DECL_CAST_OFF + 4] << 24);
    *out_cast = fn + SH_WEAP_SELECT_DECL_CAST_OFF + 5 + (int32_t)raw;
    return 1;
}

typedef void (*sh_weapon_stats_resize_fn)(void *list);
/* Promote a full idLevelStats weapon list (+0x10) from static inline storage to
 * heap-backed growth via the engine's own Resize helper when weapon_decl is new. */
int sh_weapon_level_stats_prepare_grow(void *level_stats, const void *weapon_decl,
                                       sh_weapon_stats_resize_fn resize_fn);
/* Decode the relative CALL to idList<weaponStat_t>::Resize inside FindOrAddWeaponStat. */
int sh_weapon_decode_level_stats_resize(const uint8_t *fn, const uint8_t **out_resize);
#ifndef SH_SCRIPT_PURE
int sh_script_weapon_install_level_stats_growth(const uint8_t *module_base);
#endif

/* Verified QuickFlip internal call/data offsets (identical in VK 0xC5BD90 and GL 0xC5B680). */
#define SH_WEAP_QF_GET_HANDLER_CALL_OFF  0x1Du
#define SH_WEAP_QF_GET_PLAYER_CALL_OFF   0x3Au
#define SH_WEAP_QF_DEADZONE_LOAD_OFF     0x47u
#define SH_WEAP_QF_GET_WEDGE_CALL_OFF    0x5Bu
#define SH_WEAP_QF_SELECT_DECL_CALL_OFF  0xCEu

int sh_weapon_loop_zoom_allowed(const uint8_t *flags, int dest_state, const char *node,
                                const char *decl_name, int looping, int blended, const char *zoom_state);

/* Verified build 13954591 struct offsets (identical on Vulkan and OpenGL). */
#define SH_PLAYER_PENDING_QUICK_SLOT_OFF 0x0CD40u
#define SH_PLAYER_INSTANT_SWITCH_OFF     0x0CD44u
#define SH_PLAYER_NEXT_WEAP_CHANGE_OFF   0x0CD74u
#define SH_PLAYER_FORCE_INTRO_OFF        0x0CDF6u
#define SH_PLAYER_ZOOM_FLAGS_OFF         0x0CE46u
#define SH_PLAYER_HANDS_OFF              0x17078u
#define SH_PLAYER_HUD_INFO_OFF           0x12EB8u
#define SH_PLAYER_HUD_FLAGS_OFF          0x00340u
#define SH_PLAYER_HUD_OWNER_OFF          0x00658u
#define SH_HUD_WEAPON_SEL_SLOTS_OFF      0x002D0u
#define SH_HUD_WEAPON_SEL_NUM_OFF        0x004D0u
#define SH_HUD_WEAPON_SEL_SHOW_OFF       0x004D8u
#define SH_HUD_WEAPON_SEL_MAX            16
#define SH_MENU_WEAPON_SEL_PAGE_OFF      0x00260u
#define SH_INV_ITEM_PENDING_DROP_OFF     0x00044u
#define SH_AMMO_ITEM_OWNER_PTR_OFF       0x00080u
#define SH_DECL_WEAPON_NO_CACHE_OFF      0x004B9u
#define SH_DECL_WEAPON_HIDE_WARN_OFF     0x004BAu
#define SH_DECL_WEAPON_SELECTABLE_OFF    0x0063Du
#define SH_DECL_AMMO_LOW_WARN_OFF        0x004C0u
#define SH_WEAPON_VT_IS_INFINITE_AMMO    0x003D8u
#define SH_WEAPON_VT_USES_AMMO           0x003E8u
#define SH_PLAYER_ZOOM_FRAC_OFF          0x1AAA0u
#define SH_PLAYER_PERK_COMP_OFF          0x45B80u
#define SH_PLAYER_VT_IS_INCAP            0x0178u
#define SH_PLAYER_VT_IS_DEAD             0x06C8u
/* (weapon, player): stamps the select time and puts the weapon back in fire mode 0. */
#define SH_WEAPON_VT_ON_SELECT           0x0270u
/* (weapon, fire mode 0 or 1) -> the ammo item the weapon holds for that mode. The next slot, 0x3F8, holds the same
 * function in every weapon class. */
#define SH_WEAPON_VT_AMMO_ITEM           0x03F0u
/* (weapon, zoomed): sets bit 0 of SH_WEAPON_ZOOMED_OFF. */
#define SH_WEAPON_VT_SET_ZOOMED          0x04F0u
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
#define SH_WEAPON_RELOAD_STATES_OFF      0x0900u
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
