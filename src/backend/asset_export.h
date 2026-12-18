/* Asset Workbench export: writes installed DOOM 2016 assets to disk under their canonical names, raw (the exact
 * patched archive bytes) or converted (glTF 2.0 .glb, Wavefront .obj + .mtl, PNG, PCM16 WAV, UTF-8 .decl). Runs on
 * a frontend worker thread behind the ext 41 `assets` slot (SH_ASSETS_EXPORT, SH_ASSETS_EXPORT_FOLDER); it reads
 * the installed archives and writes only under the path the player chose in a Windows dialog.
 *
 * The decoders stay where they live: each stage file lends the exporter one entry point below, so the exporter
 * holds writers only (glTF, OBJ, WAV framing, file and path handling) and no second copy of any codec. */
#ifndef BACKEND_ASSET_EXPORT_H
#define BACKEND_ASSET_EXPORT_H

#include <stddef.h>
#include <stdint.h>
#include "asset_inspect.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- The slot's two export operations (asset_inspect.c routes them here) ---- */

/* SH_ASSETS_EXPORT: call->kind/name name one listed asset, call->action the format ("raw", "png", "channels",
 * "glb", "obj", "wav", "wav_all", "decl"), call->args {"path": the chosen file (single-file formats) or folder
 * (channels, obj, wav_all), "variant"?: n}. Writes and returns {"ok":true,"format","path","files":[...]}, or 0
 * with one plain sentence. */
int sh_asset_export_one(const sh_assets_call *call, sh_text_buf *out, char *why, size_t why_cap);

/* SH_ASSETS_EXPORT_FOLDER: call->kind is the category kind (with at most one source flag), call->name the folder
 * prefix inside the category ("" for all of it), call->action "converted" or "raw", call->args {"dir": the chosen
 * folder, "start"?: n, "count"?: n}. Exports the listed assets [start, start + count) of the folder in name order
 * under dir, keeping each canonical relative path, and returns {"total","start","next","exported","skipped",
 * "failed","outDir","errors":[{"name","why"}]}. A caller walks the folder in slices until next == total. */
int sh_asset_export_folder(const sh_assets_call *call, sh_text_buf *out, char *why, size_t why_cap);

#define SH_EXPORT_FOLDER_SLICE    64      /* assets one folder call exports when the caller names no count */
#define SH_EXPORT_FOLDER_MAX      200000  /* names one folder export will walk */
#define SH_EXPORT_ERRORS_MAX      64      /* error rows one folder call reports */

/* ---- What the stage files lend the exporter ---- */

/* asset_stage_media.c: the compressing PNG writer (1 grey or 4 RGBA channels), up to SH_ASSET_PNG_MAX_RAW bytes
 * of filtered rows. Returns malloc'd bytes or NULL. */
#define SH_ASSET_PNG_MAX_RAW (512u * 1024u * 1024u)
#ifdef SH_ASSET_EXPORT_TESTING
void sh_asset_export_test_glb_limit(uint32_t limit);
#endif
unsigned char *sh_asset_png_encode(const unsigned char *px, unsigned w, unsigned h, int channels, size_t *out_len);

/* asset_stage_media.c: the image an icon (its first material-valued field), font (its glyph atlas) or Flash movie
 * (its generated atlas) draws. Returns 1 with the image row's name, 2 with the material when that material lives
 * only in the virtual texture, 0 when it draws none. */
int sh_asset_media_image(int kind, const char *name, char *image, size_t image_cap, char *material, size_t material_cap);

/* A Toybox thumbnail reads the selected bundle first, then the installed resource catalog.
 * Returns a JSON-quoted PNG URI (caller frees), or NULL for a missing picture. */
typedef unsigned char *(*sh_tile_read)(void *context, const char *name, const char *extension, size_t *len);
char *sh_asset_tile_picture(const char *name, sh_tile_read read, void *context);

/* asset_stage_material.c: face 0 of mip 0 of a .bimage as tightly packed RGBA (caller frees). Returns 1, 0 when
 * the record is not a readable image, or -1 when its pixel format is one the Workbench does not decode. */
int sh_asset_bimage_rgba(const unsigned char *bim, size_t n, unsigned char **rgba, unsigned *w, unsigned *h,
                         unsigned *format);

/* asset_stage_material.c: the image every channel of a material or decal draws, in channel order (albedo, normal,
 * specular, smoothness, emissive, alpha). Returns how many were filled; *virtual_textured (optional) is set when the
 * material draws from the virtual texture (virtualTextureMap / useVirtualMapping). */
typedef struct sh_asset_channel_ref {
    char channel[16];     /* "albedo", "normal", ... */
    char image[256];      /* the image row's canonical name */
} sh_asset_channel_ref;
typedef struct sh_material_maps {
    char pages_stem[256];
    int virtual_textured, packed_spec;
} sh_material_maps;
int sh_asset_material_maps(int kind, const char *name, sh_asset_channel_ref *out, int max, sh_material_maps *maps);
int sh_asset_material_channels(int kind, const char *name, sh_asset_channel_ref *out, int max, int *virtual_textured);

