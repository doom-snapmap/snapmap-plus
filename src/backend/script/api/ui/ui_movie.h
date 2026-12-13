#ifndef SH_UI_MOVIE_H
#define SH_UI_MOVIE_H
#include "ui_player.h"

typedef struct ui_value {
    int type, pad;
    union { long long integer; double number; const char *string; void *object; };
} ui_value;
typedef ui_value *(*ui_call)(void *, ui_value *, void *, ui_list *);
typedef struct ui_movie_ops {
    void (*ctor)(void *, const char *, void *, int);
    void (*dtor)(void *);
    void (*activate)(void *, int);
    void (*deactivate)(void *);
    void (*render)(void *, void *, int, int);
    unsigned char (*event)(void *, ui_event *);
    void (*global)(void *, const char *, ui_value *);
    void (*object)(void *);
    void *(*function)(ui_value *);
    void (*string)(ui_value *, ui_idstr *);
    void (*drop)(ui_idstr *);
    void (*release)(ui_value *);
} ui_movie_ops;
#ifdef SH_SCRIPT_PURE
void sh_ui_movie_test(const ui_movie_ops *test);
void sh_ui_movie_before_root(void *sprite);
#endif
#endif
