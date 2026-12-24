#ifndef SH_PLAYER_SKIN_H
#define SH_PLAYER_SKIN_H
#include <stdint.h>
#include "player_skin_def.h"

#define SH_SKIN_SLOTS 4
typedef struct sh_skin {
    char key[SH_SKIN_KEY_CAP], tag[SH_SKIN_KEY_CAP + 16], salt[17];
    char *name, *hands, *body;
    int mesh, fallback;
} sh_skin;

typedef struct sh_skin_list {
    sh_skin *items;
    size_t count;
} sh_skin_list;

void sh_skin_list_free(sh_skin_list *list);
void sh_skin_list_read(sh_skin_list *list, int active);
int sh_skin_find(const sh_skin_list *list, const char *key, const char *salt);
char *sh_skin_schemas(char *schemas);
int sh_skin_pin(const char *def);
void sh_skin_map_end(void);
int sh_skin_play(const char *json, size_t len);
int sh_skin_running(void);
void sh_skin_frame(void);
int sh_skin_install(const uint8_t *base);
void sh_skin_spawn(void *player);
void sh_skin_spawn_output(int uid, void *player);
int sh_skin_apply(void *player, const char *key, const char *salt);
const char *sh_skin_current(void *player);
int sh_skin_input(int pin, void *activator, const char *key);
int sh_skin_is_hands(const char *model);
const sh_skin_list *sh_skin_available(void);
void sh_skin_receive(int peer, unsigned slot, uint32_t id, const char *key);
int sh_skin_client(void);
int sh_skin_send(int peer, unsigned slot, uint32_t id, const char *key);
int sh_skin_watch_respawn(void);
#endif
