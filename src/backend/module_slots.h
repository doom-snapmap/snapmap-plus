#pragma once
#include "mp_json.h"
typedef int (*sh_module_count_fn)(const char *name, void *ctx);
typedef mpj *(*sh_module_generate_fn)(const mpj *instance, void *ctx);
int sh_module_slots_prefix(const int *counts, int n, int *keys);
int sh_module_slots_caps(const void *record, const void *palette);
int sh_module_slots_check(const mpj *map, sh_module_count_fn resolve, void *ctx, int *repair);
int sh_module_slots_prepare(const char *json, size_t len, sh_module_count_fn resolve, sh_module_generate_fn generate,
                            void *ctx, char **fixed);
int sh_module_map_preflight(const char *json);
