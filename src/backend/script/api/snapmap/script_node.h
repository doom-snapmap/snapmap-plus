/* script_node.h -- the Script node, where a mod's scripts meet SnapMap logic: a generated Toybox row (entityDef
 * mods/<salt>/script inheriting the stock Relay) whose wired Fire input posts SH_SCRIPT_EV_INPUT (text = the
 * node's name) and whose snapmap.node(name):fire() raises On Fired. vars.get and vars.set access the map's variables. */
/* Engine, build 13954591 (VK / GL): Relay DoAction 0x140A0C430 / 0x140A0B630, FireOutput(entity, 8, activator)
 * 0x140A09AD0 / 0x140A08CC0, variable-changed(logic manager, type, index) 0x140891C60 / 0x140890BA0. Everything
 * runs on the main thread; SH_SCRIPT_PURE builds the engine-free parts. */
#ifndef SH_SCRIPT_NODE_H
#define SH_SCRIPT_NODE_H

#include <stddef.h>
#include <stdint.h>
#include "../../../../third_party/lua/lua.h"
#include "../../script_handles.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SH_SCRIPT_NODE_LEAF        "script"                 /* mods/<salt>/script */
#define SH_SCRIPT_NODE_DEF_PARENT  "snapmaps/logic/relay"   /* the stock Relay entityDef */
#define SH_SCRIPT_NODE_ROW_PARENT  "logic/relay"            /* the stock Relay row */
#define SH_SCRIPT_NODE_FIRED       8                        /* SNAP_EVENT_LOGIC_FIRED */
#define SH_SCRIPT_NODE_FIRST       64                       /* snapmap.node():fire() first asks for this many; the list grows */

/* Variable types, as the engine numbers them (snapVarType_t). */
#define SH_SCRIPT_VAR_INTEGER 0
#define SH_SCRIPT_VAR_NUMBER  1
#define SH_SCRIPT_VAR_BOOLEAN 2
#define SH_SCRIPT_VAR_COLOR   3
#define SH_SCRIPT_VAR_STRING  4
#define SH_SCRIPT_VAR_PLAYER  5
#define SH_SCRIPT_VAR_TEAM    6
#define SH_SCRIPT_VAR_CACHED  7
#define SH_SCRIPT_VAR_EVENT   8
#define SH_SCRIPT_VAR_PERSIST 9

/* 1 when the script text registers an input: a call on.input( outside
 * comments and strings (spaces allowed around the dot). Pure. */
int sh_script_node_registers_input(const char *text, size_t len);

/* 1 when `name` (any case, either separator) is mods/<salt>/script, with the
 * salt copied into salt_out. Pure. */
int sh_script_node_is_def(const char *name, char *salt_out, size_t cap);

/* 1 when an entity's entityDef chain holds a Script node: a placed node's entityDef inherits mods/<salt>/script,
 * so every name in the chain is asked. `names` is the chain as the spawn hook reads it; the text form is the
 * chain a script handle records, one name per line. Pure. */
int sh_script_node_in_chain(const char *const *names, int count);
int sh_script_node_in_chain_text(const char *chain);

/* 1 when `request` (a served path, any case, either separator) is one of the
 * two files the row generates for `salt`: an author's own file there would
 * collide with the row, so the builder refuses it. Pure. */
int sh_script_node_reserved(const char *salt, const char *request);

/* The generated row of one mod: served request paths, decl bodies (CRLF), and the mod's own string keys
 * (<salt>_...) with their English text, which the builder adds to the build's strings. */
#define SH_SCRIPT_NODE_ROW_STRINGS 3
typedef struct sh_script_node_row {
    char  def_path[128];     /* generated/decls/entitydef/mods/<salt>/script.decl */
    char  row_path[128];     /* generated/decls/snapeditorentitydef/mods/<salt>/script.decl */
    char *def_text;
    char *row_text;
    int   nstrings;
    char  string_key[SH_SCRIPT_NODE_ROW_STRINGS][64];
    char *string_text[SH_SCRIPT_NODE_ROW_STRINGS];
} sh_script_node_row;

/* Make the row for `salt`; category_tag is the mod's "#str_..." Toybox category, NULL or "" gives the row its
 * own category named mod_name. Returns 1, or 0 for a bad salt or no memory (out is then empty). Pure. */
int  sh_script_node_row_make(const char *salt, const char *mod_name, const char *category_tag,
                             sh_script_node_row *out);
void sh_script_node_row_free(sh_script_node_row *row);

