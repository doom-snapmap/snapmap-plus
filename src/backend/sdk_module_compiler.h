#pragma once
#include <stdint.h>
#include <stddef.h>
typedef struct {
    float p[3][3];
} sh_module_tri;
typedef struct {
    float b[6];
    int dir;
} sh_module_box;
typedef struct {
    unsigned char *data;
    size_t len, cap;
    int failed;
} sh_module_bytes;
struct sh_mb_bundle;
struct mpj;
int sh_module_metadata(struct mpj *doc, const char *key, const char *body, size_t len);
int sh_module_restore(struct sh_mb_bundle *, const struct mpj *);
void sh_module_compile(struct sh_mb_bundle *, const wchar_t *root);
int sh_module_sound_valid(const unsigned char *, size_t);
int sh_module_ambient_valid(const unsigned char *, size_t);
int sh_module_collision_valid(const unsigned char *, size_t, unsigned mask);
int sh_module_collision(sh_module_bytes *, const sh_module_tri *, size_t, int floor);
int sh_module_sound(sh_module_bytes *, const sh_module_box *, int);
int sh_module_ambient(sh_module_bytes *, const float *);
int sh_module_aas(sh_module_bytes *, const sh_module_tri *, size_t, const sh_module_box *, int, int);
int sh_module_model(const unsigned char *, size_t, sh_module_tri **, size_t *, float *);
int sh_module_binary_path(const char *request);
