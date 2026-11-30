/* The Snapmap+ tab of the native Settings / Properties panel (editor state 5): a third category where features
 * register groups of rows, each with a map-owned draft that native Apply commits and Cancel / Revert discards. If the
 * category cannot be installed the rows go at the end of category 0. */
#ifndef SH_SETTINGS_TAB_H
#define SH_SETTINGS_TAB_H
#include <stddef.h>
#include "signatures.h"

#define SH_SETTINGS_TAB_TITLE     "SNAPMAP+ MOD SETTINGS"

typedef enum sh_setting_type {
    SH_SETTING_BOOL = 0,
    SH_SETTING_INT,
    SH_SETTING_FLOAT,
    SH_SETTING_STRING,
    SH_SETTING_ENUM,
    SH_SETTING_VEC3,
    SH_SETTING_COLOR,
    SH_SETTING_DECL
} sh_setting_type;

typedef struct sh_setting_vec3 {
    double x, y, z;
} sh_setting_vec3;

typedef struct sh_setting_color {
    double r, g, b, a;
} sh_setting_color;

typedef struct sh_setting_option {
    char *value;
    char *label;
} sh_setting_option;

typedef struct sh_setting_range {
    int has_min;
    int has_max;
    int has_step;
    double min;
    double max;
    double step;
} sh_setting_range;

typedef struct sh_setting_value {
    sh_setting_type type;
    int b;
    long long i;
    double f;
    char *s;
    sh_setting_vec3 v3;
    sh_setting_color col;
} sh_setting_value;

/* Pure typed-setting helpers shared by map_settings, editor_settings, and tests. */
int sh_setting_type_parse(const char *name, sh_setting_type *out);
const char *sh_setting_type_name(sh_setting_type type);
void sh_setting_value_init(sh_setting_value *v, sh_setting_type type);
void sh_setting_value_free(sh_setting_value *v);
int sh_setting_value_copy(sh_setting_value *dst, const sh_setting_value *src);
int sh_setting_value_equal(const sh_setting_value *a, const sh_setting_value *b);
int sh_setting_value_clamp(sh_setting_value *v, const sh_setting_range *range);
int sh_setting_value_parse_json(sh_setting_type type, const char *json, size_t len,
                                const sh_setting_range *range,
                                const sh_setting_option *options, size_t option_count,
                                sh_setting_value *out);
char *sh_setting_value_to_json(const sh_setting_value *v, size_t *out_len);
int sh_setting_validate_json_value(sh_setting_type type, const char *json, size_t len,
                                   const sh_setting_range *range,
                                   const sh_setting_option *options, size_t option_count);
int sh_setting_parse_options_json(const char *json, size_t len,
                                  sh_setting_option **out_options, size_t *out_count);
void sh_setting_free_options(sh_setting_option *options, size_t count);


typedef enum sh_settings_tab_mode {
    SH_SETTINGS_TAB_OFF = 0,     /* panel hooks unavailable */
    SH_SETTINGS_TAB_GROUP_END,   /* groups appended to category 0 */
    SH_SETTINGS_TAB_CATEGORY     /* groups in their own third category */
} sh_settings_tab_mode;

typedef struct sh_settings_rows sh_settings_rows;   /* valid only during populate */

typedef struct sh_settings_bool {
    const char *name;        /* native row name (shown as the row text) */
    const char *label;       /* "#str_..." label id */
    const char *help;        /* "#str_..." help id */
} sh_settings_bool;

/* Populate callback: add this group's rows in display order. */
typedef void (*sh_settings_populate_fn)(sh_settings_rows *rows, void *user);

typedef struct sh_settings_group {
    const char *title;       /* group name for logs; not drawn (optional) */
    /* Settings opened for this editable map: load the draft and base values.
     * Return 0 to hide the group for this session. Optional. */
    int  (*begin)(void *user, void *editor, void *map);
    sh_settings_populate_fn populate;
    /* Native Apply with a changed draft: store it in the map. Return 1 on
     * success; the tab then copies each draft row to its base. Optional. */
    int  (*commit)(void *user, void *map);
    /* Settings closed. Optional. */
    void (*end)(void *user);
    void *user;
} sh_settings_group;

/* Groups own their drafts and base values for the lifetime of the native toggle rows. */
int sh_settings_tab_add_bool(sh_settings_rows *rows, const sh_settings_bool *row,
                             int *draft, int *base);

/* Register before the panel is first opened; groups keep registration order.
 * The descriptor is copied. Returns 0 when full or invalid. */
int sh_settings_tab_register_group(const sh_settings_group *group);
/* Install byte checks over a Populate call site: 1 when it is an E8 whose target holds the 16-byte dirty prefix
 * (target returned), and 1 when it is an E8 to the given SettingsPanelClear. */
int sh_settings_tab_check_dirty(uintptr_t call, uintptr_t *target);
int sh_settings_tab_check_clear(uintptr_t call, uintptr_t clear);
int sh_settings_tab_install(const sig_result *results, size_t count);

/* Pure helpers shared with the tests. */
int sh_settings_tab_wrap(int category, int delta, int count);
#endif
