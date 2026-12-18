/* Asset Workbench backend: the ext 41 `assets` slot. DECL_TEXT returns one record as text, INSPECT routes
 * (stage, action) to the stage tables below, STAGES lists them. Each stage lives in its own
 * asset_stage_<id>.c so parallel stage work never edits this file. */

#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "asset_inspect.h"
#include "asset_export.h"

#define ARGS_MAX_BYTES  (64u * 1024u)
#define ARGS_MAX_DEPTH  8u

static const sh_asset_stage *const g_stages[] = {
    &sh_asset_stage_core,
    &sh_asset_stage_material,
    &sh_asset_stage_model,
    &sh_asset_stage_audio,
    &sh_asset_stage_fx,
    &sh_asset_stage_env,
    &sh_asset_stage_media,
    &sh_asset_stage_gameplay
};
#define STAGE_COUNT ((int)(sizeof g_stages / sizeof g_stages[0]))

int sh_asset_fail(char *why, size_t why_cap, const char *fmt, ...)
{
    if (why && why_cap) {
        va_list ap;
        va_start(ap, fmt);
        _vsnprintf_s(why, why_cap, _TRUNCATE, fmt, ap);
        va_end(ap);
    }
    return 0;
}

void sh_asset_json_string(sh_text_buf *out, const char *s)
{
    if (!s) { sh_text_append_str(out, "null"); return; }
    sh_json_append_quoted(out, s, strlen(s));
}

void sh_asset_json_key(sh_text_buf *out, const char *key, int comma)
{
    if (comma) sh_text_append(out, ",", 1);
    sh_asset_json_string(out, key);
    sh_text_append(out, ":", 1);
}

static void json_uint(sh_text_buf *out, unsigned long long v)
{
    char n[32];
    _snprintf_s(n, sizeof n, _TRUNCATE, "%llu", v);
    sh_text_append_str(out, n);
}

void sh_asset_json_record(sh_text_buf *out, const sh_imgpreview_record *rec)
{
    sh_asset_json_key(out, "name", 0);     sh_asset_json_string(out, rec->name);
    sh_asset_json_key(out, "type", 1);     sh_asset_json_string(out, rec->type);
    sh_asset_json_key(out, "source", 1);   sh_asset_json_string(out, rec->box ? "campaign" : "snapmap");
    sh_asset_json_key(out, "patched", 1);  sh_text_append_str(out, rec->patched ? "true" : "false");
    sh_asset_json_key(out, "bytes", 1);    json_uint(out, rec->usz);
    sh_asset_json_key(out, "stored", 1);   json_uint(out, rec->csz);
}

static sh_asset_mod_fn mod_inspect;
__declspec(thread) const sh_asset_local *sh_asset_source;
void sh_asset_register_mod(sh_asset_mod_fn fn) { mod_inspect = fn; }

static sh_asset_action_fn explore_scene, explore_output;
void sh_asset_register_explorer(sh_asset_action_fn scene, sh_asset_action_fn output)
{
    explore_scene = scene;
    explore_output = output;
}

int sh_asset_record(int kind, const char *name, size_t max, sh_imgpreview_record *rec, unsigned char **bytes, size_t *len)
{
    if (sh_asset_source) {
        int rc = sh_asset_source->record(kind, name, max, rec, bytes, len);
        if (rc != SH_IMGPREVIEW_READ_MISSING) return rc;
    }
    return sh_imgpreview_read_record(kind, name, max, rec, bytes, len);
}

int sh_asset_lookup(int kind, const char *name, sh_imgpreview_record *rec)
{
    if (sh_asset_source) {
        int rc = sh_asset_source->record(kind, name, 0, rec, NULL, NULL);
        if (rc != SH_IMGPREVIEW_READ_MISSING) return rc == SH_IMGPREVIEW_READ_OK;
    }
    return sh_imgpreview_lookup(kind, name, rec);
}

int sh_asset_has(int kind, const char *name)
{
    sh_imgpreview_record rec;
    return sh_asset_source ? sh_asset_lookup(kind, name, &rec) : sh_imgpreview_has(kind, name);
}

int sh_asset_read(const sh_asset_request *req, size_t max_bytes, sh_imgpreview_record *rec,
                  unsigned char **bytes, size_t *len, char *why, size_t why_cap)
{
    sh_imgpreview_record local;
    if (!rec) rec = &local;
    if (max_bytes > SH_ASSETS_READ_MAX) max_bytes = SH_ASSETS_READ_MAX;
    switch (sh_asset_record(req->kind, req->name, max_bytes, rec, bytes, len)) {
    case SH_IMGPREVIEW_READ_OK:
        return 1;
    case SH_IMGPREVIEW_READ_TOO_LARGE:
        return sh_asset_fail(why, why_cap, "This asset is too large to read here (%u bytes).", rec->usz);
    case SH_IMGPREVIEW_READ_FAILED:
        return sh_asset_fail(why, why_cap, "This asset could not be read from the game's files.");
    default:
        return sh_asset_fail(why, why_cap, "This asset is not in the game's files.");
    }
}

