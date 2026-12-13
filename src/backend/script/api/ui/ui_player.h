#ifndef SH_UI_PLAYER_H
#define SH_UI_PLAYER_H
#include "script_ui.h"

/* Reflected scriptHUDElement_t. The engine can move the array on every
 * insertion or removal, so no public handle ever stores an element pointer. */
typedef struct ui_idstr {
    void *vtable;
    int length, pad;
    const char *data;
    unsigned capacity;
    char local[20];
} ui_idstr;

typedef struct ui_element {
    ui_idstr name;
    float xy[2], color[4];
    unsigned char visible;
    void *material;
    float uv[4], size[2];
    ui_idstr text;
    int alignment;
    float scale;
} ui_element;

typedef struct ui_list {
    void *data;
    int count, capacity;
    uint64_t flags;
} ui_list;

typedef struct ui_notice {
    int kind, coexist, replace_kind, delay;
    unsigned char multiple, replace;
    ui_list labels, numbers, strings;
} ui_notice;

typedef struct ui_motor {
    unsigned char active, pad[3];
    float origin[3];
    int start, duration;
    void *decl;
    float strengths[4];
    int ticks[4];
} ui_motor;

typedef struct ui_player_ops {
    void (*make)(ui_idstr *, const char *);
    void (*assign)(ui_idstr *, const char *);
    void (*drop)(ui_idstr *);
    int (*create)(void *, ui_idstr *);
    int (*destroy)(void *, ui_idstr *);
    void (*layout)(void *, int, int);
    void (*notify)(void *, ui_notice *);
    int (*visible)(void);
    void (*rumble)(void *, void *, float *, int);
    void (*raw)(void *, float, int, float, int, float, int, float, int, float *, int);
    void (*stop)(void *, void *);
    const char *(*enum_name)(const char *, long long);
    int (*enum_value)(const char *, const char *, long long *);
} ui_player_ops;
#ifdef SH_SCRIPT_PURE
void sh_ui_player_test(const ui_player_ops *ops);
#endif
#endif
