/* Owned HUD values. No borrowed engine strings cross a frame boundary. */
#ifndef SH_SCRIPT_HUD_STATE_H
#define SH_SCRIPT_HUD_STATE_H
#include <stdint.h>
struct lua_State;

typedef struct sh_hud_powerup {
    char decl[256];
    char name[256];
    char icon[256];
    int is_powerup;
    int remaining_ms;
    float duration_ms;
    float fraction;
    int indefinite;
    int paused;
} sh_hud_powerup;

typedef struct sh_hud_keys_by_color {
    int red;
    int green;
    int blue;
    int yellow;
    int gray;
} sh_hud_keys_by_color;

typedef struct sh_hud_security {
    int blue;
    int red;
    int yellow;
    int automap;
    int show;
} sh_hud_security;

typedef struct sh_hud_passes {
    sh_hud_keys_by_color cards;
    sh_hud_keys_by_color skulls;
    int classic_flags;
    sh_hud_security security;
} sh_hud_passes;

typedef struct sh_hud_equipment {
    int available;
    char decl[256];
    char name[256];
    char icon[256];
    char quick_icon[256];
    int charges;
    int max_charges;
    float progress;
    int ready;
} sh_hud_equipment;

typedef struct sh_hud_channel {
    float warning;
    float damage;
} sh_hud_channel;

typedef struct sh_hud_channels {
    sh_hud_channel fire;
    sh_hud_channel radiation;
    sh_hud_channel lava;
    sh_hud_channel bio;
    sh_hud_channel xenon;
} sh_hud_channels;

typedef struct sh_hud_hazards {
    int active;
    char active_type[32];
    float warning;
    float damage;
    sh_hud_channels channels;
} sh_hud_hazards;

typedef struct sh_hud_damage {
    int seq;
    float hp_loss;
    float armor_loss;
    int ouch;
    int blocked;
    int self_damage;
    int has_yaw;
    float yaw_deg;
    int age_ms;
    float alpha;
} sh_hud_damage;

typedef struct sh_hud_hit_confirm {
    int active;
    int critical;
    int weakspot;
    int headshot;
    int age_ms;
    float alpha;
} sh_hud_hit_confirm;

typedef struct sh_hud_vitals {
    float health;
    float max_health;
    float armor;
    float max_armor;
    int alive;
    int sprinting;
    float stamina;
    int stamina_recharging;
    int jumping;
    int jump_count;
    int max_jumps;
    int gliding;
    float glide_frac;
    int invulnerable;
    int invulnerable_ms;
    int god_mode;
    int infinite_health;
    float attack_held_s;
    int n_powerups;
    sh_hud_powerup powerups[10];
    sh_hud_passes keys;
    sh_hud_equipment equipment;
    sh_hud_hazards hazards;
    int n_damage_indicators;
    sh_hud_damage damage_indicators[32];
    sh_hud_hit_confirm hit_confirm;
} sh_hud_vitals;

typedef struct sh_hud_slot {
    int slot;
    char decl[256];
    char icon[256];
    int count;
    int uses_ammo;
    int low;
    int empty;
    int owned;
    int equipped;
} sh_hud_slot;

typedef struct sh_hud_wedge {
    int index;
    char decl[256];
    char icon[256];
    int ammo;
    int owned;
    int active;
    int selected;
} sh_hud_wedge;

typedef struct sh_hud_wheel {
    int open;
    int page;
    int hovered_index;
    char hovered_decl[256];
    int n_wedges;
    sh_hud_wedge wedges[8];
} sh_hud_wheel;

typedef struct sh_hud_pool {
    int count;
    int max;
    int owned;
} sh_hud_pool;

typedef struct sh_hud_ammo {
    char decl[256];
    char label[256];
    int count;
    int max;
} sh_hud_ammo;