int sh_asset_arg_int(const sh_asset_request *req, const char *key, long long lo, long long hi, long long *out)
{
    const char *v = req && req->args ? sh_json_object_get(req->args, key) : NULL;
    char *end = NULL;
    long long n;
    if (!v || !out) return 0;
    n = _strtoi64(v, &end, 10);
    if (end == v || *end || n < lo || n > hi) return 0;
    *out = n;
    return 1;
}

int sh_asset_arg_string(const sh_asset_request *req, const char *key, char *out, size_t cap)
{
    const char *v = req && req->args ? sh_json_object_get(req->args, key) : NULL;
    size_t n = 0;
    if (!v || !out || !cap || v[0] != '"') return 0;
    return sh_json_decode_string(v, strlen(v), out, cap, &n) && n < cap;
}

/* ---- DECL_TEXT ---- */

/* Valid UTF-8 with no NUL and no control byte other than tab, line feed, form feed, carriage return. */
static int text_is_utf8(const unsigned char *p, size_t n)
{
    for (size_t i = 0; i < n; ) {
        unsigned c = p[i];
        if (c < 0x80) {
            if (c < 0x20 && c != '\t' && c != '\n' && c != '\r' && c != '\f') return 0;
            if (c == 0x7F) return 0;
            i++;
            continue;
        }
        size_t k;
        if (c >= 0xC2 && c <= 0xDF) k = 1;
        else if (c >= 0xE0 && c <= 0xEF) k = 2;
        else if (c >= 0xF0 && c <= 0xF4) k = 3;
        else return 0;
        if (n - i <= k) return 0;
        for (size_t j = 1; j <= k; j++) if ((p[i + j] & 0xC0) != 0x80) return 0;
        /* No overlong forms, UTF-16 surrogates, or code points past U+10FFFF. */
        if ((c == 0xE0 && p[i + 1] < 0xA0) || (c == 0xED && p[i + 1] >= 0xA0) ||
            (c == 0xF0 && p[i + 1] < 0x90) || (c == 0xF4 && p[i + 1] >= 0x90)) return 0;
        i += k + 1;
    }
    return 1;
}

/* Single-byte text (no NUL or stray control byte) that is not UTF-8: Latin-1, converted. */
static int text_is_latin1(const unsigned char *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        unsigned c = p[i];
        if ((c < 0x20 && c != '\t' && c != '\n' && c != '\r' && c != '\f') || c == 0x7F) return 0;
    }
    return 1;
}

static char *latin1_to_utf8(const unsigned char *p, size_t n, size_t *out_len)
{
    if (n > ((size_t)-1 - 1u) / 2u) return NULL;
    char *out = (char *)malloc(n * 2u + 1u), *w = out;
    if (!out) return NULL;
    for (size_t i = 0; i < n; i++) {
        if (p[i] < 0x80) *w++ = (char)p[i];
        else { *w++ = (char)(0xC0 | (p[i] >> 6)); *w++ = (char)(0x80 | (p[i] & 0x3F)); }
    }
    *w = 0;
    *out_len = (size_t)(w - out);
    return out;
}

static int decl_text_video(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap)
{
    wchar_t path[1024];
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!sh_imgpreview_loose_path(req->kind, req->name, path, sizeof path / sizeof path[0]))
        return sh_asset_fail(why, why_cap, "This video is not in the game's files.");
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &fa))
        return sh_asset_fail(why, why_cap, "This video could not be read from the game's files.");
    sh_text_append(out, "{", 1);
    sh_asset_json_key(out, "name", 0);   sh_asset_json_string(out, req->name);
    sh_asset_json_key(out, "type", 1);   sh_asset_json_string(out, "bik");
    sh_asset_json_key(out, "source", 1); sh_asset_json_string(out, "loose");
    sh_asset_json_key(out, "patched", 1); sh_text_append_str(out, "false");
    sh_asset_json_key(out, "bytes", 1);
    json_uint(out, ((unsigned long long)fa.nFileSizeHigh << 32) | fa.nFileSizeLow);
    sh_asset_json_key(out, "binary", 1); sh_text_append_str(out, "true");
    sh_text_append(out, "}", 1);
    return 1;
}

