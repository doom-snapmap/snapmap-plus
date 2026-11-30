#ifndef SH_EDITOR_SETTINGS_H
#define SH_EDITOR_SETTINGS_H
#include <stddef.h>
#include "settings_tab.h"

struct sh_json_object;

typedef struct sh_editor_setting_entry {
    char *key;           /* "<salt>/<id>" */
    char *salt;
    char *id;
    char *label_tag;     /* "#str_<salt>_<title>" */
    char *help_tag;      /* "#str_<salt>_<description>" */
    char *caption;       /* resolved localized display label */
    char *description;   /* resolved localized help text (empty when none) */
    char *group;         /* optional group caption */
    char *asset_kind;    /* optional asset/decl kind hint */
    int map_scope;       /* 1 = map, 0 = editor */
    sh_setting_type type;
    sh_setting_range range;
    sh_setting_option *options;
    size_t option_count;
    sh_setting_value default_value;
    sh_setting_value value;
} sh_editor_setting_entry;

typedef struct sh_editor_setting_list {
    sh_editor_setting_entry *items;
    size_t count;
    size_t capacity;
} sh_editor_setting_list;

void sh_editor_settings_prepare(void);
int sh_editor_settings_register(void);
void sh_editor_settings_after_close(void);

/* Validate an editor.settings JSON object supporting bool, int, float, string,
 * enum, vec3, color, and decl/asset definitions (omitted "type" defaults to bool). */
int sh_editor_settings_validate_schema(const char *settings_json, char *cause, size_t cap);

void sh_editor_setting_list_free(sh_editor_setting_list *list);
int sh_editor_settings_collect_typed(int map_scope, sh_editor_setting_list *out);
char *sh_editor_settings_snapshot_json(int map_scope, size_t *out_len);
int sh_editor_settings_apply_typed(int map_scope, const struct sh_json_object *changes);
int sh_editor_settings_get_typed(const char *salt, const char *id, sh_setting_type type,
                                 const sh_setting_range *range,
                                 const sh_setting_option *options, size_t option_count,
                                 const sh_setting_value *default_value, sh_setting_value *out);
#endif
