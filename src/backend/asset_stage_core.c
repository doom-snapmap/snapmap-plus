/* Asset Workbench core stage: actions every asset type offers. info reports where a record lives; hex shows a
 * bounded window of its decoded bytes, for stages that sniff a format. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "asset_inspect.h"
#include "decl_text.h"
#include "decl_tree.h"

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

static void core_unquote(const char *val, size_t val_n, char *out, size_t cap)
{
    if (!out || !cap) return;
    out[0] = '\0';
    if (!val || !val_n) return;
    if (val_n >= 2 && val[0] == '"' && val[val_n - 1] == '"') {
        val++;
        val_n -= 2;
    }
    if (val_n >= cap) val_n = cap - 1;
    if (val_n) memcpy(out, val, val_n);
    out[val_n] = '\0';
}

static int core_key_eq(const sh_dt_node *n, const char *lit)
{
    size_t ln = strlen(lit);
    return n && n->key && n->key_n == ln && _strnicmp(n->key, lit, ln) == 0;
}

static int core_is_item_key(const sh_dt_node *n, long *out_idx)
{
    if (!n || !n->key || n->key_n < 7 || _strnicmp(n->key, "item[", 5) != 0 || n->key[n->key_n - 1] != ']')
        return 0;
    long v = 0;
    for (size_t i = 5; i + 1 < n->key_n; i++) {
        char c = n->key[i];
        if (c < '0' || c > '9') return 0;
        v = v * 10 + (c - '0');
        if (v > 65535) return 0;
    }
    if (out_idx) *out_idx = v;
    return 1;
}

static void core_item_summary(const sh_dt_node *item, char *out, size_t cap)
{
    if (!out || !cap) return;
    out[0] = '\0';
    if (!item) return;
    if (!item->block && item->val) {
        core_unquote(item->val, item->val_n, out, cap);
        return;
    }
    static const char *const k_label_keys[] = { "parm", "name", "object", "decl", "stat", "damageGroupName" };
    for (size_t k = 0; k < sizeof k_label_keys / sizeof k_label_keys[0]; k++) {
        for (int i = 0; i < item->nkids; i++) {
            const sh_dt_node *c = item->kids[i];
            if (c && !c->block && c->val && core_key_eq(c, k_label_keys[k])) {
                core_unquote(c->val, c->val_n, out, cap);
                if (out[0]) return;
            }
        }
    }
}

static void core_emit_edit_lists(const sh_dt_node *blk, const char *prefix, sh_text_buf *out, int *first_list)
{
    if (!blk || !blk->block) return;
    int has_num = 0, item_cnt = 0;
    long num_val = 0, max_idx = -1;
    for (int i = 0; i < blk->nkids; i++) {
        const sh_dt_node *c = blk->kids[i];
        long idx = 0;
        if (!c) continue;
        if (!c->block && c->val && core_key_eq(c, "num")) {
            char tmp[32];
            core_unquote(c->val, c->val_n, tmp, sizeof tmp);
            char *ep = NULL;
            long parsed = strtol(tmp, &ep, 10);
            if (ep && ep != tmp && parsed >= 0) { has_num = 1; num_val = parsed; }
        } else if (core_is_item_key(c, &idx)) {
            item_cnt++;
            if (idx > max_idx) max_idx = idx;
        }
    }
    if (prefix && prefix[0] && (has_num || item_cnt > 0)) {
        long eff_num = has_num ? num_val : (max_idx + 1);
        if (eff_num < 0) eff_num = 0;
        sh_asset_json_key(out, prefix, *first_list ? 0 : 1);
        *first_list = 0;
        char nbuf[32];
        _snprintf_s(nbuf, sizeof nbuf, _TRUNCATE, "%ld", eff_num);
        sh_text_append(out, "{\"num\":", 7);
        sh_text_append_str(out, nbuf);
        sh_text_append_str(out, ",\"items\":[");
        int emitted = 0;
        for (long slot = 0; slot < eff_num && slot < 32; slot++) {
            char label[128] = "";
            for (int i = 0; i < blk->nkids; i++) {
                long idx = -1;
                if (core_is_item_key(blk->kids[i], &idx) && idx == slot) {
                    core_item_summary(blk->kids[i], label, sizeof label);
                    break;
                }
            }
            if (emitted++) sh_text_append(out, ",", 1);
            sh_asset_json_string(out, label);
        }
        sh_text_append_str(out, "]}");
    }
    for (int i = 0; i < blk->nkids; i++) {
        const sh_dt_node *c = blk->kids[i];
        if (!c || !c->block || !c->key || !c->key_n || core_is_item_key(c, NULL)) continue;
        char kname[128];
        core_unquote(c->key, c->key_n, kname, sizeof kname);
        if (!kname[0]) continue;
        char sub[384];
        if (prefix && prefix[0]) _snprintf_s(sub, sizeof sub, _TRUNCATE, "%s.%s", prefix, kname);
        else strncpy_s(sub, sizeof sub, kname, _TRUNCATE);
        core_emit_edit_lists(c, sub, out, first_list);
    }
}

static int core_extract_top_scalar(const sh_dt_node *root, const char *key, char *out, size_t cap)
{
    out[0] = '\0';
    if (!root) return 0;
    const sh_dt_node *scope = root;
    if (root->nkids == 1 && root->kids[0] && root->kids[0]->block) scope = root->kids[0];
    for (int i = 0; i < scope->nkids; i++) {
        const sh_dt_node *c = scope->kids[i];
        if (c && !c->block && c->val && core_key_eq(c, key)) {
            core_unquote(c->val, c->val_n, out, cap);
            return out[0] != '\0';
        }
    }
    return 0;
}

/* Walks an entityDef's inherit chain (up to 16 layers), merges its effective `edit` tree, and summarizes
 * inherited idList counts/labels plus inherited model/articulatedFigure paths for Studio's Decl analyzer. */