/* Read from the JSON of the map a Play converts (the idSnapMapEdit given to SnapMapEditToSnapBuild) each Script
 * node's uniqueId and display name and the variable names per type, in list order, replacing the table. Returns
 * 1, or 0 with a reason in err (the table is then empty). Main thread, at the Play gate. Pure. */
int  sh_script_node_map_load(const char *json, size_t len, char *err, size_t err_cap);
void sh_script_node_map_clear(void);

/* The display name of the Script node with this uniqueId, malloc'd (caller frees; "" when unnamed), or NULL
 * when uid is no Script node. */
char *sh_script_node_name_dup(int uid);

/* A variable by name (ASCII case-insensitive): 1 with *type and *index, 0 when the map has none, -1 when two
 * or more carry the name (*type gets the first type, *other the second). */
int  sh_script_node_var_find(const char *name, int *type, int *index, int *other);

/* The uniqueId at the end of an entity's game name ("..._61" -> 61), or -1. */
int  sh_script_node_uid_from_name(const char *game_name);

/* Pure pin-path & decl-text helpers (script_node_row.c):
 *   parse_pin_path: matches "<node_type>/in/<pin>" or "<node_type>/out/<pin>" (either slash, case-insensitive).
 *   decl_key: extracts the unescaped string value of `key = "..."` inside an entityDef decl's `edit` block. */
int  sh_script_node_parse_pin_path(const char *def_name, char *node_type_out, size_t nt_cap,
                                   char *pin_out, size_t pn_cap, int *is_output);
int  sh_script_node_decl_key(const char *decl_text, size_t len, const char *key, char *out, size_t cap);

/* Typed per-instance `sh_props` values (script_api_snapmap_node.c). */
typedef enum sh_node_prop_kind {
    SH_NODE_PROP_INT = 0,
    SH_NODE_PROP_FLOAT,
    SH_NODE_PROP_BOOL,
    SH_NODE_PROP_STRING,
    SH_NODE_PROP_VEC3,
    SH_NODE_PROP_COLOR
} sh_node_prop_kind;

typedef struct sh_node_prop_entry {
    char              name[64];
    sh_node_prop_kind kind;
    long long         i;
    double            n;
    int               b;
    double            v[4];
    char             *s;
} sh_node_prop_entry;

typedef struct sh_node_prop_bag {
    sh_node_prop_entry *items;
    size_t              count;
    size_t              cap;
} sh_node_prop_bag;

void sh_node_prop_bag_free(sh_node_prop_bag *bag);
/* Push an independent Lua table. The caller retains ownership of the bag. */
void sh_script_node_push_props(lua_State *L, const sh_node_prop_bag *bag);
/* Parse/overlay `sh_props = { ... }` from DOOM decl text into `bag`. Returns count parsed (>= 0). */
int  sh_script_node_parse_props_decl(const char *decl_text, size_t len, sh_node_prop_bag *bag);
/* Case-insensitive typed lookups in a property bag. Return 1 if found and compatible, 0 otherwise. */
int  sh_node_prop_get_bool(const sh_node_prop_bag *bag, const char *name, int *out);
int  sh_node_prop_get_int(const sh_node_prop_bag *bag, const char *name, int *out);

/* Engine operations for custom multi-pin logic nodes (tests supply fakes). */
typedef struct sh_script_logic_node_ops {
    void *context;
    /* Fire output pin `output_pin` on `node` with optional `activator` (0 = none). Returns 1 if >=1 listener fired. */
    int (*fire_output)(void *context, sh_script_handle node, const char *output_pin, sh_script_handle activator);
    /* Read parent & instance decl texts (borrowed or static; set *out_parent / *out_inst, optional *out_uid).
     * Returns 1 if entity is live. */
    int (*read_decls)(void *context, sh_script_handle node, const char **out_parent, size_t *out_parent_len,
                      const char **out_inst, size_t *out_inst_len, int *out_uid);
    /* Optional lazy hook installer invoked when the first on.node_input listener registers. */
    void (*want_input_hook)(void *context);
} sh_script_logic_node_ops;

void sh_script_logic_node_set_ops(const sh_script_logic_node_ops *ops);

/* Dispatch a named input pin trigger to all matching on.node_input listeners (notify compose).
 * Returns the number of matching handlers invoked. */
int  sh_script_node_dispatch_input(sh_script_handle node, sh_script_handle activator,
                                   const char *node_type, const char *display_name, const char *input_pin,
                                   const char *parent_decl, size_t parent_len,
                                   const char *inst_decl, size_t inst_len);

