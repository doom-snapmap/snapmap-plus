/* Reflection queries for console output, class/inherit validation, and asset metadata.
 * Dependencies resolve at installation. Guarded, bounded record walks return
 * unavailable or partial results when engine data cannot be read. */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <limits.h>
#include <string.h>
#include "typeinfo.h"
#include "modserve.h"
#include "snapmap_plus_iface.h"   /* the packed lists are interface text */
#include "commands.h"
#include "clipboard.h"
#include "backend_log.h"
#include "engine_globals.h"
#include "class_universe.h"
#include "engine_build.h"
#include "imgpreview.h"
#include "decl_tree.h"
#include "decl_text.h"
#include "entitydef_layout.h"

/* Engine call contracts. */

/* Decode the decl-manager accessor from a signed call site. Its own lazy-init
 * prologue is shared by other functions, so a prologue-only pattern is ambiguous. */
typedef void *(*declmgr_getter_fn)(void);

/* Decl-manager vtable +0x80 returns its reflection context. */
#define VSLOT_REFLECT_ACCESSOR  0x80

/* Three-argument type lookup returns a record, despite a void decompiler label.
 * A missing type returns NULL. */
typedef void *(*find_typeinfo_fn)(void *reflect, const char *name, void *scope);

typedef void *(*find_enum_fn)(void *reflect, const char *name);

/* Reflection field layout: array@record+0x20, stride 0x48 and name@field+0x10 are used by type lookup;
 * the other offsets are unchecked. */
#define REC_FIELDS_OFF      0x20    /* type record -> field array */
#define REC_SUPER_OFF       0x08    /* superclass name */
#define FIELD_STRIDE        0x48    /* field-record stride */
#define FIELD_NAME_OFF      0x10    /* field name; NULL or empty terminates */
#define FIELD_OFFSET_OFF    0x18    /* field offset */
#define FIELD_SIZE_OFF      0x1c    /* field size */
#define FIELD_VARTYPE_OFF   0x00    /* primary type string */
#define FIELD_VAROPS_OFF    0x08    /* pointer/array qualifier */
#define FIELD_COMMENT_OFF   0x28    /* field comment */
#define FIELD_GETTER_OFF    0x30    /* a bit field's getter (size is minus the width), NULL otherwise */
#define FIELD_SETTER_OFF    0x38    /* its setter */

/* Enum array/stride/member offsets follow enum lookup; the name offset is unchecked. */
#define ENUM_NAME_OFF       0x00    /* enum name */
#define ENUM_MEMBERS_OFF    0x10    /* member array */
#define ENUM_MEMBER_STRIDE  0x10    /* enum-member stride */
#define EMEMBER_NAME_OFF    0x00    /* member name; NULL terminates */
#define EMEMBER_VALUE_OFF   0x08    /* unsigned member value */

/* Bound unterminated field and enum records. */
#define TI_WALK_CAP   4096u

/* Cached dependencies. */


typedef void *(*decl_find_fn)(void *ctx, const char *name);

static const uint8_t   *g_doom_base    = NULL;
static find_typeinfo_fn g_find_type    = NULL;
static find_enum_fn     g_find_enum    = NULL;
static volatile LONG    g_installed    = 0;

/* Unresolved dependencies stay NULL; consumers decline rather than use raw RVAs. */
static declmgr_getter_fn g_declmgr_getter   = NULL;   /* "declmgr_accessor": a code address */
static const uint8_t    *g_validator_mgr    = NULL;   /* "validator_manager": a slot, deref lazily */
static void             *g_resource_mgr_ctx = NULL;   /* "resource_manager_ctx": the object */
static const uint8_t    *g_type_container   = NULL;   /* "type_container": the reflection container */
static decl_find_fn      g_decl_find        = NULL;   /* sig "DeclPureFind" */

/* Shared guarded accessor for reflection, apply, and event-manager consumers. */
void *sh_typeinfo_get_declmgr(void)
{
    if (!g_declmgr_getter) return NULL;
    __try {
        return g_declmgr_getter();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return NULL;
    }
}