int sh_asset_text_utf8(const unsigned char *p, size_t n, char **owned, const char **text, size_t *len)
{
    *owned = NULL;
    if (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) { p += 3; n -= 3; }
    if (text_is_utf8(p, n)) { *text = (const char *)p; *len = n; return 1; }
    if (!text_is_latin1(p, n)) return 0;
    *owned = latin1_to_utf8(p, n, len);
    if (!*owned) return -1;
    *text = *owned;
    return 1;
}

static int decl_text(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap)
{
    sh_imgpreview_record rec;
    unsigned char *bytes = NULL;
    size_t len = 0;
    if ((req->kind & SH_ASSET_KIND_MASK) == SH_ASSET_VIDEO) return decl_text_video(req, out, why, why_cap);
    if (!sh_asset_read(req, SH_ASSETS_DECL_MAX, &rec, &bytes, &len, why, why_cap)) return 0;

    const unsigned char *text = bytes;
    size_t text_len = len;
    if (text_len >= 3 && text[0] == 0xEF && text[1] == 0xBB && text[2] == 0xBF) { text += 3; text_len -= 3; }
    char *converted = NULL;
    const char *encoding = "utf-8";
    int binary = 0;
    if (!text_is_utf8(text, text_len)) {
        if (text_is_latin1(text, text_len)) {
            converted = latin1_to_utf8(text, text_len, &text_len);
            if (!converted) { free(bytes); return sh_asset_fail(why, why_cap, "There was not enough memory to show this asset."); }
            text = (const unsigned char *)converted;
            encoding = "latin-1";
        } else {
            binary = 1;
        }
    }
    sh_text_append(out, "{", 1);
    sh_asset_json_record(out, &rec);
    sh_asset_json_key(out, "binary", 1); sh_text_append_str(out, binary ? "true" : "false");
    if (!binary) {
        sh_asset_json_key(out, "encoding", 1); sh_asset_json_string(out, encoding);
        sh_asset_json_key(out, "text", 1);
        sh_json_append_quoted(out, (const char *)text, text_len);
    }
    sh_text_append(out, "}", 1);
    free(converted);
    free(bytes);
    return 1;
}

/* ---- INSPECT and STAGES ---- */

static const sh_asset_stage *find_stage(const char *id)
{
    for (int i = 0; id && i < STAGE_COUNT; i++)
        if (g_stages[i]->id && strcmp(g_stages[i]->id, id) == 0) return g_stages[i];
    return NULL;
}

static int list_stages(sh_text_buf *out)
{
    sh_text_append_str(out, "{\"stages\":[");
    for (int i = 0; i < STAGE_COUNT; i++) {
        if (i) sh_text_append(out, ",", 1);
        sh_text_append(out, "{", 1);
        sh_asset_json_key(out, "id", 0);
        sh_asset_json_string(out, g_stages[i]->id);
        sh_asset_json_key(out, "actions", 1);
        sh_text_append(out, "[", 1);
        for (int a = 0; g_stages[i]->actions[a].name; a++) {
            if (a) sh_text_append(out, ",", 1);
            sh_asset_json_string(out, g_stages[i]->actions[a].name);
        }
        sh_text_append_str(out, "]}");
    }
    sh_text_append_str(out, "],\"exportProgress\":true}");
    return 1;
}

static int inspect(sh_asset_request *req, const char *args, sh_text_buf *out, char *why, size_t why_cap)
{
    const sh_asset_stage *stage = find_stage(req->stage);
    sh_asset_action_fn fn = NULL;
    if (!stage) return sh_asset_fail(why, why_cap, "No Workbench stage is named \"%s\".", req->stage ? req->stage : "");
    if (req->binary && stage == &sh_asset_stage_model && req->action) {
        if (!strcmp(req->action, "explore")) fn = explore_scene;
        if (!strcmp(req->action, "exploreOutput")) fn = explore_output;
    }
    for (int a = 0; !req->binary && stage->actions[a].name; a++)
        if (req->action && strcmp(stage->actions[a].name, req->action) == 0) { fn = stage->actions[a].fn; break; }
    if (!fn) return sh_asset_fail(why, why_cap, "The %s stage has no action named \"%s\".", stage->id,
                                  req->action ? req->action : "");

    sh_json_object parsed;
    memset(&parsed, 0, sizeof parsed);
    if (!args || !args[0]) args = "{}";
    size_t args_len = strlen(args);
    if (args_len > ARGS_MAX_BYTES || !sh_json_parse_object(args, args_len, ARGS_MAX_DEPTH, &parsed))
        return sh_asset_fail(why, why_cap, "The stage request was not a valid JSON object.");
    req->args = &parsed;
    size_t before = out->n;
    int ok = 0;
    __try {
        if (req->binary && sh_json_object_get(&parsed, "modPreview"))
            ok = sh_asset_fail(why, why_cap, "Choose an installed level to explore.");
        else if (sh_json_object_get(&parsed, "modPreview"))
            ok = mod_inspect ? mod_inspect(req, fn, out, why, why_cap)
                             : sh_asset_fail(why, why_cap, "This build cannot preview local mod files.");
        else ok = fn(req, out, why, why_cap);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = sh_asset_fail(why, why_cap, "The %s stage failed while reading this asset.", stage->id);
    }
    if (!ok) { out->n = before; if (out->p) out->p[before] = 0; }
    req->args = NULL;
    sh_json_object_free(&parsed);
    return ok;
}

