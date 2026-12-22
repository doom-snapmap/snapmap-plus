/* File-based previews for materials and direct images, decoded on the CPU from installed resource records.
 * Complements the VMTR atlas route; never writes game files. */
#ifndef BACKEND_IMGPREVIEW_H
#define BACKEND_IMGPREVIEW_H

/* Startup log note; always returns 1. Resource indexes parse lazily on the first request. */
int sh_imgpreview_install(void);
#include "module_catalog.h"
void sh_imgpreview_bind_modules(size_t (*catalog)(sh_module_row **),
                               int (*read)(const char *,size_t,unsigned char **,size_t *));

/* Resolves a material name through its decl to an image (or takes a direct image name), decodes it to RGBA
 * and publishes via sh_preview_publish. Returns SH_PREVIEW_PUBLISHED, _STALE or _FAILED (reason in *why);
 * call it only after the megatexture route declined a material request. */
int sh_imgpreview_produce(const char *name, unsigned long generation, const char **why);

/* Decodes exactly the named Image record, never a same-named Material; called before any VMTR work for a
 * typed Image selection. */
int sh_imgpreview_produce_image(const char *name, unsigned long generation, const char **why);

/* The SH_ASSET_* type ids live in the shared ABI header -- the UI sends one across the iface. */
#include "../common/snapmap_plus_iface.h"

/* Every installed asset name of one type, one per line, as owned interface text (sh_iface_text_free); NULL
 * for an invalid kind, unavailable data or out of memory, "" when the kind has no names. The Wwise and
 * .vmtr unions load only for their kinds. */
char *sh_imgpreview_list(int kind);

/* Checks a name against the installed catalog without calling the engine; use it before native
 * find-or-create lookups, which raise an engine error for a missing name. Returns 1 when indexed. */
int sh_imgpreview_has(int kind, const char *name);

/* Internal cooked-geometry record kind, outside SH_ASSET_*: baseModel rows sit behind an md6Def and are
 * never offered by the Assets browser. */
#define SH_IMGPREVIEW_BASEMODEL_KIND 250

/* Read one exact installed-resource payload by indexed kind/name. The caller owns *out_bytes and frees
 * it with free(). `max_bytes` is a hard allocation/decompression ceiling; oversize and missing records
 * fail without allocating. Read-only; used by the Prefab Details renderer. */
int sh_imgpreview_read_payload(int kind, const char *name, size_t max_bytes,
                               unsigned char **out_bytes, size_t *out_len);

/* One resolved catalog row, as the Asset Workbench reports it. `name` and `type` stay valid until
 * sh_imgpreview_shutdown. */
typedef struct sh_imgpreview_record {
    const char *name;      /* the canonical indexed spelling */
    const char *type;      /* resource type: "material", "lightatlas", "staticParticleModel", ... */
    int         kind;      /* the row's kind: SH_ASSET_*, a qualifier kind, or SH_IMGPREVIEW_BASEMODEL_KIND */
    int         box;       /* 0 = snap_gameresources (SnapMap), 1 = gameresources (Campaign) */
    int         patched;   /* 1 when the row's bytes come from <stem>.patch */
    int         hidden;    /* 1 when the browser does not list this row */
    unsigned    usz, csz;  /* stored and decoded sizes; equal for an uncompressed row */
} sh_imgpreview_record;

/* Resolves the row the browser lists for `kind` (SH_ASSET_* with at most one SH_ASSET_FLAG_* naming the
 * listed source, or SH_IMGPREVIEW_BASEMODEL_KIND) and `name`. VTONLY and SNDBANK resolve as Materials and
 * Sounds; Lights fall back to atlas-only light images and Models to particle meshes; Images accept a
 * sampler-variant suffix. A source flag prefers that container's row. Returns 1 and fills *rec. */
int sh_imgpreview_lookup(int kind, const char *name, sh_imgpreview_record *rec);

/* sh_imgpreview_lookup, then the row's decoded payload (caller frees *out_bytes with free()). Never
 * allocates more than max_bytes. `rec` may be NULL; when given it is filled whenever the row exists. */
#define SH_IMGPREVIEW_READ_OK          1
#define SH_IMGPREVIEW_READ_MISSING     0
#define SH_IMGPREVIEW_READ_TOO_LARGE  (-1)
#define SH_IMGPREVIEW_READ_FAILED     (-2)   /* unreadable, corrupt or out of memory */
int sh_imgpreview_read_record(int kind, const char *name, size_t max_bytes, sh_imgpreview_record *rec,
                              unsigned char **out_bytes, size_t *out_len);

/* Read a large installed payload without holding the preview lock during I/O or
 * inflation. Only numeric record fields are returned. The caller frees the bytes. */
int sh_imgpreview_read_snapshot(int kind, const char *name, size_t max_bytes, sh_imgpreview_record *rec,
                                unsigned char **out_bytes, size_t *out_len, const volatile long *cancelled);

/* The absolute path of a listed loose file (SH_ASSET_VIDEO only). Names not in the catalog are refused,
 * so a caller can never be led outside base/video. Returns 1 with out filled. */
#include <wchar.h>
int sh_imgpreview_loose_path(int kind, const char *name, wchar_t *out, size_t cap);

/* Closes the container handles and releases every catalog table; the next request reloads. For tests and
 * explicit teardown only: DllMain never calls it (see dllmain.c). */
void sh_imgpreview_shutdown(void);

#endif /* BACKEND_IMGPREVIEW_H */