/* Mandatory map_end teardown: clears all on.node_input listeners and cached node_props tables. */
void sh_script_node_reset(void);
int  sh_script_node_input_listener_count(void);

/* A variable value; s is a String variable's text, malloc'd (caller frees) in var_get's output and var_set's
 * stored value, the script's own text in var_set's input. */
typedef struct sh_script_node_value {
    int       type;          /* SH_SCRIPT_VAR_* */
    long long i;             /* Integer */
    double    n;             /* Number */
    int       b;             /* Boolean */
    char     *s;
    float     rgba[4];
    int       slot;          /* resource owner, supplied to var_get as well as var_set */
    sh_script_handle cached;
} sh_script_node_value;

/* What the API asks of the engine (script_api_snapmap_node.c; the tests supply fakes). Main thread, inside the tick. */
typedef struct sh_script_node_ops {
    void *context;
    int (*nodes)(void *context, int mod, sh_script_handle *out, int cap);   /* mod's Script node handles; count */
    int (*node_uid)(void *context, sh_script_handle node);                  /* uniqueId from the game name, or -1 */
    int (*fire)(void *context, sh_script_handle node, sh_script_handle activator);   /* FireOutput; 1 if it ran */
    int (*var_count)(void *context, int type);       /* values held, or -1 when the map's logic is not running */
    int (*var_get)(void *context, int type, int index, sh_script_node_value *out);
    /* stores *in as the stock actions do (clamped), notifies on change; 1 with the stored value */
    int (*var_set)(void *context, int type, int index, const sh_script_node_value *in,
                   sh_script_node_value *stored);
    int (*event)(void *context, int index, sh_script_handle activator);
    int (*player_slot)(void *context, sh_script_handle player);
    void (*reset)(void *context);
} sh_script_node_ops;
void sh_script_node_set_ops(const sh_script_node_ops *ops);

/* Post SH_SCRIPT_EV_INPUT, with the node's name, for the Script node `node` of hooks mod slot `mod` activated
 * by `activator` (0 for none); uid is its uniqueId (-1 unknown). Returns sh_script_queue_post's result. Any thread. */
int  sh_script_node_post_input(int mod, sh_script_handle node, sh_script_handle activator, int uid);

/* Add snapmap.node(name), a node's calls and the vars namespace to every state opened later (the rows of
 * src/sdk/api/snapmap/node.json). Returns 1; call once, before the first map. */
int  sh_script_node_api_register(void);

/* The C functions behind them, for the tests. */
int  sh_script_node_lua_node(lua_State *L);
int  sh_script_node_lua_vars_get(lua_State *L);
int  sh_script_node_lua_vars_set(lua_State *L);

#include "../../../signatures.h"
#include "../../script_hooks.h"

/* The node signatures' indexes: NodeFireOutput, NodeVarChanged. The Relay DoAction signature is ScriptRelayDoAction;
 * its SH_SCRIPT_RELAY_STOLEN-byte detour window is compared before the hook is committed. */
enum sh_script_node_sig { SH_SCRIPT_NODE_SIG_FIRE_OUTPUT, SH_SCRIPT_NODE_SIG_VAR_CHANGED, SH_SCRIPT_NODE_SIG_COUNT };
extern const uint8_t SH_SCRIPT_NODE_RELAY_PROLOGUE[SH_SCRIPT_RELAY_STOLEN];

#ifndef SH_SCRIPT_PURE
/* Boot: resolve FireOutput, the variable-changed notification, the Relay DoAction and idStr assignment from
 * the shared results, verify the Relay prologue, register the API and supply the engine operations; commits
 * nothing. Returns 1 when the Script node works on this executable, else 0 with one log line. Main thread. */
int  sh_script_node_install(const sig_result *results, size_t count, const uint8_t *module_base);

/* The Play gate of a map (main thread, in the build of the Play's level, before its spawns): read
 * the map's names and entity sh_props from its JSON and, when install_hooks is non-zero, commit
 * the Relay/Logic_Fire detours once per session. json may be NULL when the map could not be written. */
void sh_script_node_play_begin(const char *json, size_t len);
void sh_script_node_play_begin_ex(const char *json, size_t len, int install_hooks);

/* Read an entity's merged sh_props bag (parent decl defaults < instance decl < map JSON by uniqueId).
 * Caller frees `out` with sh_node_prop_bag_free. Returns 1 if at least one property was found. */
int  sh_script_node_entity_props(void *entity, sh_node_prop_bag *out);
int  sh_script_node_fire_output(void *ent, int event, void *activator);
#endif

#ifdef __cplusplus
}
#endif
#endif
