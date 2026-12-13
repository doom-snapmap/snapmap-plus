#pragma once
#include "../render/script_api_combat.h"

typedef struct twitch_row { const char *decl; float limit, scale; } twitch_row;
typedef struct twitch_profile {
    void *owner;
    float *weight;
    float base;
    size_t count;
    twitch_row rows[];
} twitch_profile;
typedef int (*sh_ai_store_twitch)(sh_script_handle, twitch_profile *, float *);
void sh_ai_combat_register(const sh_script_combat_engine *engine, sh_ai_store_twitch store);