/* asset_stage_model.c: a model, module, brush model, clip model or skeleton, decoded whole (never clustered) with
 * its canonical names. Triangles for meshes, line pairs for a clip model, points for a particle mesh. */
typedef struct sh_export_surface {
    char         name[256];       /* the md6 mesh's own surface name, or the material for a static model */
    char         material[256];   /* the exact material name */
    uint32_t     first, count;    /* index range */
    int          kit;             /* 1: a damage or highlight kit surface the game shows only on demand */
    uint32_t     blend_count;     /* morph targets on this surface */
    uint32_t     blend_vbase;     /* base vertex index in sh_export_model.pos */
    uint32_t     blend_nv;        /* vertex count of this surface's blend delta table */
    const float *blend_pos;       /* blend_count * blend_nv * 3 position deltas (shape-major) */
} sh_export_surface;
typedef struct sh_export_tag {
    char  name[96];           /* the attach tag */
    char  parent[64];         /* its joint */
    float trans[3], rot[4];   /* as the md6Def writes them */
} sh_export_tag;
typedef struct sh_export_piece {
    float           trans[3];     /* centre of mass */
    float           rot[9];       /* 3x3 row-major rotation */
    float           bounds[6];    /* piece-local hull bounds (min xyz, max xyz) */
    uint32_t        hull_nv;      /* piece-local convex hull vertices */
    uint32_t        hull_ni;      /* hull triangle (prim 4) or line (prim 1) indices */
    int             hull_prim;    /* 4 triangles, 1 lines, 0 none */
    const float    *hull_pos;     /* 3 per hull vertex (piece-local) */
    const uint32_t *hull_idx;     /* hull_ni indices */
} sh_export_piece;
typedef struct sh_export_anim_track {
    uint32_t     joint;       /* skeleton joint index [0..nj-1] */
    int          path;        /* 0 rotation (VEC4 xyzw), 1 scale (VEC3), 2 translation (VEC3) */
    uint32_t     nkeys;       /* keyframe count (>= 1) */
    const float *times;       /* nkeys seconds */
    const float *values;      /* nkeys * (path == 0 ? 4 : 3) floats */
} sh_export_anim_track;
typedef struct sh_export_anim {
    char                        name[256];
    unsigned                    frames;
    unsigned                    fps;
    int                         additive;
    uint32_t                    ntracks;
    const sh_export_anim_track *tracks;
} sh_export_anim;
typedef struct sh_export_model {
    char     name[256];       /* the selection's canonical name */
    char     type[48];        /* its resource type: model, md6Def, cm, skeleton, ... */
    char     format[16];      /* lwo, bmodel, md6, dmodel, particle, cm, skeleton, anim */
    char     mesh[256];       /* the md6mesh an md6Def draws */
    char     skeleton[256];   /* the md6skl it binds to */
    int      prim;            /* 4 triangles, 1 lines, 0 points (glTF primitive modes) */
    uint32_t nv, ni, ns;
    const float         *pos;   /* 3 per vertex, model space */
    const float         *uv;    /* 2 per vertex */
    const unsigned char *nrm;   /* 4 per vertex: byte = (n + 1) * 127.5, w unused */
    const unsigned char *col;   /* 4 per vertex RGBA8, when non-default vertex colors exist */
    const uint16_t      *jnt;   /* 4 per vertex, skeleton joint indices, when skinned */
    const unsigned char *wgt;   /* 4 per vertex, summing to 255, when skinned */
    const uint32_t      *idx;
    const sh_export_surface *surf;
    uint32_t nblends;
    const char (*blend_names)[96];
    uint32_t npieces;
    const sh_export_piece *pieces;
    uint32_t nanims;
    const sh_export_anim *anims;
    int      skinned;
    unsigned nj;              /* joints */
    const char (*joint)[64];  /* exact joint names */
    const int16_t *parent;    /* -1 for a root */
    const float *jq, *js, *jt;/* bind-pose local rotation (x y z w), scale, translation */
    const float *jworld;      /* bind-pose world 3x4 row-major */
    unsigned ntags;
    const sh_export_tag *tags;
    void    *priv;
} sh_export_model;
/* An in-memory static selection. Writes into a new folder under the native picker destination. */
int sh_asset_export_selection(const sh_export_model *model, int kind, int glb, const char *root,
                              const char *stem, const volatile long *cancelled, char *why, size_t why_cap);
/* Returns 1, 0 with a sentence when it cannot be read, or -1 with a sentence when the row holds nothing to export
 * (an empty placeholder, an occlusion or sky shell). */
int  sh_asset_model_export(int kind, const char *name, sh_export_model *out, char *why, size_t why_cap);
void sh_asset_model_export_free(sh_export_model *m);

/* asset_stage_audio.c: a sound row's Wwise event and every media file it can play. media_read returns one variant
 * as stored (want_wav 0: the .wem RIFF exactly as the banks hold it) or decoded to a PCM16 WAV at its own rate and
 * channel count (want_wav 1). */
