#ifndef SH_PLAYER_HUD_H
#define SH_PLAYER_HUD_H
#include "modfont.h"

typedef struct sh_hud_choice {
    char key[SH_HUD_KEY_CAP], tag[SH_HUD_KEY_CAP+16], salt[17];
    char *name, *material;
    float size;
    sh_custom_font *font;
} sh_hud_choice;

typedef struct sh_hud_list {
    sh_hud_choice *items;
    size_t count;
} sh_hud_list;

typedef struct sh_player_hud_config {
    sh_hud_keys keys;
    const char *material;
    float size;
} sh_player_hud_config;

void sh_player_hud_catalog(sh_hud_list lists[HUD_KINDS], int active);
void sh_player_hud_free(sh_hud_list lists[HUD_KINDS]);
char *sh_player_hud_schemas(char *schemas);
void sh_player_hud_install(void);
int sh_player_hud_play(const char *json, size_t len);
int sh_player_hud_running(void);
void sh_player_hud_frame(void);
void sh_player_hud_map_end(void);
int sh_player_hud_pin(const char *name);
int sh_player_hud_input(int pin, void *activator, const char *keys[HUD_KINDS]);
void sh_player_hud_spawn(void *player);
void sh_player_hud_output(int uid, void *player);
const sh_player_hud_config *sh_player_hud_local(void);
sh_custom_font *sh_player_hud_font(const char *key);
void sh_player_hud_send(int peer, unsigned slot, uint32_t id, const sh_hud_keys *keys);
int sh_player_hud_start_tick(void);
#endif
