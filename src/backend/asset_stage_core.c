/* Asset Workbench core stage: actions every asset type offers. info reports where a record lives; hex shows a
 * bounded window of its decoded bytes, for stages that sniff a format. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "asset_inspect.h"

#define CORE_HEX_MAX 4096

static int core_info(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap)
{
    sh_imgpreview_record rec;
    if (!sh_imgpreview_lookup(req->kind, req->name, &rec))
        return sh_asset_fail(why, why_cap, "This asset is not in the game's files.");
    char kind[16];
    sh_text_append(out, "{", 1);
    sh_asset_json_record(out, &rec);
    _snprintf_s(kind, sizeof kind, _TRUNCATE, "%d", rec.kind);
    sh_asset_json_key(out, "rowKind", 1);  sh_text_append_str(out, kind);
    sh_asset_json_key(out, "listed", 1);   sh_text_append_str(out, rec.hidden ? "false" : "true");
    sh_asset_json_key(out, "compressed", 1); sh_text_append_str(out, rec.usz != rec.csz ? "true" : "false");
    sh_text_append(out, "}", 1);
    return 1;
}

/* args: {"offset": n, "length": n}; length defaults to 256 and is at most 4096. */
static int core_hex(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap)
{
    long long offset = 0, length = 256;
    sh_asset_arg_int(req, "offset", 0, SH_ASSETS_READ_MAX, &offset);
    sh_asset_arg_int(req, "length", 1, CORE_HEX_MAX, &length);
    sh_imgpreview_record rec;
    unsigned char *bytes = NULL;
    size_t len = 0;
    if (!sh_asset_read(req, SH_ASSETS_READ_MAX, &rec, &bytes, &len, why, why_cap)) return 0;
    size_t at = (size_t)offset < len ? (size_t)offset : len;
    size_t n = len - at < (size_t)length ? len - at : (size_t)length;
    char *hex = (char *)malloc(n * 3u + 1u);
    if (!hex) { free(bytes); return sh_asset_fail(why, why_cap, "There was not enough memory to show this asset."); }
    sh_hex_bytes(bytes + at, n, hex, n * 3u + 1u);
    if (!n) hex[0] = 0;
    char num[32];
    sh_text_append(out, "{", 1);
    sh_asset_json_record(out, &rec);
    _snprintf_s(num, sizeof num, _TRUNCATE, "%llu", (unsigned long long)at);
    sh_asset_json_key(out, "offset", 1); sh_text_append_str(out, num);
    _snprintf_s(num, sizeof num, _TRUNCATE, "%llu", (unsigned long long)n);
    sh_asset_json_key(out, "length", 1); sh_text_append_str(out, num);
    sh_asset_json_key(out, "hex", 1);    sh_asset_json_string(out, hex);
    sh_text_append(out, "}", 1);
    free(hex);
    free(bytes);
    return 1;
}

static const sh_asset_action g_core_actions[] = {
    { "info", core_info },
    { "hex",  core_hex  },
    { NULL, NULL }
};

const sh_asset_stage sh_asset_stage_core = { "core", g_core_actions };
