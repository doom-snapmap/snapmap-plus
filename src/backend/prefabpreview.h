/* Asynchronous cooked-geometry previews for the Prefab Details viewport: installed resources are resolved and
 * positions, normals and indices decoded into a bounded neutral mesh for WebView2. Textures, skeletons and
 * animation are not decoded; an md6 model is drawn in its bind pose, and models above PP_PREVIEW_TRIANGLES are clustered. */
#ifndef BACKEND_PREFABPREVIEW_H
#define BACKEND_PREFABPREVIEW_H

#include <stddef.h>
#include <stdint.h>

#define SH_PREFAB_MESH_MAGIC   0x314D5053u /* little-endian bytes "SPM1" */
#define SH_PREFAB_MESH_VERSION 1u
#define SH_PREFAB_MESH_OK      1u

#pragma pack(push, 1)
typedef struct sh_prefab_mesh_blob_header {
    uint32_t magic;
    uint16_t version;
    uint16_t status;
    uint32_t generation;
    uint32_t name_bytes;
    uint32_t vertex_count;
    uint32_t index_count;
    float bounds[6];
    uint32_t vertex_stride;
    uint32_t reserved;
} sh_prefab_mesh_blob_header;
#pragma pack(pop)

/* Vertex payload immediately after the padded UTF-8 name: XYZ float32 + packed normal XYZW bytes. */
#define SH_PREFAB_MESH_VERTEX_STRIDE 16u

#ifndef SH_PREFAB_DEFAULT_MODEL
#define SH_PREFAB_DEFAULT_MODEL 0x1
#define SH_PREFAB_DEFAULT_SCALE 0x2
#define SH_PREFAB_DEFAULT_EDITOR 0x4 /* model is the palette row's renderInfo.renderModelName */
#define SH_PREFAB_DEFAULT_SIZE  0x8 /* out_scale[3..5] holds that row's renderInfo.size */
#endif

/* Starts one bounded worker. Resource indexes and payloads remain lazy until the first request. */
int sh_prefabpreview_install(void);

/* Queue one model for a prefab generation. A new generation atomically discards stale queued/completed
 * work. An empty model name performs only that reset/cancellation. Duplicate queued requests are ignored. */
int sh_prefabpreview_request(unsigned long generation, const char *model_name);

/* File-only fallback for inherited preview geometry. It follows installed snapEditorEntityDef /
 * entityDef inheritance and spawnerEntityPair.entityStatic links, which expose the pickup model that
 * a SnapMap spawner represents even though the spawner decl itself has no render model. */
int sh_prefabpreview_resolve_model(const char *inherit_name, char *out_model, size_t out_capacity);

/* Resolve the model plus the inherited renderModelInfo.scale defaults that the saved prefab stores
 * only as a sparse override. Returns SH_PREFAB_DEFAULT_* bits; out_scale always starts at {1,1,1}.
 * Derived decl components win over base components, including semantic pickup entityStatic links. */
int sh_prefabpreview_resolve_defaults(const char *inherit_name, char *out_model,
                                      size_t out_capacity, float out_scale[3]);

/* 1 when the name is a model the decoder can draw: an .lwo, a .bmodel, or an .md6 (an md6Def that
 * names a cooked .md6mesh). */
int sh_prefabpreview_is_mesh_name(const char *name);

/* File fallback for the model the editor draws for a palette row: renderInfo.renderModelName and renderInfo.size
 * from the installed snapEditorEntityDef `sedef_name` and its inherits (derived wins; the row's own name, never an
 * attachment's). Returns SH_PREFAB_DEFAULT_MODEL and/or SH_PREFAB_DEFAULT_SIZE. */
int sh_prefabpreview_editor_model(const char *sedef_name, char *out_model, size_t out_capacity,
                                  float out_size[3]);

/* 1 when the name is a palette module model (maps/modules/palettes/<palette>/<module>.bmodel, the merged model the
 * Blueprint palette draws for a module, in module space). Such a request is decoded with up to 1.2 million source
 * triangles clustered to at most 40000 on the worker, and its finished blob is cached (16 MB) for the next request. */
int sh_prefabpreview_is_module_model(const char *name);

/* Derived module geometry the installed archives do not hold as such (a Grid Room, a mod module's stand-in): fills
 * *out (malloc-owned) for a palette module model name it claims and returns 1, returns -1 for a claimed name it
 * cannot serve, 0 for any other name. Set once at install, before the first request; called on the worker. */
typedef int (*sh_prefabpreview_source_fn)(const char *name, unsigned char **out, size_t *out_len);
void sh_prefabpreview_set_module_source(sh_prefabpreview_source_fn fn);

/* Take the oldest finished mesh blob, as owned interface text (sh_iface_text_free) in *out, and
 * return its byte count; 0 (and NULL) when none is ready. */
int sh_prefabpreview_take(void **out);

#endif /* BACKEND_PREFABPREVIEW_H */