static int core_inherit_context(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap)
{
    if (!req || !req->name || !req->name[0])
        return sh_asset_fail(why, why_cap, "Choose an entity declaration to inspect.");
    char *layers[16];
    size_t lengths[16];
    size_t count = 0;
    char cur[256];
    char resolved_cls[128] = "";
    strncpy_s(cur, sizeof cur, req->name, _TRUNCATE);
    int flags = req->kind & (SH_ASSET_FLAG_CAMPAIGN | SH_ASSET_FLAG_SNAPMAP);

    while (cur[0] && count < 16) {
        sh_imgpreview_record rec;
        unsigned char *bytes = NULL;
        size_t len = 0;
        if (sh_asset_record(SH_ASSET_ENTITYDEF | flags, cur, SH_ASSETS_DECL_MAX, &rec, &bytes, &len) != SH_IMGPREVIEW_READ_OK &&
            (flags == 0 || sh_asset_record(SH_ASSET_ENTITYDEF, cur, SH_ASSETS_DECL_MAX, &rec, &bytes, &len) != SH_IMGPREVIEW_READ_OK)) {
            break;
        }
        layers[count] = (char *)bytes;
        lengths[count] = len;
        count++;

        char next_inh[256] = "";
        char cause[SH_DT_CAUSE_CAP];
        sh_dt *dt = sh_dt_parse((const char *)bytes, len, cause, sizeof cause);
        if (dt) {
            const sh_dt_node *root = sh_dt_root(dt);
            if (!resolved_cls[0]) core_extract_top_scalar(root, "class", resolved_cls, sizeof resolved_cls);
            core_extract_top_scalar(root, "inherit", next_inh, sizeof next_inh);
            sh_dt_free(dt);
        }
        if (!next_inh[0] || _stricmp(next_inh, cur) == 0) break;
        strncpy_s(cur, sizeof cur, next_inh, _TRUNCATE);
    }

    if (count == 0) {
        sh_text_append(out, "{", 1);
        sh_asset_json_key(out, "name", 0); sh_asset_json_string(out, req->name);
        sh_asset_json_key(out, "found", 1); sh_text_append_str(out, "false");
        sh_asset_json_key(out, "lists", 1); sh_text_append_str(out, "{}");
        sh_text_append(out, "}", 1);
        return 1;
    }

    size_t eff_len = 0;
    char *eff = sh_decl_text_effective_edit((const char *const *)layers, lengths, count, &eff_len);
    for (size_t i = 0; i < count; i++) free(layers[i]);

    char model[256] = "", af[256] = "";
    sh_dt *eff_dt = NULL;
    const sh_dt_node *edit_blk = NULL;
    if (eff && eff_len) {
        char cause[SH_DT_CAUSE_CAP];
        eff_dt = sh_dt_parse(eff, eff_len, cause, sizeof cause);
        if (eff_dt) {
            const sh_dt_node *r = sh_dt_root(eff_dt);
            edit_blk = r ? sh_dt_child((sh_dt_node *)r, "edit") : NULL;
            if (edit_blk) {
                sh_dt_node *rmi = sh_dt_child((sh_dt_node *)edit_blk, "renderModelInfo");
                sh_dt_node *mdl = rmi ? sh_dt_child(rmi, "model") : NULL;
                if (mdl && !mdl->block && mdl->val) core_unquote(mdl->val, mdl->val_n, model, sizeof model);
                sh_dt_node *afp = sh_dt_child((sh_dt_node *)edit_blk, "afProperties");
                sh_dt_node *afd = afp ? sh_dt_child(afp, "articulatedFigure") : NULL;
                if (afd && !afd->block && afd->val) core_unquote(afd->val, afd->val_n, af, sizeof af);
            }
        }
    }

    sh_text_append(out, "{", 1);
    sh_asset_json_key(out, "name", 0);      sh_asset_json_string(out, req->name);
    sh_asset_json_key(out, "found", 1);     sh_text_append_str(out, "true");
    sh_asset_json_key(out, "className", 1); sh_asset_json_string(out, resolved_cls);
    sh_asset_json_key(out, "model", 1);     sh_asset_json_string(out, model);
    sh_asset_json_key(out, "af", 1);        sh_asset_json_string(out, af);
    sh_asset_json_key(out, "lists", 1);     sh_text_append(out, "{", 1);
    int first_list = 1;
    if (edit_blk) core_emit_edit_lists(edit_blk, "", out, &first_list);
    sh_text_append(out, "}", 1);
    sh_text_append(out, "}", 1);

    if (eff_dt) sh_dt_free(eff_dt);
    free(eff);
    return 1;
}

static const sh_asset_action g_core_actions[] = {
    { "info",            core_info },
    { "hex",             core_hex  },
    { "inherit_context", core_inherit_context },
    { NULL, NULL }
};

const sh_asset_stage sh_asset_stage_core = { "core", g_core_actions };