typedef struct sh_hud_ammo_pools {
    sh_hud_pool bullets;
    sh_hud_pool shells;
    sh_hud_pool rockets;
    sh_hud_pool cells;
    sh_hud_pool bfg;
    sh_hud_pool fuel;
    int n_list;
    sh_hud_ammo list[128];
} sh_hud_ammo_pools;

typedef struct sh_hud_weapon {
    char decl[256];
    char title[512];
    char icon[256];
    int count;
    int max;
    int low;
    int uses_ammo;
    int insufficient;
    int empty;
    int no_reserve;
    int infinite;
    int reloading;
    float zoom;
    float spread;
    int hostile_target;
    int lock_target;
    float lock_frac;
    float heat;
    float cooling_frac;
    float charge_frac;
    int gauge_count;
    int gauge_max;
    int special_mask;
    char mod_decl[256];
    char mod_name[256];
    char mod_icon[256];
    int n_slots;
    sh_hud_slot slots[16];
    sh_hud_wheel wheel;
    sh_hud_ammo_pools ammo_pools;
} sh_hud_weapon;

typedef struct sh_hud_corner {
    int active;
    int kind;
    char kind_name[32];
    char label[256];
    char value[256];
    float numeric;
    int has_numeric;
    float color[4];
} sh_hud_corner;

typedef struct sh_hud_corners {
    sh_hud_corner top_left;
    sh_hud_corner top_right;
    sh_hud_corner bottom;
} sh_hud_corners;

typedef struct sh_hud_countdown {
    int active;
    char kind[32];
    int remaining_ms;
} sh_hud_countdown;

typedef struct sh_hud_match {
    char state[32];
    int play_time_ms;
    int par_time_ms;
    int waiting;
    int over_par;
    sh_hud_corners corners;
    sh_hud_countdown countdown;
} sh_hud_match;

typedef struct sh_hud_objective {
    int id;
    char mode[32];
    char text[512];
    char sub_text[512];
    int icon;
    char icon_material[256];
    float color[4];
    int has_bar;
    float progress;
    float current;
    int has_current;
    float goal;
    int has_goal;
    int remaining_ms;
    int has_remaining_ms;
    char formatted_value[256];
    int center_bar;
} sh_hud_objective;

typedef struct sh_hud_main {
    int active;
    int id;
    char title[512];
    char sub_text[512];
    int sub_count;
} sh_hud_main;

typedef struct sh_hud_sub {
    int id;
    char text[512];
    int current;
    int goal;
    float progress;
    int completed;
} sh_hud_sub;

typedef struct sh_hud_capture {
    int active;
    int contested;
    float progress;
    int owner_team;
    int capturing_team;
} sh_hud_capture;

typedef struct sh_hud_objectives {
    int n_items;
    sh_hud_objective items[64];
    sh_hud_main main;
    int n_subs;
    sh_hud_sub subs[64];
    sh_hud_capture capture;
} sh_hud_objectives;

typedef struct sh_hud_poi {
    int id;
    float x;
    float y;
    float z;
    int icon;
    char icon_material[256];
    char label[256];
    float color[4];
    float distance_m;
    int show_distance;
    int show_offscreen;
    int visible_only;
    int show_compass;
    int occluded;
    int has_occluded;
    float alpha;
} sh_hud_poi;

typedef struct sh_hud_speaker {
    int entity_index;
    char kind[32];
    char label[256];
    char emblem[256];
    char sound[256];
    char subtitle[512];
    int is_global;
    int elapsed_ms;
} sh_hud_speaker;

typedef struct sh_hud_voice_comm {
    int active;
    char speaker[256];
    int face;
    char sound[256];
} sh_hud_voice_comm;

typedef struct sh_hud_popup {
    int active;
    char message[512];
    int elapsed_ms;
    int remaining_ms;
    int duration_ms;
} sh_hud_popup;

typedef struct sh_hud_transmission {
    int active;
    char speaker[256];
    int face;
    char face_name[32];
    char message[512];
    int incoming_intro;
    int encrypted;
    char decryption_mode[32];
    int elapsed_ms;
    int remaining_ms;
    int duration_ms;
} sh_hud_transmission;