#define SH_EXPORT_SOUND_VARIANTS 64
typedef struct sh_export_sound {
    char     event[512];      /* the catalog's event name */
    uint32_t event_id;
    int      variants;        /* media files listed (at most SH_EXPORT_SOUND_VARIANTS) */
    uint32_t wem[SH_EXPORT_SOUND_VARIANTS];
    void    *priv;
} sh_export_sound;
int  sh_asset_audio_export(int kind, const char *name, sh_export_sound *out, char *why, size_t why_cap);
int  sh_asset_audio_export_media(const sh_export_sound *s, int variant, int want_wav, unsigned char **bytes,
                                 size_t *len, char *why, size_t why_cap);
void sh_asset_audio_export_free(sh_export_sound *s);

/* asset_stage_env.c: the projection image a light material draws (its lightProjectMap's image, sampler words
 * dropped), or the atlas-only light image itself. Returns 1 with the image row's name. */
int sh_asset_light_image(int kind, const char *name, char *image, size_t image_cap);

/* asset_inspect.c: decl bytes as UTF-8 text, a byte-order mark dropped and Latin-1 converted (into *owned, which
 * the caller frees). Returns 1 with *text/*len, 0 when the bytes are binary, -1 when memory ran out. */
int sh_asset_text_utf8(const unsigned char *p, size_t n, char **owned, const char **text, size_t *len);

/* The virtual-texture reader (megapreview.c registers it once the native page decoder resolved): a material's
 * atlas rectangle at full resolution as RGBA, no larger than max_edge a side. Returns 1, 0 when the material has
 * no atlas rectangle, -1 when the pages could not be decoded. Without it a VT-only material cannot be exported. */
typedef int (*sh_export_vt_fn)(const char *material, unsigned max_edge, unsigned char **rgba, unsigned *w, unsigned *h);
void sh_asset_export_set_vt_reader(sh_export_vt_fn fn);

/* Sparse .pages v3 virtual-texture reader (megapreview.c registers it once Mega2PageDecode resolved):
 * when `px_py_pairs == NULL`, queries header metadata into `out_info` (returns 1 when the .pages file opens as v3,
 * 0 when absent/unreadable). Otherwise decodes `count` (px, py) pages at mip `level` (0 = finest) into `out_tiles`
 * (each tile 128x128 RGBA8 including its 4px bilinear border; plane 0..4, 0 = albedo with alpha 0xFF) and returns
 * the number of decoded tiles (>= 0), or -1 on error. */
typedef struct sh_pages_info {
    unsigned pages_wide;
    unsigned num_levels;
    int has_pbr;  /* At least one tile in this surface batch carries material data. */
} sh_pages_info;
/* Read all three physical planes of each tile in one decode, retaining both
 * normal components and smoothness in alpha. BC6H tiles get neutral data. */
#define SH_PAGES_SURFACE 5
typedef struct sh_pages_tile {
    unsigned char plane[3][128u * 128u * 4u];
} sh_pages_tile;
typedef int (*sh_pages_read_fn)(const char *stem, int level, const uint32_t *px_py_pairs, unsigned count,
                                int plane, unsigned char *out_tiles, sh_pages_info *out_info);
void sh_asset_model_set_pages_reader(sh_pages_read_fn fn);

/* Repacked .pages tile atlas built from the UV footprint of surfaces using a landPageFile material. */
typedef struct sh_pages_atlas {
    unsigned char *rgba;      /* packed RGBA8 atlas */
    unsigned char *normal;    /* tangent XY in RG */
    unsigned char *spec_gloss;/* specular RGB and encoded smoothness A */
    unsigned       w, h;      /* atlas pixel dimensions (cols * tile, rows * tile) */
    unsigned       grid;      /* virtual page grid width at chosen mip level */
    int            level;     /* mip level decoded */
    unsigned       cols, rows;/* packed tile grid */
    unsigned       tile;      /* tile pixel edge (128 or 64) */
    unsigned       border;    /* bilinear border pixels (4 or 2) */
    unsigned       core;      /* inner usable pixels (120 or 60) */
    uint32_t      *cells;     /* 2 * ncells: (px, py) pairs */
    unsigned       ncells;
} sh_pages_atlas;
/* Returns 1 on success, 0 without a landPageFile stem or registered reader,
 * -1 when the selected atlas could not be decoded. */
int  sh_asset_model_pages_atlas(const char *material, const char *stem,
                                const float *uv, uint32_t nv,
                                const uint32_t *idx, uint32_t ni,
                                const sh_export_surface *surf, uint32_t ns,
                                sh_pages_atlas *out);
void sh_asset_model_pages_atlas_free(sh_pages_atlas *a);

/* ---- Path helpers (exposed for tests) ---- */

/* A canonical archive name made safe as a relative Windows path under the export folder: '/' and '\\' separate
 * folders; empty, "." and ".." segments, drive letters and leading separators are dropped; : * ? " < > | and
 * control bytes become '_'; reserved device names (CON, NUL, COM1, ...) gain a trailing '_'; a segment's trailing
 * dots and spaces become '_'. Returns 1 with a non-empty result. */
int sh_asset_export_safe_relpath(const char *name, char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* BACKEND_ASSET_EXPORT_H */