static int valid_kind(int kind)
{
    int flags = kind & ~SH_ASSET_KIND_MASK, base = kind & SH_ASSET_KIND_MASK;
    if ((flags & ~(SH_ASSET_FLAG_SNAPMAP | SH_ASSET_FLAG_CAMPAIGN)) != 0) return 0;
    if (flags == (SH_ASSET_FLAG_SNAPMAP | SH_ASSET_FLAG_CAMPAIGN)) return 0;
    return (base >= 0 && base < SH_ASSET_COUNT) || base == SH_IMGPREVIEW_BASEMODEL_KIND;
}

int sh_assets_slot(struct sh_iface *self, sh_assets_call *call)
{
    sh_text_buf out = {0};
    char why[SH_ASSETS_WHY_MAX] = {0};
    int ok = 0;
    (void)self;
    if (!call) return 0;
    call->out = NULL;
    if (call->op == SH_ASSETS_STAGES) {
        ok = list_stages(&out);
    } else if (call->op == SH_ASSETS_DECL_TEXT || call->op == SH_ASSETS_INSPECT || call->op == SH_ASSETS_EXPLORER) {
        sh_asset_request req;
        sh_text_buf data = {0};
        sh_assets_explorer_call *explorer = call->op == SH_ASSETS_EXPLORER ? (sh_assets_explorer_call *)call : NULL;
        memset(&req, 0, sizeof req);
        if (explorer) {
            explorer->binary = NULL;
            explorer->bytes = 0;
            req.binary = &data;
            req.export_dir = explorer->export_dir;
            req.cancelled = explorer->cancelled;
        }
        req.kind = call->kind;
        req.name = call->name;
        req.stage = call->stage;
        req.action = call->action;
        if (!call->name || !call->name[0] || !valid_kind(call->kind))
            ok = sh_asset_fail(why, sizeof why, "Choose an asset first.");
        else if (call->op == SH_ASSETS_DECL_TEXT)
            ok = decl_text(&req, &out, why, sizeof why);
        else
            ok = inspect(&req, call->args, &out, why, sizeof why);
        if (ok && explorer && (data.oom || data.n > 4u * 1024u * 1024u ||
            (data.n && !(explorer->binary = sh_iface_textn(data.p, data.n)))))
            ok = sh_asset_fail(why, sizeof why, "Could not transfer this part of the level.");
        if (ok && explorer) explorer->bytes = data.n;
        free(data.p);
    } else if (call->op == SH_ASSETS_EXPORT || call->op == SH_ASSETS_EXPORT_FOLDER ||
               call->op == SH_ASSETS_EXPORT_TRACKED || call->op == SH_ASSETS_EXPORT_FOLDER_TRACKED) {
        int folder = call->op == SH_ASSETS_EXPORT_FOLDER || call->op == SH_ASSETS_EXPORT_FOLDER_TRACKED;
        if (!valid_kind(call->kind) || (!folder && (!call->name || !call->name[0])))
            ok = sh_asset_fail(why, sizeof why, "Choose an asset first.");
        else {
            __try {
                ok = folder ? sh_asset_export_folder(call, &out, why, sizeof why)
                            : sh_asset_export_one(call, &out, why, sizeof why);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                ok = sh_asset_fail(why, sizeof why, "The export failed while reading this asset.");
            }
            if (!ok) { out.n = 0; if (out.p) out.p[0] = 0; }
        }
    } else {
        ok = sh_asset_fail(why, sizeof why, "This Workbench request is not supported.");
    }
    if (ok && out.oom) ok = sh_asset_fail(why, sizeof why, "There was not enough memory to show this asset.");
    call->out = ok ? sh_iface_textn(out.p ? out.p : "", out.n) : sh_iface_text(why[0] ? why : "The request failed.");
    free(out.p);
    return ok && call->out != NULL;
}