typedef struct sh_hud_codex_banner {
    int active;
    char header[512];
    char title[512];
    char subtitle[512];
    char image[256];
    int remaining_ms;
    int modal_open;
} sh_hud_codex_banner;

typedef struct sh_hud_callout {
    int active;
    char header[512];
    char subheader[512];
    char text[512];
    float color[4];
    int remaining_ms;
} sh_hud_callout;

typedef struct sh_hud_ticker {
    char text[512];
    int remaining_ms;
    int self;
} sh_hud_ticker;

typedef struct sh_hud_pickup {
    char text[512];
    char item_decl[256];
    char icon[256];
    int amount;
    int age_ms;
} sh_hud_pickup;

typedef struct sh_hud_kill {
    char victim[256];
    int points;
    int xp;
    int age_ms;
} sh_hud_kill;

typedef struct sh_hud_comms {
    int n_speakers;
    sh_hud_speaker speakers[32];
    sh_hud_voice_comm voice_comm;
    sh_hud_popup popup;
    sh_hud_transmission transmission;
    sh_hud_codex_banner codex_banner;
    sh_hud_callout callout;
    int n_ticker;
    sh_hud_ticker ticker[32];
    int n_pickups;
    sh_hud_pickup pickups[16];
    int n_kills;
    sh_hud_kill kills[6];
} sh_hud_comms;

typedef struct sh_hud_state {
    int frame;
    uint32_t stock_elements; /* unmasked producer snapshot, internal */
    int time_ms;
    sh_hud_vitals vitals;
    sh_hud_weapon stock_weapon;
    sh_hud_match match;
    sh_hud_objectives objectives;
    int n_pois;
    sh_hud_poi pois[48];
    sh_hud_comms comms;
} sh_hud_state;


typedef struct sh_hud_event {
    char kind[32];
    int time_ms, show_type, is_weapon, flash_ms;
    uint32_t type_mask;
    char decl[256];
    union {
        sh_hud_damage damage;
        sh_hud_hit_confirm hit;
        sh_hud_kill kill;
        sh_hud_pickup pickup;
        sh_hud_speaker speaker;
        sh_hud_popup popup;
        sh_hud_transmission transmission;
        sh_hud_codex_banner codex;
        sh_hud_callout callout;
    };
} sh_hud_event;

typedef struct sh_hud_hit_scope {
    struct sh_hud_hit_scope *parent;
    uint32_t spawn;
    long generation;
    double before[2], nested[2];
    sh_hud_damage damage;
} sh_hud_hit_scope;

void sh_hud_hit_begin(sh_hud_hit_scope *scope, void *victim, void *attacker, void *inflictor);
void sh_hud_hit_end(sh_hud_hit_scope *scope, void *victim, int success);
void sh_hud_push_config(struct lua_State *L);
int sh_hud_push_state(struct lua_State *L);
void sh_hud_push_layers(struct lua_State *L);
long sh_hud_generation(void);
void sh_hud_enqueue(const sh_hud_event *event, uint32_t spawn, long epoch);
void sh_hud_publish(const sh_hud_state *state, uint32_t spawn, long epoch);
void sh_hud_state_reset(void);
void sh_hud_begin_paint(void);
const sh_hud_state *sh_hud_current(void);
int sh_hud_kit_present(void);
int sh_hud_local_spawn(uint32_t *spawn);
#ifdef SH_SCRIPT_PURE
void sh_script_hud_set_test_state(const sh_hud_state *state);
void sh_script_hud_push_test_event(const sh_hud_event *event);
#else
void sh_hud_sample(void *hud, void *work, uint32_t spawn, uint32_t elements, uint32_t special);
void sh_hud_observe(const uint8_t *base);
int sh_hud_observing(void);
#endif
#endif
