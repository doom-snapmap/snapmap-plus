/* sdk_logic_node.h -- Snapmap+ `type logic_node` SDK compiler.
 * Compiles a declarative multi-pin typed logic node specification into:
 *   - an idSnapMapLogic_Relay-derived entityDef carrying `sh_node_type` and typed `sh_props` defaults
 *   - unlimited generated input pin entityDefs (`snapmaps/action/logic/fire`) and sedefs (`action/input_base`)
 *   - unlimited generated output pin entityDefs (`snapmaps/listener/logic/logic_fired`) and sedefs (`listener/output_base`)
 *   - a Toybox row sedef (`logic/relay`) wiring the generated input/output pin sedefs and string tags
 *   - a JSON schema document describing all typed properties for the WebView Inspector
 * Pure C; no engine dependency. */
#ifndef SNAPMAP_PLUS_SDK_LOGIC_NODE_H
#define SNAPMAP_PLUS_SDK_LOGIC_NODE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum sh_ln_prop_type {
    SH_LN_PROP_FLOAT = 0,
    SH_LN_PROP_INT,
    SH_LN_PROP_BOOL,
    SH_LN_PROP_STRING,
    SH_LN_PROP_ENUM,
    SH_LN_PROP_VEC3,
    SH_LN_PROP_COLOR,
    SH_LN_PROP_DECL
} sh_ln_prop_type;

typedef struct sh_ln_pin {
    char  name[64];         /* author pin identifier, e.g. "open" */
    char  label[128];       /* human label, e.g. "Open Gate" */
    char  str_key[96];      /* string key without "#str_" prefix */
    char  desc_key[96];     /* description string key without "#str_" prefix */
    char  def_name[128];    /* registered entityDef logical name */
    char  sedef_name[128];  /* registered snapEditorEntityDef logical name */
    char *def_text;         /* malloc'd entityDef decl text */
    char *sedef_text;       /* malloc'd snapEditorEntityDef decl text */
} sh_ln_pin;

typedef struct sh_ln_prop {
    char            name[64];
    char            label[128];
    char            description[256];
    sh_ln_prop_type type;
    int             has_min;
    int             has_max;
    double          min_val;
    double          max_val;
    double          def_num;       /* float / int */
    int             def_bool;      /* bool */
    double          def_vec[4];    /* vec3 (3) / color (4) */
    char           *def_str;       /* string / enum / decl (malloc'd) */
    char          **options;       /* enum options (malloc'd strings) */
    size_t          noptions;
} sh_ln_prop;

typedef struct sh_ln_string {
    char  key[96];          /* without "#str_" prefix */
    char *text;             /* malloc'd English text */
} sh_ln_string;

typedef struct sh_logic_node_result {
    char          node_type[160];   /* logical decl name, e.g. "mods/<salt>/logic/boss_gate" */
    char          label[128];
    char          description[512];
    char          category[128];
    char          icon[192];
    char          row_sedef_name[128];
    char         *entity_def_text;  /* compiled entityDef text (malloc'd) */
    size_t        entity_def_len;
    char         *row_sedef_text;   /* compiled Toybox row sedef text (malloc'd) */
    char         *schema_json;      /* JSON schema for WebView Inspector (malloc'd) */
    sh_ln_pin    *inputs;
    size_t        ninputs;
    sh_ln_pin    *outputs;
    size_t        noutputs;
    sh_ln_prop   *props;
    size_t        nprops;
    sh_ln_string *strings;
    size_t        nstrings;
} sh_logic_node_result;

/* Compile one `type logic_node` decl into `out` (returns SH_LOOK_SAME if not `type logic_node`,
 * SH_LOOK_CHANGED on success, SH_LOOK_MISTAKE with `why`, or SH_LOOK_OOM).
 * If `register_decls` is non-zero, registers all generated pin/row decls via sh_modprog_register_decl
 * and updates the in-memory runtime metadata registry. */
int  sh_sdk_logic_node_build(const char *path, const char *text, size_t len, int register_decls,
                             sh_logic_node_result *out, char *why, size_t why_len, char **needs);
void sh_sdk_logic_node_register_runtime(const sh_logic_node_result *res);
void sh_sdk_logic_node_free(sh_logic_node_result *res);

/* Entry point used by sdk.c (`sh_sdk_compile` / `sh_sdk_build_compile`).
 * Returns SH_LOOK_SAME / SH_LOOK_CHANGED / SH_LOOK_MISTAKE / SH_LOOK_OOM. */
int  sh_sdk_logic_node_compile(const char *path, const char *text, size_t len, char **out, size_t *out_len,
                               char *why, size_t why_len, char **needs);

/* Runtime metadata queries populated by compiled `type logic_node` decls.
 * Lookup by registered pin entityDef name (case-insensitive). Returns 1 if found. */
int  sh_sdk_logic_node_find_input_pin(const char *def_name, char *node_type_out, size_t nt_cap,
                                      char *pin_name_out, size_t pn_cap);
int  sh_sdk_logic_node_find_output_pin(const char *def_name, char *node_type_out, size_t nt_cap,
                                       char *pin_name_out, size_t pn_cap);

/* Return a malloc'd copy of the JSON schema for `node_type` (case-insensitive), or NULL if unknown. */
char *sh_sdk_logic_node_schema_dup(const char *node_type);

/* Serialize all registered logic_node schemas as a JSON object { "<node_type>": <schema>, ... }.
 * Caller frees the returned buffer. */
char *sh_sdk_logic_node_all_schemas_json(void);

/* Clear the in-memory pin/schema registry (for tests / reset). */
void sh_sdk_logic_node_registry_reset(void);

/* Register a single pin or node schema from another SDK archetype compiler (e.g. sdk_frontier). */
void sh_sdk_logic_node_add_runtime_pin(const char *def_name, const char *node_type,
                                       const char *pin_name, int is_output);
void sh_sdk_logic_node_set_runtime_schema(const char *node_type, const char *json);

#ifdef __cplusplus
}
#endif

#endif /* SNAPMAP_PLUS_SDK_LOGIC_NODE_H */
