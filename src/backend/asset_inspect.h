/* Asset Workbench backend: decl text and registered stage actions over the installed archives, behind the
 * ext 41 `assets` interface slot. Every read is bounded and read-only; the two export ops (asset_export.h) are
 * the slot's only writers. A Workbench stage adds its actions in its own asset_stage_<id>.c (see
 * STAGE_CONTRACT.md); this header and asset_inspect.c stay unchanged. */
#ifndef BACKEND_ASSET_INSPECT_H
#define BACKEND_ASSET_INSPECT_H

#include <stddef.h>
#include "../common/snapmap_plus_iface.h"
#include "../common/text.h"
#include "config_json.h"
#include "imgpreview.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Payload ceilings: decl text, and any one record a stage action reads. */
#define SH_ASSETS_DECL_MAX  (4u * 1024u * 1024u)
#define SH_ASSETS_READ_MAX  (64u * 1024u * 1024u)
/* The longest failure sentence an action writes into `why`. */
#define SH_ASSETS_WHY_MAX   256u

/* One stage action request. `args` is never NULL (an empty object when the frontend sent none). */
typedef struct sh_asset_request {
    int                   kind;     /* SH_ASSET_* | at most one SH_ASSET_FLAG_*, as listed */
    const char           *name;     /* the listed name */
    const char           *stage;
    const char           *action;
    const sh_json_object *args;
} sh_asset_request;

/* Appends exactly one JSON value to `out` and returns 1, or writes one plain sentence into `why` and
 * returns 0. Runs on a frontend worker thread; must not touch engine state. */
typedef int (*sh_asset_action_fn)(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap);

typedef struct sh_asset_action {
    const char         *name;
    sh_asset_action_fn  fn;
} sh_asset_action;

typedef struct sh_asset_stage {
    const char            *id;        /* the same id the page's registerStage uses */
    const sh_asset_action *actions;   /* ends with { NULL, NULL } */
} sh_asset_stage;

/* The pre-seeded stage definitions, one per file; asset_inspect.c registers all of them. */
extern const sh_asset_stage sh_asset_stage_core;      /* asset_stage_core.c: Wave 1 */
extern const sh_asset_stage sh_asset_stage_material;  /* asset_stage_material.c: Track 1, Material / VT */
extern const sh_asset_stage sh_asset_stage_model;     /* asset_stage_model.c: Track 2, Model / Anim / Bones */
extern const sh_asset_stage sh_asset_stage_audio;     /* asset_stage_audio.c: Track 3, Audio waveform */
extern const sh_asset_stage sh_asset_stage_fx;        /* asset_stage_fx.c: Track 4, FX / Particles */
extern const sh_asset_stage sh_asset_stage_env;       /* asset_stage_env.c: Track 5, Env / Lighting */
extern const sh_asset_stage sh_asset_stage_media;     /* asset_stage_media.c: Track 6, UI / Icons / Fonts / Video */
extern const sh_asset_stage sh_asset_stage_gameplay;  /* asset_stage_gameplay.c: Track 7, Gameplay decls */

/* The ext 41 slot (bound in iface_engine.c). */
int sh_assets_slot(struct sh_iface *self, sh_assets_call *call);

/* ---- Helpers for stage actions ---- */

/* Reads the request's record whole (decoded), at most max_bytes. Returns 1 with *bytes owned (free());
 * otherwise 0 with a sentence in `why`. `rec` may be NULL. */
int sh_asset_read(const sh_asset_request *req, size_t max_bytes, sh_imgpreview_record *rec,
                  unsigned char **bytes, size_t *len, char *why, size_t why_cap);

/* Appends the record's identity members, without braces:
 * "name":..,"type":..,"source":"snapmap"|"campaign","patched":bool,"bytes":usz,"stored":csz */
void sh_asset_json_record(sh_text_buf *out, const sh_imgpreview_record *rec);
/* Appends "key": as a JSON member name (with a leading comma when `comma`). */
void sh_asset_json_key(sh_text_buf *out, const char *key, int comma);
/* Appends a quoted JSON string. */
void sh_asset_json_string(sh_text_buf *out, const char *s);

/* Reads an integer argument; returns 1 when present and in [lo, hi]. */
int sh_asset_arg_int(const sh_asset_request *req, const char *key, long long lo, long long hi, long long *out);
/* Reads a string argument into out (NUL-terminated); returns 1 when present and it fits. */
int sh_asset_arg_string(const sh_asset_request *req, const char *key, char *out, size_t cap);

/* Writes one formatted sentence into why. Always returns 0, for `return sh_asset_fail(...)`. */
int sh_asset_fail(char *why, size_t why_cap, const char *fmt, ...);

#ifdef __cplusplus
}
#endif

#endif /* BACKEND_ASSET_INSPECT_H */