/* Reach reflection through declMgr vtable +0x80; return NULL on failure. */
static void *ti_get_reflect(void)
{
    void *declmgr = sh_typeinfo_get_declmgr();
    if (!declmgr) return NULL;
    __try {
        const uint8_t *vtbl = *(const uint8_t * const *)declmgr;
        if (!vtbl) return NULL;
        typedef void *(*reflect_fn)(void *self);
        reflect_fn fn = *(reflect_fn const *)(vtbl + VSLOT_REFLECT_ACCESSOR);
        if (!fn) return NULL;
        return fn(declmgr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return NULL;
    }
}

void *sh_typeinfo_get_reflect(void)
{return ti_get_reflect();}

/* Enumerate decl-type instance names through reflection's silent enum lookup.
 * GetDeclsOfType serves asset classes and logs errors for these names. Pack
 * NUL-separated strings with a double-NUL terminator; preserve partial output. */
int sh_typeinfo_enum_decls_of_type(const char *declType, char **out, int *out_count)
{
    sh_ti_pack pack = { NULL, 0, 0, 0 };
    if (out_count) *out_count = 0;
    if (out) *out = NULL;
    if (!declType || !declType[0] || !out || !g_find_enum) return 0;

    void *reflect = ti_get_reflect();
    if (!reflect) return 0;
    void *node = NULL;
    __try { node = g_find_enum(reflect, declType); }
    __except (EXCEPTION_EXECUTE_HANDLER) { node = NULL; }
    if (!node) return 0;

    int names = 0;
    __try {
        void **list = *(void ***)((const uint8_t *)node + 0x10);
        for (uint32_t i = 0; list && i < TI_WALK_CAP; i++) {
            const char *nm = (const char *)list[(size_t)i * 2];
            if (!nm) break;
            if (!nm[0]) continue;
            if (!sh_ti_pack_put(&pack, nm)) break;
            names++;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { /* keep whatever we copied before the fault */ }
    return sh_ti_pack_finish(&pack, names, out, out_count);
}

/* FindTypeInfoByName(reflect, name, NULL) -> rec*, SEH-guarded. NULL on any fault / missing sig. */
static void *ti_find_type(void *reflect, const char *name)
{
    if (!g_find_type || !reflect || !name) return NULL;
    __try {
        return g_find_type(reflect, name, NULL);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return NULL;
    }
}

/* FindEnumByName(reflect, name) -> enumRec*, SEH-guarded. NULL on any fault / missing sig. */
static void *ti_find_enum(void *reflect, const char *name)
{
    if (!g_find_enum || !reflect || !name) return NULL;
    __try {
        return g_find_enum(reflect, name);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return NULL;
    }
}

/* SEH-guarded scalar/pointer reads at record+offset. NULL/0 on any fault. */
static const char *ti_read_cstr(const void *base, size_t off)
{
    __try { return *(const char * const *)((const uint8_t *)base + off); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return NULL; }
}
static void *ti_read_ptr(const void *base, size_t off)
{
    __try { return *(void * const *)((const uint8_t *)base + off); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return NULL; }
}
static int ti_read_u32(const void *base, size_t off, uint32_t *out)
{
    __try { *out = *(const uint32_t *)((const uint8_t *)base + off); return 1; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

/* Walk superclass names (at most 64) as the decl validator does, so a definite mismatch is rejected before
 * a reparse whose Error(6) the engine catches beyond frame recovery. Returns 1 match, 0 mismatch or unknown
 * type, -1 when reflection is unavailable (callers must not reject on -1). */
/* The validator reflects through manager vtable +0x258, which includes SnapMap classes declMgr +0x80 misses;
 * the slot resolves through its global anchor, falling back to the decl-manager context. */
#define VSLOT_VALIDATOR_REFLECT   SH_VALIDATOR_REFLECT_SLOT
static void *ti_get_validator_reflect(void)
{
    if (!g_validator_mgr) return NULL;
    __try {
        void *mgr = *(void * const *)g_validator_mgr;
        if (!mgr) return NULL;
        const uint8_t *vtbl = *(const uint8_t * const *)mgr;
        if (!vtbl) return NULL;
        typedef void *(*reflect_fn)(void *self);
        reflect_fn fn = *(reflect_fn const *)(vtbl + VSLOT_VALIDATOR_REFLECT);
        if (!fn) return NULL;
        return fn(mgr);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return NULL; }
}

static const uint8_t *ti_type_array_base(void);
static int ti_derives_by_records(const char *className, const char *baseName);

int sh_typeinfo_class_derives(const char *className, const char *baseName)
{
    if (!className || !baseName || !className[0] || !baseName[0]) return -1;
    void *reflect = ti_get_validator_reflect();      /* the validator's context (resolves SnapMap classes) */
    if (!reflect) reflect = ti_get_reflect();        /* fallback: the declMgr->[+0x80] reflect */
    /* Off the main thread the accessors answer nothing; the type records hold the same chain. */
    if (!reflect) return ti_derives_by_records(className, baseName);
    const char *cur = className;
    for (int i = 0; i < 64 && cur && cur[0]; i++) {
        if (strcmp(cur, baseName) == 0) return 1;
        void *rec = ti_find_type(reflect, cur);
        if (!rec) return 0;                                /* An unknown class cannot establish ancestry. */
        cur = ti_read_cstr(rec, REC_SUPER_OFF);
    }
    return 0;
}

/* Find the inherit declaration through the read-only hash lookup and copy className@+0x60; load-or-create is
 * avoided because unresolved names reach engine fatal paths. Returns NULL if unavailable (the compatibility guard then opens). */
#define DECL_CLASSNAME_OFF     0x60u        /* idDeclEntityDef.className char* (vtbl+0xb0 = return *(this+0x60)) */
#define TI_ARCHIVE_DECL_MAX    (1024u * 1024u)
#define TI_INHERIT_DEPTH_MAX   24

static int ti_dt_unquote(const sh_dt_node *n, char *out, size_t cap)
{
    size_t len;
    if (!n || !n->val || n->val_n < 3 || n->val[0] != '"' || n->val[n->val_n - 1] != '"') return 0;
    len = n->val_n - 2;
    if (!len || len >= cap) return 0;
    memcpy(out, n->val + 1, len);
    out[len] = '\0';
    return 1;
}

/* Resolve class / visual model from the installed archive (SnapMap + Campaign/MP gameresources)
 * when the entityDef has not yet been loaded into g_resource_mgr_ctx. */
static sh_dt *ti_source_entitydef(const char *name)
{
    unsigned char *bytes = NULL;
    size_t len = 0;
    if (!_strnicmp(name, "mods/", 5)) return sh_modserve_inherit_decl(name);
    if (!sh_imgpreview_read_payload(SH_ASSET_ENTITYDEF, name, TI_ARCHIVE_DECL_MAX, &bytes, &len)) return NULL;
    sh_dt *tree = sh_dt_parse((const char *)bytes, len, NULL, 0);
    free(bytes);
    return tree;
}

static int ti_source_inherit_base(const char *inheritName, char *buf, size_t cap)
{
    char seen[TI_INHERIT_DEPTH_MAX][256];
    char cur[256];
    int depth, i;
    if (!inheritName || !inheritName[0] || strlen(inheritName) >= sizeof cur) return 0;
    strcpy_s(cur, sizeof cur, inheritName);
    for (depth = 0; depth < TI_INHERIT_DEPTH_MAX; depth++) {
        sh_dt *t;
        sh_dt_node *r, *cls_node, *inh_node;
        char next[256];
        int has_cls = 0, has_next = 0;
        for (i = 0; i < depth; i++)
            if (_stricmp(seen[i], cur) == 0) return 0;
        strcpy_s(seen[depth], sizeof seen[depth], cur);
        t = ti_source_entitydef(cur);
        if (!t) return 0;
        r = sh_dt_root(t);
        cls_node = sh_dt_child(r, "class");
        if (ti_dt_unquote(cls_node, buf, cap)) has_cls = 1;
        else {
            inh_node = sh_dt_child(r, "inherit");
            has_next = ti_dt_unquote(inh_node, next, sizeof next);
        }
        sh_dt_free(t);
        if (has_cls) return 1;
        if (!has_next) return 0;
        strcpy_s(cur, sizeof cur, next);
    }
    return 0;
}

static int ti_archive_inherit_model(const char *inheritName, char *buf, size_t cap)
{
    char seen[TI_INHERIT_DEPTH_MAX][256];
    char cur[256], rm_model[512] = "", att_model[512] = "";
    int depth, i, have_hide = 0, hide_rm = 0;
    const char *chosen;
    if (!inheritName || !inheritName[0] || strlen(inheritName) >= sizeof cur) return 0;
    strcpy_s(cur, sizeof cur, inheritName);
    for (depth = 0; depth < TI_INHERIT_DEPTH_MAX; depth++) {
        unsigned char *bytes = NULL;
        size_t len = 0;
        sh_dt *t;
        sh_dt_node *r, *edit, *h, *rmi, *att, *it0, *m, *inh_node;
        char tmp[512], next[256];
        int has_next = 0;
        for (i = 0; i < depth; i++)
            if (_stricmp(seen[i], cur) == 0) break;
        if (i < depth) break;
        strcpy_s(seen[depth], sizeof seen[depth], cur);
        if (!sh_imgpreview_read_payload(SH_ASSET_ENTITYDEF, cur, TI_ARCHIVE_DECL_MAX, &bytes, &len) || !bytes)
            break;
        t = sh_dt_parse((const char *)bytes, len, NULL, 0);
        r = sh_dt_root(t);
        edit = sh_dt_child(r, "edit");
        if (!have_hide && (h = sh_dt_child(edit, "hideRenderModel")) != NULL && h->val) {
            if (h->val_n == 4 && _strnicmp(h->val, "true", 4) == 0) { hide_rm = 1; have_hide = 1; }
            else if (h->val_n == 5 && _strnicmp(h->val, "false", 5) == 0) { hide_rm = 0; have_hide = 1; }
        }
        if (!rm_model[0] && (rmi = sh_dt_child(edit, "renderModelInfo")) != NULL) {
            m = sh_dt_child(rmi, "model");
            if (ti_dt_unquote(m, tmp, sizeof tmp) && _stricmp(tmp, "_empty") != 0)
                strcpy_s(rm_model, sizeof rm_model, tmp);
        }
        if (!att_model[0] && (att = sh_dt_child(edit, "attachments")) != NULL &&
            (it0 = sh_dt_child(att, "item[0]")) != NULL) {
            m = sh_dt_child(it0, "renderModel");
            if (ti_dt_unquote(m, tmp, sizeof tmp) && _stricmp(tmp, "_empty") != 0)
                strcpy_s(att_model, sizeof att_model, tmp);
        }
        inh_node = sh_dt_child(r, "inherit");
        has_next = ti_dt_unquote(inh_node, next, sizeof next);
        sh_dt_free(t);
        free(bytes);
        if (!has_next) break;
        strcpy_s(cur, sizeof cur, next);
    }
    chosen = (hide_rm && att_model[0]) ? att_model : (rm_model[0] ? rm_model : att_model);
    if (!chosen[0] || strlen(chosen) >= cap) return 0;
    strcpy_s(buf, cap, chosen);
    return 1;
}

const char *sh_typeinfo_inherit_base(const char *inheritName, char *buf, size_t cap)
{
    if (buf && cap) buf[0] = '\0';
    if (!inheritName || !inheritName[0] || !buf || cap < 2) return NULL;
    if (!_strnicmp(inheritName, "mods/", 5))
        return ti_source_inherit_base(inheritName, buf, cap) ? buf : NULL;
    if (g_resource_mgr_ctx && g_decl_find) {
        __try {
            void *decl = g_decl_find(g_resource_mgr_ctx, inheritName);
            if (decl) {
                const char *cn = *(const char * const *)((const uint8_t *)decl + DECL_CLASSNAME_OFF);
                if (cn && cn[0]) {
                    lstrcpynA(buf, cn, (int)cap);
                    if (buf[0]) return buf;
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) { buf[0] = '\0'; }
    }
    if (ti_source_inherit_base(inheritName, buf, cap) && buf[0]) return buf;
    buf[0] = '\0';
    return NULL;
}

/* Resolved-text idStr@+0x130 has its data pointer at +0x140. */
#define DECL_RESOLVED_TEXT_CAP (4u * 1024u * 1024u)

static int ti_word_char(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}

static int ti_token_at(const char *text, size_t len, size_t at, const char *token)
{
    size_t n = strlen(token);
    if (at + n > len || _strnicmp(text + at, token, n) != 0) return 0;
    if (at && ti_word_char((unsigned char)text[at - 1])) return 0;
    if (at + n < len && ti_word_char((unsigned char)text[at + n])) return 0;
    return 1;
}

static int ti_model_from_resolved_text(const char *text, size_t len, char *out, size_t cap)
{
    size_t block_start = len, block_end = len;
    for (size_t i = 0; i < len; ++i) {
        if (!ti_token_at(text, len, i, "renderModelInfo")) continue;
        size_t p = i + strlen("renderModelInfo");
        while (p < len && text[p] != '{' && text[p] != '\n' && text[p] != '\r') ++p;
        if (p >= len || text[p] != '{') continue;
        block_start = p + 1;
        int depth = 1, quote = 0, escape = 0;
        for (++p; p < len; ++p) {
            unsigned char c = (unsigned char)text[p];
            if (quote) {
                if (escape) escape = 0;
                else if (c == '\\') escape = 1;
                else if (c == '"') quote = 0;
            } else if (c == '"') quote = 1;
            else if (c == '{') depth++;
            else if (c == '}' && --depth == 0) { block_end = p; break; }
        }
        if (block_end != len) break;
    }
    if (block_start >= block_end) return 0;

    for (size_t i = block_start; i < block_end; ++i) {
        if (!ti_token_at(text, block_end, i, "model")) continue;
        size_t p = i + 5u;
        while (p < block_end && (text[p] == ' ' || text[p] == '\t' || text[p] == '\r' || text[p] == '\n')) ++p;
        if (p < block_end && text[p] == '=') {
            ++p;
            while (p < block_end && (text[p] == ' ' || text[p] == '\t' || text[p] == '\r' || text[p] == '\n')) ++p;
        }
        int quoted = p < block_end && text[p] == '"';
        if (quoted) ++p;
        size_t start = p;
        while (p < block_end && ((quoted && text[p] != '"') ||
               (!quoted && text[p] != ' ' && text[p] != '\t' && text[p] != '\r' &&
                text[p] != '\n' && text[p] != ';' && text[p] != '}'))) ++p;
        size_t n = p - start;
        if (n > 0 && n < cap) {
            memcpy(out, text + start, n); out[n] = '\0';
            return 1;
        }
    }
    return 0;
}

int sh_typeinfo_inherit_model(const char *inheritName, char *buf, size_t cap)
{
    if (buf && cap) buf[0] = '\0';
    if (!inheritName || !inheritName[0] || !buf || cap < 2) return 0;
    if (g_resource_mgr_ctx && g_decl_find) {
        __try {
            const uint8_t *decl = (const uint8_t *)g_decl_find(g_resource_mgr_ctx, inheritName);
            if (decl) {
                const char *text = *(const char * const *)(decl + SH_ENTITYDEF_EDIT_TEXT);
                if (text) {
                    size_t len = 0;
                    while (len < DECL_RESOLVED_TEXT_CAP && text[len]) ++len;
                    if (len > 0 && len < DECL_RESOLVED_TEXT_CAP &&
                        ti_model_from_resolved_text(text, len, buf, cap) &&
                        _stricmp(buf, "_empty") != 0)
                        return 1;
                    buf[0] = '\0';
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) { buf[0] = '\0'; }
    }
    return ti_archive_inherit_model(inheritName, buf, cap);
}

/* Copy a single native layer while its pointers are in scope. An expanded layer
 * already contains all its ancestors. An unparsed declaration needs source text. */
static char *ti_native_edit(const char *name, char *parent, size_t cap, size_t *length)
{
    char *copy = NULL;
    if (!g_resource_mgr_ctx || !g_decl_find) return NULL;
    __try {
        const uint8_t *decl = g_decl_find(g_resource_mgr_ctx, name);
        if (!decl || (decl[0x2c] & 3)) return NULL;
        const char *text = *(const char *const *)(decl + SH_ENTITYDEF_EDIT_TEXT);
        if (!text || !*text) return NULL;
        size_t len = strnlen(text, DECL_RESOLVED_TEXT_CAP);
        if (len == DECL_RESOLVED_TEXT_CAP) return NULL;
        if (!decl[SH_ENTITYDEF_EXPANDED]) {
            const char *base = *(const char *const *)(decl + SH_ENTITYDEF_PARENT_NAME);
            if (!base || !*base) {
                const uint8_t *linked = *(const uint8_t *const *)(decl + SH_ENTITYDEF_PARENT);
                if (linked) base = *(const char *const *)(linked + 8);
            }
            if (base && strnlen(base, cap) >= cap) return NULL;
            if (base) strcpy_s(parent, cap, base);
        }
        copy = malloc(len + 1);
        if (copy) { memcpy(copy, text, len + 1); *length = len; }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        free(copy);
        return NULL;
    }
    return copy;
}

char *sh_typeinfo_inherit_text(const char *inheritName, size_t *length)
{
    char seen[TI_INHERIT_DEPTH_MAX][256], name[256], parent[256];
    char *layers[TI_INHERIT_DEPTH_MAX], *result = NULL;
    size_t lengths[TI_INHERIT_DEPTH_MAX], count = 0;
    *length = 0;
    if (!inheritName || !*inheritName || strlen(inheritName) >= sizeof name) return NULL;
    strcpy_s(name, sizeof name, inheritName);
    while (count < TI_INHERIT_DEPTH_MAX) {
        for (size_t i = 0; i < count; ++i) if (!_stricmp(seen[i], name)) goto done;
        strcpy_s(seen[count], sizeof seen[count], name);
        parent[0] = 0;
        char *text = ti_native_edit(name, parent, sizeof parent, &lengths[count]);
        if (!text) {
            sh_dt *tree = ti_source_entitydef(name);
            if (!tree) break;
            sh_dt_node *inh = sh_dt_child(sh_dt_root(tree), "inherit");
            parent[0] = 0;
            if (!inh || (inh->val_n == 2 && !memcmp(inh->val, "\"\"", 2)) ||
                ti_dt_unquote(inh, parent, sizeof parent))
                text = sh_dt_text(tree, &lengths[count]);
            sh_dt_free(tree);
            if (!text) break;
        }
        layers[count++] = text;
        if (!parent[0]) {
            result = sh_decl_text_effective_edit((const char *const *)layers, lengths, count, length);
            break;
        }
        strcpy_s(name, sizeof name, parent);
    }
done:
    while (count) free(layers[--count]);
    return result;
}

/* Reflection types form a NULL-name-terminated array at container+0x20, stride 0x38, name@+0, superclass@+8
 * (the layout FindTypeInfoByName uses). */
#define REGISTRY_TYPEBASE_OFF   0x20      /* container P -> type-record array base (*(P+0x20)) */
#define REGISTRY_RECORD_STRIDE  0x38      /* per-record stride */
#define REGISTRY_NAME_OFF       0x00      /* record -> className char* (NULL name terminates the array) */
#define REGISTRY_SUPER_OFF      0x08      /* record -> superclass name char* ("" for a root) */
#define REGISTRY_WALK_CAP       65536u    /* Bound invalid or unterminated arrays. */

/* Prefer the reflection container. When the accessor is unavailable on the UI
 * thread, read the signed static container directly. Both yield array@P+0x20. */
static const uint8_t *ti_type_array_base(void)
{
    const uint8_t *P = NULL;
    void *reflect = ti_get_reflect();
    if (reflect) {
        __try { P = *(const uint8_t * const *)reflect; }
        __except (EXCEPTION_EXECUTE_HANDLER) { P = NULL; }
    }
    if (P == NULL) P = g_type_container;              /* UI-thread fallback (the signed fixed global) */
    if (P == NULL) return NULL;
    const uint8_t *B = NULL;
    __try { B = *(const uint8_t * const *)(P + REGISTRY_TYPEBASE_OFF); }
    __except (EXCEPTION_EXECUTE_HANDLER) { B = NULL; }
    return B;
}

/* The superclass of `name` from the type records, or NULL. */
static const char *ti_record_super(const uint8_t *B, const char *name)
{
    __try {
        for (uint32_t i = 0; i < REGISTRY_WALK_CAP; i++) {
            const uint8_t *rec = B + (size_t)i * REGISTRY_RECORD_STRIDE;
            const char *n = *(const char * const *)(rec + REGISTRY_NAME_OFF);
            if (n == NULL) break;
            if (strcmp(n, name) == 0) return *(const char * const *)(rec + REGISTRY_SUPER_OFF);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return NULL;
}

/* sh_typeinfo_class_derives through the type records: 1, 0, or -1 when no
 * records can be read. */
static int ti_derives_by_records(const char *className, const char *baseName)
{
    const uint8_t *B = ti_type_array_base();
    const char *cur = className;
    if (!B) return -1;
    for (int i = 0; i < 64 && cur && cur[0]; i++) {
        if (strcmp(cur, baseName) == 0) return 1;
        cur = ti_record_super(B, cur);
    }
    return 0;
}

/* The registry's records up to its NULL name, at most REGISTRY_WALK_CAP (a
 * guard against reading past an unterminated array, not a count of its own). */
static int ti_registry_count(const uint8_t *B)
{
    int n = 0;
    __try {
        for (uint32_t i = 0; i < REGISTRY_WALK_CAP; i++, n++)
            if (*(const char * const *)(B + (size_t)i * REGISTRY_RECORD_STRIDE + REGISTRY_NAME_OFF) == NULL) break;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return n;
}

int sh_typeinfo_collect_classnames(const char ***out)
{
    const uint8_t *B;
    const char **names;
    int n = 0, count;
    if (!out) return -1;
    *out = NULL;
    if ((B = ti_type_array_base()) == NULL) return -1;
    count = ti_registry_count(B);
    if ((names = (const char **)malloc(((size_t)count + 1) * sizeof *names)) == NULL) return -1;
    __try {
        for (; n < count; n++)
            names[n] = *(const char * const *)(B + (size_t)n * REGISTRY_RECORD_STRIDE + REGISTRY_NAME_OFF);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        /* Keep the records collected before a memory fault. */
    }
    *out = names;
    return n;
}

int sh_typeinfo_collect_records(sh_ti_record **out)
{
    const uint8_t *B;
    sh_ti_record *recs;
    int n = 0, count;
    if (!out) return -1;
    *out = NULL;
    if ((B = ti_type_array_base()) == NULL) return -1;
    count = ti_registry_count(B);
    if ((recs = (sh_ti_record *)malloc(((size_t)count + 1) * sizeof *recs)) == NULL) return -1;
    __try {
        for (; n < count; n++) {
            const uint8_t *rec = B + (size_t)n * REGISTRY_RECORD_STRIDE;
            recs[n].name  = *(const char * const *)(rec + REGISTRY_NAME_OFF);
            recs[n].super = *(const char * const *)(rec + REGISTRY_SUPER_OFF);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    *out = recs;
    return n;
}

/* Classes and enums by name, for the script layer's reflection. */
#define REC_SIZE_OFF        0x10    /* type record -> the class's size in bytes (int) */

/* Recently looked-up classes: a field walk asks for the same records repeatedly. Each entry counts the leading
 * fields already seen to have a name, so a walk checks each field once. */
#define REC_CACHE 64
typedef struct ti_rec_entry { char name[160]; void *rec; uint32_t named; } ti_rec_entry;
static ti_rec_entry g_recs[REC_CACHE];
static unsigned g_rec_next;

static ti_rec_entry *ti_class_entry(const char *name)
{
    void *reflect, *rec;
    ti_rec_entry *e;
    unsigned i;
    if (!name || !name[0]) return NULL;
    for (i = 0; i < REC_CACHE; i++)
        if (g_recs[i].rec && !strcmp(g_recs[i].name, name)) return &g_recs[i];
    if (strlen(name) >= sizeof g_recs[0].name) return NULL;
    reflect = ti_get_reflect();
    rec = reflect ? ti_find_type(reflect, name) : NULL;
    if (!rec) return NULL;
    e = &g_recs[g_rec_next++ % REC_CACHE];
    strcpy_s(e->name, sizeof e->name, name);
    e->rec = rec;
    e->named = 0;
    return e;
}

static void *ti_class_record(const char *name)
{
    ti_rec_entry *e = ti_class_entry(name);
    return e ? e->rec : NULL;
}

int sh_typeinfo_class(const char *name, uint32_t *size, const char **super)
{
    void *rec = ti_class_record(name);
    uint32_t n = 0;
    if (!rec) return 0;
    if (size) { if (!ti_read_u32(rec, REC_SIZE_OFF, &n)) return 0; *size = n; }
    if (super) { const char *s2 = ti_read_cstr(rec, REC_SUPER_OFF); *super = s2 ? s2 : ""; }
    return 1;
}

int sh_typeinfo_class_field(const char *name, uint32_t index, sh_ti_field *out)
{
    ti_rec_entry *e = ti_class_entry(name);
    void *rec = e ? e->rec : NULL;
    const uint8_t *fields, *f;
    uint32_t i;
    if (!rec || !out) return 0;
    fields = (const uint8_t *)ti_read_ptr(rec, REC_FIELDS_OFF);
    if (!fields) return 0;
    /* the array ends at the first field without a name: never read past it */
    for (i = e->named; i <= index; i++) {
        const char *fname = ti_read_cstr(fields + (size_t)i * FIELD_STRIDE, FIELD_NAME_OFF);
        if (!fname || !fname[0]) return 0;
        e->named = i + 1;
    }
    f = fields + (size_t)index * FIELD_STRIDE;
    out->name = ti_read_cstr(f, FIELD_NAME_OFF);
    out->type = ti_read_cstr(f, FIELD_VARTYPE_OFF);
    out->ops = ti_read_cstr(f, FIELD_VAROPS_OFF);
    if (!out->type) out->type = "";
    if (!out->ops) out->ops = "";
    out->offset = out->size = 0;
    ti_read_u32(f, FIELD_OFFSET_OFF, &out->offset);
    ti_read_u32(f, FIELD_SIZE_OFF, &out->size);
    out->getter = out->setter = NULL;
    if ((int32_t)out->size < 0) {
        out->getter = ti_read_ptr(f, FIELD_GETTER_OFF);
        out->setter = ti_read_ptr(f, FIELD_SETTER_OFF);
    }
    return 1;
}

int sh_typeinfo_enum_member(const char *name, uint32_t index, const char **member, long long *value)
{
    void *reflect = ti_get_reflect(), *en;
    const uint8_t *members, *m;
    uint32_t i;
    if (!reflect || !name || !name[0]) return 0;
    en = ti_find_enum(reflect, name);
    if (!en) return 0;
    members = (const uint8_t *)ti_read_ptr(en, ENUM_MEMBERS_OFF);
    if (!members) return 0;
    for (i = 0; i <= index; i++) {
        const char *mn = ti_read_cstr(members + (size_t)i * ENUM_MEMBER_STRIDE, EMEMBER_NAME_OFF);
        if (!mn || !mn[0]) return 0;
    }
    m = members + (size_t)index * ENUM_MEMBER_STRIDE;
    if (member) *member = ti_read_cstr(m, EMEMBER_NAME_OFF);
    if (value) {
        uint32_t v = 0;                        /* the engine keeps the value in 32 bits */
        if (!ti_read_u32(m, EMEMBER_VALUE_OFF, &v)) return 0;
        *value = (long long)(int32_t)v;
    }
    return 1;
}

/* The enum record holds {name, flags, members}; members are {name, value} pairs ending in a NULL name (as
 * FindEnumByName reads them on both renderers, 13954591). The extension is a product-owned copy with the new
 * members before the terminator, and the record is pointed at it; the game's array is never written. */
typedef struct ti_member { const char *name; uint64_t value; } ti_member;

int sh_typeinfo_enum_extend(const char *name, const char *const *names, const long long *values, int n)
{
    void *reflect = ti_get_reflect(), *en;
    const uint8_t *members;
    ti_member *copy;
    uint32_t have = 0, i;
    int add = 0, k;
    DWORD old;
    if (!reflect || !name || n < 0) return -1;
    en = ti_find_enum(reflect, name);
    if (!en || !(members = (const uint8_t *)ti_read_ptr(en, ENUM_MEMBERS_OFF))) return -1;
    while (have < TI_WALK_CAP && ti_read_cstr(members + (size_t)have * ENUM_MEMBER_STRIDE, EMEMBER_NAME_OFF)) have++;
    if (have >= TI_WALK_CAP) return 0;
    copy = (ti_member *)calloc((size_t)have + (size_t)n + 1, sizeof *copy);
    if (!copy) return 0;
    for (i = 0; i < have; i++) {
        uint32_t v = 0;
        copy[i].name = ti_read_cstr(members + (size_t)i * ENUM_MEMBER_STRIDE, EMEMBER_NAME_OFF);
        (void)ti_read_u32(members + (size_t)i * ENUM_MEMBER_STRIDE, EMEMBER_VALUE_OFF, &v);
        copy[i].value = v;
    }
    for (k = 0; k < n; k++) {
        int held = 0;
        if (!names[k] || !names[k][0]) continue;
        for (i = 0; i < have + (uint32_t)add && !held; i++) held = !_stricmp(copy[i].name, names[k]);
        if (held) continue;                    /* already a member (a second install): nothing to add */
        copy[have + (uint32_t)add].name = names[k];
        copy[have + (uint32_t)add].value = (uint32_t)values[k];
        add++;
    }
    if (!add) { free(copy); return 0; }
    if (!VirtualProtect((uint8_t *)en + ENUM_MEMBERS_OFF, sizeof(void *), PAGE_READWRITE, &old)) { free(copy); return 0; }
    __try { *(ti_member **)((uint8_t *)en + ENUM_MEMBERS_OFF) = copy; }
    __except (EXCEPTION_EXECUTE_HANDLER) { add = 0; }
    VirtualProtect((uint8_t *)en + ENUM_MEMBERS_OFF, sizeof(void *), old, &old);
    if (!add) free(copy);                      /* kept for the session once the record points at it */
    return add;
}

char *sh_typeinfo_loaded_inherits(void)
{
    return sh_modserve_resource_names(g_resource_mgr_ctx);
}

int sh_ti_pack_put(sh_ti_pack *p, const char *name)
{
    size_t n = strlen(name);
    if (p->failed) return 0;
    if (p->len + n + 2 > p->cap) {   /* the name, its NUL and the closing empty name */
        size_t cap = p->cap ? p->cap : 4096;
        char *grown;
        while (p->len + n + 2 > cap) cap *= 2;
        grown = p->text ? (char *)HeapReAlloc(GetProcessHeap(), 0, p->text, cap)
                        : (char *)HeapAlloc(GetProcessHeap(), 0, cap);
        if (!grown) { p->failed = 1; return 0; }
        p->text = grown;
        p->cap = cap;
    }
    memcpy(p->text + p->len, name, n + 1);
    p->len += n + 1;
    return 1;
}

int sh_ti_pack_finish(sh_ti_pack *p, int names, char **out, int *out_count)
{
    if (out_count) *out_count = 0;
    if (out) *out = NULL;
    if (p->failed || names <= 0 || !p->text || !out) {
        sh_iface_text_free(p->text);
        memset(p, 0, sizeof *p);
        return 0;
    }
    p->text[p->len] = '\0';   /* the empty name that ends the list */
    *out = p->text;
    if (out_count) *out_count = names;
    memset(p, 0, sizeof *p);
    return 1;
}

/* Console handlers registered in commands.c. */

/* Print one reflected field's size and offset. */
void h_cs_fieldinfo(idCmdArgs *a)
{
    const char *type  = cmd_argv(a, 1);
    const char *field = cmd_argv(a, 2);
    if (type == NULL || field == NULL) {
        sh_printf("usage: cs_fieldinfo <type> <field>\n");
        return;
    }

    void *reflect = ti_get_reflect();
    if (reflect == NULL) {
        sh_printf("cs_fieldinfo: type manager unavailable.\n");
        return;
    }

    void *rec = ti_find_type(reflect, type);
    if (rec == NULL) {
        sh_printf("cs_fieldinfo: couldn't find type '%s'.\n", type);
        return;
    }

    const uint8_t *fields = (const uint8_t *)ti_read_ptr(rec, REC_FIELDS_OFF);
    if (fields == NULL) {
        sh_printf("cs_fieldinfo: type '%s' has no fields.\n", type);
        return;
    }

    for (uint32_t i = 0; i < TI_WALK_CAP; i++) {
        const uint8_t *f = fields + (size_t)i * FIELD_STRIDE;
        const char *name = ti_read_cstr(f, FIELD_NAME_OFF);
        if (name == NULL || name[0] == '\0') break;
        if (strcmp(name, field) == 0) {
            uint32_t size = 0, off = 0;
            if (!ti_read_u32(f, FIELD_SIZE_OFF, &size) || !ti_read_u32(f, FIELD_OFFSET_OFF, &off)) {
                sh_printf("cs_fieldinfo: field '%s' size/offset unreadable.\n", field);
                return;
            }
            sh_printf("Size %d, offset %d\n", size, off);
            return;
        }
    }
    sh_printf("cs_fieldinfo: type '%s' has no field '%s'.\n", type, field);
}

/* A tiny SEH-safe append into the fixed dump buffer (truncates on overflow; never overruns). */
static void ti_dump_append(char **buf, size_t *cap, size_t *len, const char *s)
{
    size_t add, needed, capacity;
    char *grown;
    if (s == NULL || *len == SIZE_MAX) return;
    add = strlen(s);
    if (add >= INT_MAX || *len >= (size_t)INT_MAX - add) { *len = SIZE_MAX; return; }
    needed = *len + add + 1;
    if (needed > *cap) {
        capacity = *cap ? *cap : 4096;
        while (capacity < needed) capacity = capacity > INT_MAX / 2 ? INT_MAX : capacity * 2;
        grown = (char *)realloc(*buf, capacity);
        if (!grown) { *len = SIZE_MAX; return; }
        *buf = grown; *cap = capacity;
    }
    memcpy(*buf + *len, s, add);
    *len += add;
    (*buf)[*len] = '\0';
}

/* Console output truncates each sh_printf call near 1 KB. Emit bounded chunks,
 * preferring newline boundaries, while keeping the complete dump for the clipboard. */
static void ti_emit_long(const char *s)
{
    if (s == NULL) return;
    const size_t CHUNK = 1000;            /* < sh_printf's 1024 buf; "%s" expands the content 1:1 */
    char piece[1024];
    size_t n = strlen(s), i = 0;
    while (i < n) {
        size_t take = (n - i < CHUNK) ? (n - i) : CHUNK;
        if (take == CHUNK) {              /* break at the last newline in the window (keep lines whole) */
            size_t br = take;
            while (br > 0 && s[i + br - 1] != '\n') br--;
            if (br > 0) take = br;        /* no newline in the window -> emit the full CHUNK as-is */
        }
        memcpy(piece, s + i, take);
        piece[take] = '\0';
        sh_printf("%s", piece);
        i += take;
    }
}

/* Dump a class or enum and copy the same text to the clipboard. -v adds
 * per-field offsets and sizes; the default omits that diagnostic detail. */
void h_sh_type(idCmdArgs *a)
{
    const char *type = cmd_argv(a, 1);
    if (type == NULL) {
        sh_printf("usage: sh_type <type or enum> [-v]\n");
        return;
    }

    const char *vflag = cmd_argv(a, 2);
    int verbose = (vflag != NULL && _stricmp(vflag, "-v") == 0);

    void *reflect = ti_get_reflect();
    if (reflect == NULL) {
        sh_printf("sh_type: type manager unavailable.\n");
        return;
    }

    char *dump = NULL;
    size_t dlen = 0, dcap = 0;
    char tmp[1024];

    void *rec = ti_find_type(reflect, type);
    if (rec != NULL) {
        /* Class fields. */
        const char *super = ti_read_cstr(rec, REC_SUPER_OFF);
        sh_printf("Inherits %s\n", (super && super[0]) ? super : "(none)");

        const char *cname = ti_read_cstr(rec, ENUM_NAME_OFF);
        _snprintf_s(tmp, sizeof tmp, _TRUNCATE, "struct %s {\n", (cname && cname[0]) ? cname : type);
        ti_dump_append(&dump, &dcap, &dlen, tmp);
        if (super && super[0]) {
            _snprintf_s(tmp, sizeof tmp, _TRUNCATE, "\t%s base;\n", super);
            ti_dump_append(&dump, &dcap, &dlen, tmp);
        }

        const uint8_t *fields = (const uint8_t *)ti_read_ptr(rec, REC_FIELDS_OFF);
        for (uint32_t i = 0; fields != NULL && i < TI_WALK_CAP; i++) {
            const uint8_t *f = fields + (size_t)i * FIELD_STRIDE;
            const char *fname = ti_read_cstr(f, FIELD_NAME_OFF);
            if (fname == NULL || fname[0] == '\0') break;
            const char *vartype = ti_read_cstr(f, FIELD_VARTYPE_OFF);
            const char *varops  = ti_read_cstr(f, FIELD_VAROPS_OFF);
            const char *fcmt    = ti_read_cstr(f, FIELD_COMMENT_OFF);
            uint32_t foff = 0, fsize = 0;
            ti_read_u32(f, FIELD_OFFSET_OFF, &foff);
            ti_read_u32(f, FIELD_SIZE_OFF, &fsize);
            if (vartype == NULL) vartype = "?";
            if (varops  == NULL) varops  = "";

            /* Pointer qualifiers precede the name; array qualifiers follow it. */
            int is_ptr = (strstr(varops, "*") != NULL);
            if (is_ptr)
                _snprintf_s(tmp, sizeof tmp, _TRUNCATE, "\t%s%s %s", vartype, varops, fname);
            else
                _snprintf_s(tmp, sizeof tmp, _TRUNCATE, "\t%s %s%s", vartype, fname, varops);
            ti_dump_append(&dump, &dcap, &dlen, tmp);

            if (verbose)
                _snprintf_s(tmp, sizeof tmp, _TRUNCATE, ";//offset %d size %d\n", foff, fsize);
            else
                _snprintf_s(tmp, sizeof tmp, _TRUNCATE, ";\n");
            ti_dump_append(&dump, &dcap, &dlen, tmp);
            if (fcmt && fcmt[0]) {
                _snprintf_s(tmp, sizeof tmp, _TRUNCATE, "\t// %s\n", fcmt);
                ti_dump_append(&dump, &dcap, &dlen, tmp);
            }
        }
        ti_dump_append(&dump, &dcap, &dlen, "};\n");

        if (dlen == SIZE_MAX) { free(dump); sh_printf("sh_type: cannot allocate the complete type dump.\n"); return; }
        ti_emit_long(dump);
        sh_printf("Dumped type is a class.\n");
        if (sh_clipboard_set(dump))
            sh_printf("sh_type: copied type '%s' to the clipboard.\n", type);
        free(dump);
        return;
    }

    /* Fall back to enum lookup when no class record exists. */
    void *en = ti_find_enum(reflect, type);
    if (en == NULL) {
        sh_printf("sh_type: no class or enum named '%s'.\n", type);
        return;
    }

    const char *ename = ti_read_cstr(en, ENUM_NAME_OFF);
    _snprintf_s(tmp, sizeof tmp, _TRUNCATE, "enum %s {\n", (ename && ename[0]) ? ename : type);
    ti_dump_append(&dump, &dcap, &dlen, tmp);

    const uint8_t *members = (const uint8_t *)ti_read_ptr(en, ENUM_MEMBERS_OFF);
    for (uint32_t i = 0; members != NULL && i < TI_WALK_CAP; i++) {
        const uint8_t *m = members + (size_t)i * ENUM_MEMBER_STRIDE;
        const char *mname = ti_read_cstr(m, EMEMBER_NAME_OFF);
        if (mname == NULL || mname[0] == '\0') break;
        uint32_t mval = 0;
        ti_read_u32(m, EMEMBER_VALUE_OFF, &mval);
        _snprintf_s(tmp, sizeof tmp, _TRUNCATE, "\t%s = %d,\n", mname, mval);
        ti_dump_append(&dump, &dcap, &dlen, tmp);
    }
    ti_dump_append(&dump, &dcap, &dlen, "};\n");

    if (dlen == SIZE_MAX) { free(dump); sh_printf("sh_type: cannot allocate the complete enum dump.\n"); return; }
    ti_emit_long(dump);
    sh_printf("Dumped type is an enum.\n");
    if (sh_clipboard_set(dump))
        sh_printf("sh_type: copied enum '%s' to the clipboard.\n", type);
    free(dump);
}

/* Emit a candidate satisfying the class/inherit ancestry rule. */
static void vc_emit(const char *C, const char *Y, int *count, int *y_seen)
{
    if (!C || !C[0]) return;
    int is_y = (strcmp(C, Y) == 0);
    if (is_y) *y_seen = 1;
    if (is_y || sh_typeinfo_class_derives(C, Y) == 1) {
        sh_printf("  %s\n", C);
        (*count)++;
    }
}

/* List live types compatible with an inherit declaration, using the static candidate table only when the live
 * registry is unavailable. */
void h_sh_validclasses(idCmdArgs *a)
{
    const char *inherit = cmd_argv(a, 1);
    if (inherit == NULL || !inherit[0]) {
        sh_printf("usage: sh_validclasses <inherit>   (e.g. snapmaps/unknown -> every class; the inherit's base type Y gates the list)\n");
        return;
    }
    char ybuf[256];
    const char *Y = sh_typeinfo_inherit_base(inherit, ybuf, sizeof ybuf);
    if (Y == NULL || !Y[0]) {
        sh_printf("sh_validclasses: could not resolve inherit '%s' to a base class (missing decl or empty class).\n", inherit);
        return;
    }
    sh_printf("inherit '%s' -> base type Y = '%s'; engine-valid classes (derive from Y):\n", inherit, Y);

    const char **names = NULL;
    int count = 0, y_seen = 0;
    int k = sh_typeinfo_collect_classnames(&names);
    if (k > 0) {
        for (int i = 0; i < k; i++) vc_emit(names[i], Y, &count, &y_seen);
    } else {
        sh_printf("  (live type registry unavailable -- using the static candidate set)\n");
        for (int i = 0; i < SH_CLASS_UNIVERSE_N; i++) vc_emit(SH_CLASS_UNIVERSE[i], Y, &count, &y_seen);
    }
    if (!y_seen) {   /* Include the base itself if the candidate list omitted it. */
        sh_printf("  %s\n", Y);
        count++;
    }
    sh_printf("(%d valid classes for inherit '%s')\n", count, inherit);
    free((void *)names);
}

/* Dependency installation. */

/* An installed address as an RVA off the host image, or 0 if it did not resolve. Log-only. */
static unsigned ti_rva(uintptr_t addr)
{
    if (!addr || !g_doom_base) return 0u;
    return (unsigned)(addr - (uintptr_t)g_doom_base);
}

int sh_typeinfo_install(const sig_result *results, size_t n, const uint8_t *module_base)
{
    if (InterlockedCompareExchange(&g_installed, 1, 0) != 0) return 0;
    if (module_base == NULL) {
        backend_log("B2: typeinfo install SKIPPED -- module base NULL");
        return 0;
    }

    g_doom_base = module_base;
    g_find_type = (find_typeinfo_fn)sig_addr_by_name(results, n, "FindTypeInfoByName");
    g_find_enum = (find_enum_fn)sig_addr_by_name(results, n, "FindEnumByName");


    g_decl_find       = (decl_find_fn)sig_addr_by_name(results, n, "DeclPureFind");

    /* Resolve code/data anchors once; each consumer handles missing dependencies. */
    g_declmgr_getter   = (declmgr_getter_fn)glb_resolve(module_base, "declmgr_accessor", NULL);
    g_validator_mgr    = (const uint8_t *)glb_resolve(module_base, "validator_manager", NULL);
    g_resource_mgr_ctx = (void *)glb_resolve(module_base, "resource_manager_ctx", NULL);
    g_type_container   = (const uint8_t *)glb_resolve(module_base, "type_container", NULL);

    /* Log relative addresses for comparison across reports; 0 means unresolved. */
    char line[240];
    _snprintf_s(line, sizeof line, _TRUNCATE,
        "B2: typeinfo install -- find_type=0x%x find_enum=0x%x declmgr_acc=0x%x decl_find=0x%x "
        "res_ctx=0x%x validator=0x%x type_container=0x%x",
        ti_rva((uintptr_t)g_find_type), ti_rva((uintptr_t)g_find_enum),
        ti_rva((uintptr_t)g_declmgr_getter), ti_rva((uintptr_t)g_decl_find),
        ti_rva((uintptr_t)g_resource_mgr_ctx),
        ti_rva((uintptr_t)g_validator_mgr), ti_rva((uintptr_t)g_type_container));
    backend_log(line);
    return 1;
}
