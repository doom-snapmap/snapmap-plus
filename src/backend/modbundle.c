/* modbundle.c -- bundle lifecycle, descriptor, stock ops, folder walk, build, tree hash and record. */
#include "modbundle_internal.h"
#include "sdk_module_compiler.h"
#ifdef SH_MB_EARLIER_ASSETS
/* The standalone migrator builds the bundle translation unit directly. */
#include "sdk_module_compiler.c"
#endif
#include "mod_anim_events.h"
#include "player_skin_def.h"
#include "player_hud_def.h"

/* ------------------------------------------------------ bundle helpers ---- */

void mb_error(sh_mb_bundle *b, const char *fmt, ...)
{
    va_list ap;
    if (b->errors++ == 0) {
        va_start(ap, fmt);
        free(b->first_cause);
        b->first_cause = sh_vtextf(fmt, ap);
        va_end(ap);
    }
}

const char *sh_mb_first_cause(const sh_mb_bundle *b)
{
    if (b && b->first_cause) return b->first_cause;
    return b && b->errors ? "out of memory" : "";
}

const char *sh_mb_first_warning(const sh_mb_bundle *b) { return b && b->first_warning ? b->first_warning : ""; }
const char *sh_mb_state_cause(const sh_mb_bundle *b) { return b && b->state_cause ? b->state_cause : ""; }

static int mb_set_text(char **dst, const char *text)
{
    char *copy = NULL;
    if (text && !(copy = mb_strdup(text))) return 0;
    free(*dst);
    *dst = copy;
    return 1;
}

int sh_mb_set_first_cause(sh_mb_bundle *b, const char *text) { return b && mb_set_text(&b->first_cause, text); }
int sh_mb_set_state_cause(sh_mb_bundle *b, const char *text) { return b && mb_set_text(&b->state_cause, text); }

typedef struct mb_bare_ctx { sh_mb_bundle *b; const sh_mb_file *f; } mb_bare_ctx;

static sh_mb_look_fn volatile g_mb_look;

void sh_mb_set_look_compiler(sh_mb_look_fn fn) { InterlockedExchangePointer((PVOID volatile *)&g_mb_look, (PVOID)fn); }

static sh_mb_sdk_fn volatile g_mb_sdk;

void sh_mb_set_sdk_compiler(sh_mb_sdk_fn fn) { InterlockedExchangePointer((PVOID volatile *)&g_mb_sdk, (PVOID)fn); }

static sh_mb_speech_fn volatile g_mb_speech;

void sh_mb_set_speech_baker(sh_mb_speech_fn fn) { InterlockedExchangePointer((PVOID volatile *)&g_mb_speech, (PVOID)fn); }

static void mb_bare_cb(void *context, int line, const char *name, size_t len)
{
    mb_bare_ctx *c = (mb_bare_ctx *)context;
    mb_error(c->b, "%s line %d: '%.*s' is written without quotes and contains '-', which the game splits at the "
                   "hyphen; quote it (a decl name), or for a raw file use '_'", c->f->path, line, (int)len, name);
}

void mb_warn(sh_mb_bundle *b, const char *fmt, ...)
{
    char *line;
    va_list ap;
    va_start(ap, fmt);
    line = sh_vtextf(fmt, ap);
    va_end(ap);
    if (b->warnings++ == 0 && line) b->first_warning = mb_strdup(line);
    if (!line) return;
    if (b->warning_list_count == b->warning_list_cap) {
        size_t cap = b->warning_list_cap ? b->warning_list_cap * 2 : 8;
        char **grown = (char **)realloc(b->warning_list, sizeof(char *) * cap);
        if (!grown) { free(line); return; }
        b->warning_list = grown;
        b->warning_list_cap = cap;
    }
    b->warning_list[b->warning_list_count++] = line;
}

struct mb_cache;

static void mb_file_free(sh_mb_file *f)
{
    size_t i;
    free(f->path);
    free(f->request);
    free(f->ptype);
    free(f->pname);
    free(f->stock_source);
    for (i = 0; i < f->generated_count; ++i) free(f->generated[i]);
    free(f->generated);
    free(f->edit);
    for (i = 0; i < f->need_count; i++) { free(f->needs[i].type); free(f->needs[i].name); }
    free(f->needs);
    for (i = 0; i < f->event_count; i++) free(f->events[i]);
    free(f->events);
    free(f->bank_ids);
    free(f->bank_sums);
}

void sh_mb_free(sh_mb_bundle *b)
{
    size_t i;
    if (!b) return;
    for (i = 0; i < b->file_count; i++) mb_file_free(&b->files[i]);
    free(b->files);
    for (i = 0; i < b->shadow_count; i++) free(b->shadows[i]);
    free(b->shadows);
    for (i = 0; i < b->units_of_count; i++) free(b->units_of[i]);
    free(b->units_of);
    free(b->name);
    free(b->author);
    free(b->homepage);
    free(b->requirements);
    free(b->campaign_cvars);
    free(b->unit_source);
    free(b->updated_source);
    free(b->extra);
    free(b->canonical);
    free(b->registries);
    free(b->scripts);
    free(b->edits);
    free(b->scope_edits);
    for (i = 0; i < b->note_count; i++) free(b->notes[i]);
    free(b->notes);
    for (i = 0; i < b->warning_list_count; i++) free(b->warning_list[i]);
    free(b->warning_list);
    free(b->first_cause);
    free(b->first_warning);
    free(b->state_cause);
    sh_ma_keys_free(b->own_keys, b->own_key_count);
    mb_cache_free((struct mb_cache *)b->file_cache);
    memset(b, 0, sizeof *b);
}

/* The text of one of the mod's own files as the engine reads it (modauthor.h): every name of the mod written as the
 * engine names it. Takes `raw` (from mb_read_wfile) and returns the text to read (raw itself, or a new heap block
 * with raw freed), *len updated; NULL when out of memory (raw freed). */
unsigned char *mb_engine_text(const sh_mb_bundle *b, unsigned char *raw, size_t *len)
{
    sh_ma_keys keys;
    size_t n = 0;
    char *t;
    unsigned char *out;
    if (!raw || !b->id[0] || !_stricmp(b->id, SH_SALT_STOCK)) return raw;
    keys.keys = b->own_keys;
    keys.count = b->own_key_count;
    t = sh_ma_text(b->id, (const char *)raw, *len, sh_ma_keys_has, &keys, &n);
    if (!t) {
        if (n == (size_t)-1) { free(raw); return NULL; }
        return raw;
    }
    out = (unsigned char *)t;   /* malloc'd and NUL-terminated, as mb_read_wfile's */
    *len = n;
    free(raw);
    return out;
}

/* One report line of the build (sh_mb_bundle.notes). */
void mb_note(sh_mb_bundle *b, const char *fmt, ...)
{
    va_list ap;
    char *copy;
    va_start(ap, fmt);
    copy = sh_vtextf(fmt, ap);
    va_end(ap);
    if (!copy) return;
    if (b->note_count == b->note_cap) {
        size_t cap = b->note_cap ? b->note_cap * 2 : 8;
        char **grown = (char **)realloc(b->notes, sizeof(char *) * cap);
        if (!grown) { free(copy); return; }
        b->notes = grown;
        b->note_cap = cap;
    }
    b->notes[b->note_count++] = copy;
}


void sh_mb_classes_text(const sh_mb_classes *c, char *out, size_t cap)
{
    if (!out || !cap) return;
    if (!c) { out[0] = 0; return; }
    _snprintf_s(out, cap, _TRUNCATE, "%u adds, %u borrows, %u edits, %u replaces, %u editor, %u surfaces", c->adds,
                c->borrows, c->edits, c->replaces, c->editor, c->surfaces);
}


/* The engine's cooked spelling of a name (mb_binary_name): every character
 * outside [A-Za-z0-9$./\] becomes '_', lower-cased (malloc'd). */
static char *mb_cooked_key(const char *in)
{
    char *out = mb_strdup(in);
    size_t i;
    for (i = 0; out && out[i]; i++) {
        char c = out[i];
        int keep = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '$' || c == '.' ||
                   c == '/' || c == '\\';
        c = keep ? c : '_';
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        out[i] = c;
    }
    return out;
}

static int mb_name_char(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' ||
           c == '.' || c == '$';
}

/* At t[i]: "mods/<f>" in any case, not inside a longer name on either side
 * ('/' or any character that cannot continue a name follows). The matched
 * length, or 0. */
static size_t mb_rekey_at(const char *t, size_t n, size_t i, const char *f)
{
    size_t fl = strlen(f), end = i + 5 + fl;
    if (!fl || end > n || _strnicmp(t + i, "mods/", 5) != 0 || _strnicmp(t + i + 5, f, fl) != 0) return 0;
    if (i > 0 && mb_name_char((unsigned char)t[i - 1])) return 0;
    if (end < n && t[end] != '/' && mb_name_char((unsigned char)t[end])) return 0;
    return 5 + fl;
}

size_t sh_mb_rekey_text(const char *t, size_t n, const char *folder, const char *key, char **out, size_t *out_len)
{
    char *cooked;
    const char *forms[2];
    size_t i, count = 0, kl;
    int nf = 0, k;
    mb_buf o = {0};
    if (out) *out = NULL;
    if (out_len) *out_len = 0;
    if (!t || !folder || !folder[0] || !key) return 0;
    kl = strlen(key);
    if (!(cooked = mb_cooked_key(folder))) return (size_t)-1;
    forms[nf++] = folder;
    if (_stricmp(cooked, folder) != 0) forms[nf++] = cooked;
    for (i = 0; i < n;) {
        size_t m = 0;
        for (k = 0; k < nf && !m; k++) m = mb_rekey_at(t, n, i, forms[k]);
        if (!m) {
            if (out) mb_put(&o, t + i, 1);
            i++;
            continue;
        }
        count++;
        if (out) { mb_put(&o, t + i, 5); mb_put(&o, key, kl); }
        i += m;
    }
    free(cooked);
    if (!out) return count;
    if (!count) { free(o.p); return 0; }
    mb_put(&o, "", 1);   /* the terminator, not counted in out_len */
    if (o.oom) { free(o.p); return (size_t)-1; }
    *out = o.p;
    if (out_len) *out_len = o.n - 1;
    return count;
}

int sh_mb_rekey_path(const char *rel, const char *folder, const char *key, char **out_text)
{
    char *cooked;
    const char *seg = rel, *prev = NULL;
    size_t prev_len = 0, fl, cl;
    int changed = 0;
    mb_buf o = {0};
    if (out_text) *out_text = NULL;
    if (!rel || !folder || !folder[0] || !key || !out_text) return -1;
    if (!(cooked = mb_cooked_key(folder))) return -1;
    fl = strlen(folder);
    cl = strlen(cooked);
    while (*seg) {
        const char *slash = strchr(seg, '/');
        size_t len = slash ? (size_t)(slash - seg) : strlen(seg);
        const char *put = seg;
        size_t plen = len;
        /* A folder segment right after a "mods" segment. */
        if (slash && prev && prev_len == 4 && _strnicmp(prev, "mods", 4) == 0 &&
            ((len == fl && _strnicmp(seg, folder, len) == 0) || (len == cl && _strnicmp(seg, cooked, len) == 0))) {
            put = key;
            plen = strlen(key);
            changed = 1;
        }
        mb_put(&o, put, plen);
        if (slash) mb_put(&o, "/", 1);
        prev = seg;
        prev_len = len;
        seg = slash ? slash + 1 : seg + len;
    }
    free(cooked);
    mb_put(&o, "", 1);
    if (o.oom) { free(o.p); return -1; }
    if (!changed) { free(o.p); return 0; }
    *out_text = o.p;
    return 1;
}

/* The author keys the build refuses: the first one `root` holds at its top level, or "hud.schema"; NULL when
 * none. */
static const char *mb_retired_key(const mpj *root)
{
    static const char *const retired[] = { "id", "key", "shadows", "stock", "scope", "player", "extends", "replaces",
                                           "legacy", "composes", "schema", NULL };
    const mpj *hud;
    int k;
    if (!root || root->type != MPJ_OBJ) return NULL;
    for (k = 0; retired[k]; k++) if (mpj_get(root, retired[k])) return retired[k];
    hud = mpj_get(root, "hud");
    if (hud && hud->type == MPJ_OBJ && mpj_get(hud, "schema")) return "hud.schema";
    return NULL;
}

const char *sh_mb_format_refusal(const char *number_text, int is_number)
{
    const char *p = number_text;
    unsigned long long v = 0;
    int digits = 0;
    if (!is_number || !p) return SH_MB_EARLIER;
    for (; *p >= '0' && *p <= '9'; p++, digits++) v = v < 100000000ull ? v * 10 + (unsigned)(*p - '0') : v;
    /* a whole number only: "3", never "2.5" or "-1" */
    return digits && !*p && v > SH_MB_DESCRIPTOR_FORMAT ? SH_MB_NEWER_SENTENCE : SH_MB_EARLIER;
}

int sh_mb_descriptor_state_why(const char *folder, char **cause)
{
    wchar_t *root = folder ? sh_mb_wpath(folder) : NULL, *p;
    unsigned char *text = NULL;
    size_t len = 0;
    mpj *j;
    const mpj *block, *fmt, *salt;
    const char *retired;
    int state, pkg = 0;
    if (!root) { mb_cause(cause, "This mod folder could not be found; press Refresh"); return SH_MB_DESC_UNREADABLE; }
    p = mb_wjoin(root, L"mod.json");
    if (p) text = mb_read_wfile(p, MB_ANY_SIZE, &len);
    free(p);
    if (!text) {
        p = mb_wjoin(root, L"package.json");
        pkg = p && GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
        free(p);
    }
    free(root);
    if (!text && pkg) {
        mb_cause(cause, SH_MB_EARLIER);
        return SH_MB_DESC_EARLIER;
    }
    if (!text) { mb_cause(cause, "This mod folder's mod.json is missing or cannot be read; close any program holding it and press Refresh"); return SH_MB_DESC_UNREADABLE; }
    j = mb_json_parse((const char *)text, len, NULL);
    free(text);
    if (!j || j->type != MPJ_OBJ) {
        mpj_free(j);
        mb_cause(cause, "mod.json is not valid JSON (one object, { ... }); correct it and press Refresh");
        return SH_MB_DESC_UNREADABLE;
    }
    block = mpj_get(j, SH_MB_BLOCK_KEY);
    fmt = block && block->type == MPJ_OBJ ? mpj_get(block, "format") : NULL;
    salt = block && block->type == MPJ_OBJ ? mpj_get(block, "salt") : NULL;
    retired = mb_retired_key(j);
    if (block && !mb_source_format(block)) {
        const char *refusal = sh_mb_format_refusal(fmt ? fmt->text : NULL, fmt && fmt->type == MPJ_NUM);
        mb_cause(cause, refusal);
        state = strcmp(refusal, SH_MB_EARLIER) == 0 ? SH_MB_DESC_EARLIER : SH_MB_DESC_NEWER;
    } else if (retired) {
        (void)retired;
        mb_cause(cause, SH_MB_EARLIER);
        state = SH_MB_DESC_RETIRED_KEY;
    } else if (block && (!salt || salt->type != MPJ_STR || !sh_salt_valid(salt->text, salt->len))) {
        mb_cause(cause, "The part of mod.json that Snapmap+ writes (\"" SH_MB_BLOCK_KEY "\") is damaged, so this mod cannot be told apart; put back mod.json from a backup, or make the mod again with New mod");
        state = SH_MB_DESC_UNREADABLE;
    } else {
        state = block ? SH_MB_DESC_BUILT : SH_MB_DESC_FRESH;
    }
    mpj_free(j);
    return state;
}

int sh_mb_descriptor_state(const char *folder)
{
    return sh_mb_descriptor_state_why(folder, NULL);
}

sh_mb_file *mb_add_file(sh_mb_bundle *b)
{
    if (b->file_count == b->file_cap) {
        size_t cap = b->file_cap ? b->file_cap * 2 : 32;
        sh_mb_file *grown = (sh_mb_file *)realloc(b->files, sizeof(sh_mb_file) * cap);
        if (!grown) return NULL;
        b->files = grown;
        b->file_cap = cap;
    }
    memset(&b->files[b->file_count], 0, sizeof(sh_mb_file));
    return &b->files[b->file_count++];
}

int mb_add_need(sh_mb_file *f, const char *type, const char *name, size_t nlen)
{
    size_t i;
    for (i = 0; i < f->need_count; i++)
        if (strcmp(f->needs[i].type, type) == 0 && strlen(f->needs[i].name) == nlen &&
            memcmp(f->needs[i].name, name, nlen) == 0) return 1;
    if (f->need_count == f->need_cap) {
        size_t cap = f->need_cap ? f->need_cap * 2 : 8;
        sh_mb_need *grown = (sh_mb_need *)realloc(f->needs, sizeof(sh_mb_need) * cap);
        if (!grown) return 0;
        f->needs = grown;
        f->need_cap = cap;
    }
    f->needs[f->need_count].type = mb_strdup(type);
    f->needs[f->need_count].name = mb_strndup(name, nlen);
    if (!f->needs[f->need_count].type || !f->needs[f->need_count].name) {
        free(f->needs[f->need_count].type);
        free(f->needs[f->need_count].name);
        return 0;
    }
    f->need_count++;
    return 1;
}

int mb_need_cmp(const void *a, const void *b)
{
    const sh_mb_need *x = (const sh_mb_need *)a, *y = (const sh_mb_need *)b;
    int c = strcmp(x->type, y->type);
    return c ? c : strcmp(x->name, y->name);
}

/* A tile's declared companions (the descriptor's "companions" block, kept in
 * extra) are needs of the tile's own entityDef: the serving closure then
 * registers them with the owner and the validator checks that they resolve. */
static void mb_companion_needs(sh_mb_bundle *b)
{
    sh_companion_table t;
    size_t i;
    int k;
    if (!b->extra) return;
    memset(&t, 0, sizeof t);
    if (sh_companion_add_bundle(&t, b->id, b->extra, strlen(b->extra), NULL, NULL) > 0) {
        for (i = 0; i < b->file_count; i++) {
            sh_mb_file *f = &b->files[i];
            const sh_companion_owner *owner;
            if (!f->is_decl || !f->ptype || !f->pname || _stricmp(f->ptype, "entityDef") != 0) continue;
            owner = sh_companion_find(&t, f->pname);
            if (!owner) continue;
            for (k = 0; k < owner->count; k++)
                if (!mb_add_need(f, "entityDef", owner->entries[k].entitydef, strlen(owner->entries[k].entitydef)))
                    mb_error(b, "out of memory");
            qsort(f->needs, f->need_count, sizeof(sh_mb_need), mb_need_cmp);
        }
    }
    sh_companion_table_free(&t);
}

/* What a scene node's "scenes" entry spawns (modscene_decl.h, kept in extra) is a need of the node's own
 * entityDef, like a companion. The block's grammar is the registered extra check's (sh_mb_set_extra_check);
 * here only well-formed spawn names count. */

static void mb_scene_needs(sh_mb_bundle *b)
{
    mpj *root, *block;
    size_t i;
    int k, j;
    if (!b->extra) return;
    root = mpj_parse(b->extra, strlen(b->extra));
    block = (root && root->type == MPJ_OBJ) ? mpj_get(root, "scenes") : NULL;
    if (block && block->type == MPJ_OBJ) {
        for (i = 0; i < b->file_count; i++) {
            sh_mb_file *f = &b->files[i];
            int added = 0;
            if (!f->is_decl || !f->ptype || !f->pname || _stricmp(f->ptype, "entityDef") != 0) continue;
            for (k = 0; k < block->n; k++) {
                const mpj *spawn;
                if (_stricmp(block->keys[k], f->pname) != 0 || !block->items[k] || block->items[k]->type != MPJ_OBJ)
                    continue;
                spawn = mpj_get(block->items[k], "spawn");
                if (!spawn || spawn->type != MPJ_ARR) continue;
                for (j = 0; j < spawn->n; j++) {
                    const mpj *def = (spawn->items[j] && spawn->items[j]->type == MPJ_OBJ)
                                         ? mpj_get(spawn->items[j], "entityDef") : NULL;
                    if (!def || def->type != MPJ_STR || !def->text[0]) continue;
                    if (!mb_add_need(f, "entityDef", def->text, strlen(def->text))) mb_error(b, "out of memory");
                    added = 1;
                }
            }
            if (added) qsort(f->needs, f->need_count, sizeof(sh_mb_need), mb_need_cmp);
        }
    }
    mpj_free(root);
}

int mb_file_cmp(const void *a, const void *b)
{
    return strcmp(((const sh_mb_file *)a)->path, ((const sh_mb_file *)b)->path);
}

/* Closure indices by their file's request (qsort_s; context the bundle). */
int mb_by_request_cmp(void *ctx, const void *a, const void *b)
{
    const sh_mb_bundle *bundle = (const sh_mb_bundle *)ctx;
    return strcmp(bundle->files[*(const size_t *)a].request, bundle->files[*(const size_t *)b].request);
}

static int mb_request_ptr_cmp(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

/* 1 when two files of the bundle share a request, -1 out of memory (sorted,
 * so any count of files is checked in n log n). */
int mb_requests_repeat(const sh_mb_bundle *b)
{
    const char **req;
    size_t i;
    int repeat = 0;
    if (b->file_count < 2) return 0;
    req = (const char **)malloc(sizeof *req * b->file_count);
    if (!req) return -1;
    for (i = 0; i < b->file_count; i++) req[i] = b->files[i].request;
    qsort(req, b->file_count, sizeof *req, mb_request_ptr_cmp);
    for (i = 1; i < b->file_count && !repeat; i++) repeat = strcmp(req[i - 1], req[i]) == 0;
    free(req);
    return repeat;
}

int mb_str_cmp(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

void mb_need_cb(void *ctx, const char *type, const char *name, size_t n)
{
    mb_need_ctx *c = (mb_need_ctx *)ctx;
    if (type == MB_SOUND_EVENT) {
        sh_mb_file *f = c->file;
        size_t i;
        char **g;
        for (i = 0; i < f->event_count; i++)
            if (strlen(f->events[i]) == n && _strnicmp(f->events[i], name, n) == 0) return;
        g = (char **)realloc(f->events, (f->event_count + 1) * sizeof *g);
        if (!g || !(g[f->event_count] = mb_strndup(name, n))) { if (g) f->events = g; c->oom = 1; return; }
        f->events = g;
        f->event_count++;
        return;
    }
    /* A look's image (snapmapplus/look/<hash>) is derived by the look compiler from this very material
     * wherever it serves, so it is no need: recorded, it would become a pointer a player's product cannot
     * answer before the material has served (modserve.c ms_open_derived). */
    if (n > 17 && !_strnicmp(name, "snapmapplus/look/", 17)) return;
    if (!mb_add_need(c->file, type, name, n)) c->oom = 1;
}

static char *mb_trimmed_dup(const mpj *v)
{
    size_t a = 0, z = v->len;
    while (a < z && strchr(" \t\r\n", v->text[a])) a++;
    while (z > a && strchr(" \t\r\n", v->text[z - 1])) z--;
    return mb_strndup(v->text + a, z - a);
}

/* ----------------------------------------------------------- descriptor ---- */

/* requirements: {"cvars": {<name>: <value>}, "commands": {"activate": [...], "deactivate": [...]}} -> canonical
 * text. No cvar or command is named here: a cvar is any engine identifier, a command any single console line, and
 * the player accepted them by installing the mod. The canonical text is
 *   {"commands":{"activate":[...],"deactivate":[...]},"cvars":{...}}
 * with "cvars" always present (sorted names, string values) and "commands" and each list only when not empty. */
static int mb_req_cvar_name(const char *s, size_t n)
{
    size_t i;
    if (n < 1) return 0;
    if (!((s[0] >= 'A' && s[0] <= 'Z') || (s[0] >= 'a' && s[0] <= 'z') || s[0] == '_')) return 0;
    for (i = 1; i < n; i++)
        if (!((s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '_'))
            return 0;
    return 1;
}

static int mb_req_printable(const char *s, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) if ((unsigned char)s[i] < 0x20 || (unsigned char)s[i] > 0x7e) return 0;
    return 1;
}

/* A cvar value as its canonical string: a string as written, an integer as
 * its digits, a boolean as "1" or "0". NULL with a cause otherwise. */
const char *mb_req_value(const mpj *v, const char *name, char *num, size_t num_cap, size_t *len,
                                char **cause)
{
    if (v->type == MPJ_STR) {
        if (strlen(v->text) != v->len || !mb_req_printable(v->text, v->len)) {
            mb_cause(cause, "requirements.cvars.%s must be printable ASCII", name);
            return NULL;
        }
        *len = v->len;
        return v->text;
    }
    if (v->type == MPJ_BOOL) { *len = 1; return v->b ? "1" : "0"; }
    if (v->type == MPJ_NUM && mpj_is_plain_int(v->text, v->len)) {
        strcpy_s(num, num_cap, strcmp(v->text, "-0") == 0 ? "0" : v->text);
        *len = strlen(num);
        return num;
    }
    mb_cause(cause, "requirements.cvars.%s must be a string, an integer or a boolean (write a decimal as a string)",
             name);
    return NULL;
}

/* One commands list: an array of single console lines, trimmed of spaces. */
static int mb_req_lines(const mpj *arr, const char *which, mb_buf *out, char **cause)
{
    int i;
    if (arr->type != MPJ_ARR) { mb_cause(cause, "requirements.commands.%s must be an array of console lines", which); return 0; }
    for (i = 0; i < arr->n; i++) {
        const mpj *v = arr->items[i];
        size_t a = 0, z;
        if (v->type != MPJ_STR || strlen(v->text) != v->len) {
            mb_cause(cause, "requirements.commands.%s[%zu] must be a string", which, (size_t)i);
            return 0;
        }
        z = v->len;
        while (a < z && v->text[a] == ' ') a++;
        while (z > a && v->text[z - 1] == ' ') z--;
        if (a == z || !mb_req_printable(v->text + a, z - a) || memchr(v->text + a, ';', z - a)) {
            mb_cause(cause, "requirements.commands.%s[%zu] must be one console command: printable ASCII without ';', "
                     "not empty", which, (size_t)i);
            return 0;
        }
        if (out->n) mb_put(out, ",", 1);
        mb_put_jstr(out, v->text + a, z - a);
    }
    return 1;
}

char *mb_requirements(const mpj *req, char **cause)
{
    const mpj *cvars, *commands;
    mb_buf out = {0}, act = {0}, deact = {0};
    int i, *order = NULL;
    if (req->type != MPJ_OBJ) { mb_cause(cause, "requirements must be an object"); return NULL; }
    for (i = 0; i < req->n; i++)
        if (!(req->klens[i] == 5 && memcmp(req->keys[i], "cvars", 5) == 0) &&
            !(req->klens[i] == 8 && memcmp(req->keys[i], "commands", 8) == 0)) {
            mb_cause(cause, "requirements key %s is not supported (cvars, commands)", req->keys[i]);
            return NULL;
        }
    cvars = mpj_get(req, "cvars");
    commands = mpj_get(req, "commands");
    if (cvars && cvars->type != MPJ_OBJ) { mb_cause(cause, "requirements.cvars must be an object"); return NULL; }
    if (commands && commands->type != MPJ_OBJ) {
        mb_cause(cause, "requirements.commands must be an object of activate and deactivate lists");
        return NULL;
    }
    for (i = 0; commands && i < commands->n; i++) {
        const char *k = commands->keys[i];
        size_t n = commands->klens[i];
        int is_act = n == 8 && memcmp(k, "activate", 8) == 0, is_deact = n == 10 && memcmp(k, "deactivate", 10) == 0;
        if (!is_act && !is_deact) {
            mb_cause(cause, "requirements.commands key %s is not supported (activate, deactivate)", k);
            goto fail;
        }
        if (!mb_req_lines(commands->items[i], is_act ? "activate" : "deactivate", is_act ? &act : &deact, cause))
            goto fail;
    }
    mb_puts(&out, "{");
    if (act.n || deact.n) {
        mb_puts(&out, "\"commands\":{");
        if (act.n) { mb_puts(&out, "\"activate\":["); mb_put(&out, act.p, act.n); mb_puts(&out, "]"); }
        if (act.n && deact.n) mb_put(&out, ",", 1);
        if (deact.n) { mb_puts(&out, "\"deactivate\":["); mb_put(&out, deact.p, deact.n); mb_puts(&out, "]"); }
        mb_puts(&out, "},");
    }
    mb_puts(&out, "\"cvars\":{");
    if (cvars && cvars->n) {
        order = (int *)malloc(sizeof(int) * (size_t)cvars->n);
        if (!order) goto fail;
        for (i = 0; i < cvars->n; i++) order[i] = i;
        qsort_s(order, (size_t)cvars->n, sizeof(int), mb_key_cmp, (void *)cvars);
        for (i = 0; i < cvars->n; i++) {
            const char *name = cvars->keys[order[i]];
            size_t n = cvars->klens[order[i]], len = 0;
            int k;
            char num[32];
            const char *value;
            if (!mb_req_cvar_name(name, n) || strlen(name) != n) {
                mb_cause(cause, "requirements.cvars key %s is not a cvar name (a letter or '_', then letters, "
                         "digits or '_')", name);
                goto fail;
            }
            for (k = 0; k < i; k++)
                if (_stricmp(name, cvars->keys[order[k]]) == 0) {
                    mb_cause(cause, "requirements.cvars names %s twice", name);
                    goto fail;
                }
            value = mb_req_value(cvars->items[order[i]], name, num, sizeof num, &len, cause);
            if (!value) goto fail;
            if (i) mb_put(&out, ",", 1);
            mb_put_jstr(&out, name, n);
            mb_put(&out, ":", 1);
            mb_put_jstr(&out, value, len);
        }
    }
    mb_puts(&out, "}}");
    if (out.oom || act.oom || deact.oom) { mb_cause(cause, "out of memory"); goto fail; }
    free(order);
    free(act.p);
    free(deact.p);
    return out.p;
fail:
    free(order);
    free(act.p);
    free(deact.p);
    free(out.p);
    return NULL;
}

char *sh_mb_requirements_canonical(const char *text, size_t len, char **cause)
{
    mpj *root;
    char *out;
    if (!text) return NULL;
    root = mb_json_parse(text, len, cause);
    if (!root) return NULL;
    out = mb_requirements(root, cause);
    mpj_free(root);
    return out;
}

/* The derived "shadows" a manifest or a built block records (already
 * lower-cased and sorted; the caller checks the order). */
int mb_set_shadows(sh_mb_bundle *b, const mpj *arr)
{
    int i;
    char *cause = NULL;
    if (arr->type != MPJ_ARR) { mb_error(b, "shadows must be an array of request paths"); return 0; }
    b->shadows = (char **)calloc(arr->n ? (size_t)arr->n : 1, sizeof(char *));
    if (!b->shadows) { mb_error(b, "out of memory"); return 0; }
    for (i = 0; i < arr->n; i++) {
        const mpj *v = arr->items[i];
        char *s;
        if (v->type != MPJ_STR || strlen(v->text) != v->len) { mb_error(b, "shadows entries must be strings"); return 0; }
        s = mb_strdup(v->text);
        if (!s) { mb_error(b, "out of memory"); return 0; }
        if (mb_starts(s, "assets/")) {
            mb_error(b, "shadows entry %s must be a request path", s);
            free(s);
            return 0;
        }
        if (!sh_mb_check_request(s, &cause)) {
            mb_error(b, "shadows entry: %s", cause);
            free(cause);
            free(s);
            return 0;
        }
        b->shadows[b->shadow_count++] = s;
    }
    return 1;
}

/* ------------------------------------------------------ stock pointers ---- */

static sh_mb_stock_ops g_stock;
static volatile LONG g_stock_set;

void sh_mb_set_stock_ops(const sh_mb_stock_ops *ops)
{
    InterlockedExchange(&g_stock_set, 0);
    if (ops) memcpy(&g_stock, ops, sizeof g_stock);
    else memset(&g_stock, 0, sizeof g_stock);
    if (ops) InterlockedExchange(&g_stock_set, 1);
}

int sh_mb_stock_available(void)
{
    return InterlockedCompareExchange(&g_stock_set, 0, 0) != 0;
}

const sh_mb_stock_ops *mb_stock(void)
{
    return sh_mb_stock_available() ? &g_stock : NULL;
}

static void mb_stock_cause(int r, const char *source, const char *path, char **cause)
{
    const char *who = path && path[0] ? path : source;
    if (r == SH_MB_STOCK_UNAVAILABLE)
        mb_cause(cause, "%s uses the game's file %s, and Snapmap+ could not read the game's files to check it; start "
                 "DOOM normally and press Refresh", who, source);
    else if (r == SH_MB_STOCK_MISMATCH)
        mb_cause(cause, "%s uses the game's file %s, which your copy of DOOM holds with other bytes (another game "
                 "version); verify the game's files in Steam", who, source);
    else
        mb_cause(cause, "%s uses the game's file %s, which your copy of DOOM does not have; verify the game's files in "
                 "Steam", who, source);
}

int sh_mb_stock_verify(const char *source, const char *sha256, unsigned long long *size,
                       const char *path, char **cause)
{
    const sh_mb_stock_ops *ops = mb_stock();
    unsigned long long got = 0;
    int r = ops && ops->verify ? ops->verify(ops->context, source, sha256, &got) : SH_MB_STOCK_UNAVAILABLE;
    if (size) *size = r == SH_MB_STOCK_OK ? got : 0;
    if (r != SH_MB_STOCK_OK) mb_stock_cause(r, source, path, cause);
    return r;
}

int sh_mb_stock_identify(const char *source, char sha256[SH_MB_HASH_HEX + 1], unsigned long long *size)
{
    const sh_mb_stock_ops *ops = mb_stock();
    if (sha256) sha256[0] = 0;
    if (size) *size = 0;
    if (!source || !sha256 || !size) return SH_MB_STOCK_ABSENT;
    return ops && ops->identify ? ops->identify(ops->context, source, sha256, size) : SH_MB_STOCK_UNAVAILABLE;
}

int sh_mb_stock_read(const char *source, const char *sha256, unsigned char **bytes, size_t *len,
                     const char *path, char **cause)
{
    const sh_mb_stock_ops *ops = mb_stock();
    int r;
    if (bytes) *bytes = NULL;
    if (len) *len = 0;
    if (!bytes || !len) return SH_MB_STOCK_UNAVAILABLE;
    r = ops && ops->read ? ops->read(ops->context, source, sha256, bytes, len) : SH_MB_STOCK_UNAVAILABLE;
    if (r != SH_MB_STOCK_OK) {
        if (*bytes) HeapFree(GetProcessHeap(), 0, *bytes);
        *bytes = NULL;
        *len = 0;
        mb_stock_cause(r, source, path, cause);
    }
    return r;
}

int sh_mb_stock_container(const char *source, const char *sha256, char *out, size_t cap)
{
    const sh_mb_stock_ops *ops = mb_stock();
    if (out && cap) out[0] = 0;
    if (!source || !out || !cap || !ops || !ops->container) return 0;
    if (ops->container(ops->context, source, sha256, out, cap) == SH_MB_STOCK_OK && out[0]) return 1;
    out[0] = 0;
    return 0;
}

int sh_mb_check_source(const char *source, char **cause)
{
    if (!source || !source[0]) return mb_cause(cause, "the stock source is empty");
    return sh_mb_check_request(source, cause);
}

/* Lower-case, '/' separators: the spelling a request or a source is kept in. */
char *mb_path_dup(const char *s, size_t n)
{
    char *d = mb_strndup(s, n), *p;
    if (!d) return NULL;
    for (p = d; *p; p++) if (*p == '\\') *p = '/';
    mb_lower(d);
    return d;
}

static int mb_tag_space(char c)
{
    return c == ' ' || (c >= '\t' && c <= '\r');
}

int sh_mb_normalize_tags(mpj *tags)
{
    int i, j, kept = 0;
    if (!tags || tags->type != MPJ_ARR) return 0;
    for (i = 0; i < tags->n; i++) {
        mpj *v = tags->items[i];
        size_t a = 0, end, n = 0;
        if (!v || v->type != MPJ_STR) return 0;
        end = v->len;
        while (a < end && mb_tag_space(v->text[a])) a++;
        while (end > a && mb_tag_space(v->text[end - 1])) end--;
        while (a < end) {
            char c = v->text[a++];
            if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
            if (mb_tag_space(c) || c == '_') {
                while (a < end && (mb_tag_space(v->text[a]) || v->text[a] == '_')) a++;
                c = '-';
            }
            if (n == 32 || !((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || (c == '-' && n))) return 0;
            v->text[n++] = c;
        }
        if (!n) return 0;
        v->text[n] = 0;
        v->len = n;
        for (j = 0; j < kept; j++) if (!strcmp(tags->items[j]->text, v->text)) break;
        if (j == kept && kept >= 12) return 0;
        tags->items[i] = NULL;
        if (j < kept) mpj_free(v);
        else tags->items[kept++] = v;
    }
    tags->n = kept;
    return 1;
}

/* The author's fields of mod.json: name, author, homepage, requirements. */
static int mb_common_fields(sh_mb_bundle *b, const mpj *root)
{
    const mpj *name = mpj_get(root, "name");
    const mpj *author = mpj_get(root, "author"), *home = mpj_get(root, "homepage");
    const mpj *req = mpj_get(root, "requirements");
    const char *what = "mod.json";
    char *cause = NULL;

    if (!name || name->type != MPJ_STR || strlen(name->text) != name->len) {
        mb_error(b, "%s is missing its required name", what);
        return 0;
    }
    /* Name, author and homepage are as long as the author writes them. */
    b->name = mb_trimmed_dup(name);
    if (!b->name) { mb_error(b, "out of memory"); return 0; }
    if (!b->name[0]) { mb_error(b, "%s name is empty; give the mod a name and press Refresh", what); return 0; }
    if (author) {
        if (author->type != MPJ_STR || strlen(author->text) != author->len) { mb_error(b, "%s author must be a string", what); return 0; }
        b->author = mb_trimmed_dup(author);
        if (!b->author) { mb_error(b, "out of memory"); return 0; }
        if (!b->author[0]) { free(b->author); b->author = NULL; }
    }
    if (home) {
        if (home->type != MPJ_STR || strlen(home->text) != home->len) { mb_error(b, "%s homepage must be a string", what); return 0; }
        b->homepage = mb_trimmed_dup(home);
        if (!b->homepage) { mb_error(b, "out of memory"); return 0; }
        if (!b->homepage[0]) { free(b->homepage); b->homepage = NULL; }
        else if (!(mb_starts(b->homepage, "https://") || mb_starts(b->homepage, "http://")) ||
                 strpbrk(b->homepage, " \t\r\n\"<>")) {
            mb_error(b, "%s homepage must be an http:// or https:// address", what);
            return 0;
        }
    }
    if (req) {
        b->requirements = mb_requirements(req, &cause);
        if (!b->requirements) { mb_error(b, "%s %s", what, cause ? cause : "out of memory"); free(cause); return 0; }
    }
    return 1;
}

/* The author block of mod.json (the file without its "snapmap-plus" member). `block` is the builder block of
 * the same file, or NULL. A key mb_retired_key names refuses the folder; every other key that is not a known
 * field is kept verbatim in "extra" (strings, hud, companions, description, ...). */

int mb_descriptor_root(sh_mb_bundle *b, const mpj *root, const mpj *block, int building)
{
    char *cause = NULL;
    mb_buf extra = {0};
    int i;
    size_t kept = 0;
    const char *retired;
    if (root->type != MPJ_OBJ) { mb_error(b, "mod.json must contain one JSON object"); return 0; }
    if ((retired = mb_retired_key(root)) != NULL) {
        mb_error(b, SH_MB_EARLIER);
        return 0;
    }
    if (mpj_get(root, "files") || mpj_get(root, "bundle") || mpj_get(root, "build")) {
        mb_error(b, "mod.json has entries at its top level that Snapmap+ writes itself; remove them and press "
                 "Refresh");
        return 0;
    }
    if (block && block->type != MPJ_OBJ) { mb_error(b, "mod.json \"" SH_MB_BLOCK_KEY "\" must be an object"); return 0; }
    if (!mb_common_fields(b, root)) return 0;
    if (mpj_get(root, "tags") && !sh_mb_normalize_tags(mpj_get(root, "tags"))) {
        mb_error(b, "Use up to 12 tags in mod.json, each 1 to 32 letters, numbers or hyphens starting with a letter or number.");
        return 0;
    }
    {
        mpj tmp;
        memset(&tmp, 0, sizeof tmp);
        tmp.type = MPJ_OBJ;
        for (i = 0; i < root->n; i++) {
            static const char *const known[] = { "name", "author", "homepage", "requirements",
                                                 SH_MB_BLOCK_KEY, NULL };
            int k, is_known = 0;
            for (k = 0; known[k]; k++)
                if (strlen(known[k]) == root->klens[i] && memcmp(known[k], root->keys[i], root->klens[i]) == 0) is_known = 1;
            if (is_known) continue;
            if (!strcmp(root->keys[i], "strings") && root->items[i]->type != MPJ_OBJ) {
                mb_error(b, "mod.json strings needs an object of names and text");
                free(tmp.items); free(tmp.keys); free(tmp.klens);
                return 0;
            }
            if (root->klens[i] == 3 && memcmp(root->keys[i], "hud", 3) == 0 && root->items[i]->type != MPJ_OBJ) {
                mb_error(b, "mod.json %s must be an object", root->keys[i]);
                free(tmp.items); free(tmp.keys); free(tmp.klens);
                return 0;
            }
            if (!mpj_obj_append(&tmp, root->keys[i], root->klens[i], root->items[i])) {
                free(tmp.items); free(tmp.keys); free(tmp.klens);
                mb_error(b, "out of memory");
                return 0;
            }
            kept++;
        }
        if (kept) {
            if (!mb_json_canon(&tmp, &extra, &cause)) {
                mb_error(b, "mod.json: %s", cause ? cause : "out of memory");
                free(cause);
                free(tmp.items); free(tmp.keys); free(tmp.klens);
                free(extra.p);
                return 0;
            }
            b->extra = extra.p;
        }
        free(tmp.items); free(tmp.keys); free(tmp.klens);   /* items and keys belong to root */
    }
    return 1;
}

/* ---------------------------------------------------------------- walk ---- */


/* One file found in one of the mod's folders at `child` ("materials/...", "native/...": modauthor.h). */
void mb_walk_file(mb_walk *w, const char *child, unsigned long long size)
{
    char *cause = NULL;
    char *req_lower = NULL, *path_lower = mb_strdup(child);
    sh_mb_file *f;
    /* With a stock reader a file of a type a bundle cannot carry is refused
     * only after it is found not to be a copy of installed content. */
    int defer = w->stock;
    int deferred = 0;
    /* A mod carries no shader files (modauthor.h sh_ma_shader_file): the ones in an author's folder are not the
     * mod's, whatever they hold, and DOOM's own are served. A unit's composition keeps the files it was made with. */
    if (w->authored && sh_ma_shader_file(child)) { free(path_lower); return; }
    if (!path_lower) { mb_error(w->b, "out of memory"); return; }
    mb_lower(path_lower);
    if (w->authored && mb_starts(path_lower, "map-modules/") && mb_ends(path_lower, ".source.json")) {
        free(path_lower);
        return;
    }
    if (w->outside) {
        /* the file is named, and the sentence says whether it is DOOM's own */
        int dooms = w->r && w->r->stock && w->r->stock(w->r->stock_context, path_lower) == 1;
        char *why = sh_ma_outside_cause(child, dooms);
        mb_error(w->b, "%s", why ? why : "out of memory");
        free(why);
        free(path_lower);
        return;
    }
    if (!sh_mb_check_request(path_lower, &cause)) {
        mb_error(w->b, "%s: %s", child, cause);
        free(cause);
        free(path_lower);
        return;
    }
    if (w->authored && mb_starts(path_lower, "fonts/")) {
        if (!w->font_files) w->font_files = mpj_new(MPJ_ARR);
        if (!mpj_push(w->font_files, mpj_new_str(path_lower))) mb_error(w->b, "out of memory");
        free(path_lower);
        return;
    }
    if (!sh_ma_request(w->b->id, path_lower, &req_lower, &cause)) {
        if (cause) mb_error(w->b, "%s", cause);
        free(cause);
        free(path_lower);
        return;
    }
    if (w->editor_native && (!mb_starts(req_lower, "generated/decls/") || !mb_ends(req_lower, ".decl") ||
        !sh_mb_editor_time(req_lower) || strstr(req_lower, "/mods/"))) {
        mb_error(w->b, "editor/%s must be an editor declaration outside a mod namespace", child);
    } else if (!sh_mb_check_request(req_lower, &cause)) {
        mb_error(w->b, "%s: %s", child, cause);
    } else if (mb_rp_forbidden(req_lower) &&
               !(defer && mb_starts(req_lower, "decls/renderprogs/") && (deferred = 3))) {
        /* A render-program include is the one of these a folder may hold, and only as the game's own file
         * unchanged (a pointer): the campaign content's composition carries the campaign's includes that way
         * (SH_MB_RENDER_INCLUDE). Whether it is unchanged is settled below, where the game's files are read. */
        mb_error(w->b, "%s may not ship: %s", child, mb_rp_forbidden(req_lower));
    } else if (sh_mb_script_request(req_lower, NULL, NULL) == SH_MB_SCRIPT_MISPLACED) {
        char *where = sh_mb_script_where(child, w->b->id, w->folder);
        mb_error(w->b, "%s", where ? where : "out of memory");
        free(where);
    } else if (sh_script_node_reserved(w->b->id, req_lower)) {
        mb_error(w->b, "%s: " SH_MB_SCRIPT_NODE_RESERVED, child);
    } else if (!deferred && !sh_mb_extension_allowed(req_lower) && !sh_module_binary_path(req_lower) && !(defer && (deferred = 1))) {
        if (sh_mb_pointer_only_kind(req_lower))
            mb_error(w->b, "%s can only be an unchanged copy of the game's own file, and Snapmap+ could not "
                     "read the game's files to check it; start DOOM normally and press Refresh", child);
        else mb_error(w->b, "file type not allowed: %s", child);
    } else if (size == 0) {
        mb_error(w->b, "empty file: %s", child);
    } else if ((f = mb_add_file(w->b)) == NULL) {
        mb_error(w->b, "out of memory");
    } else {
        /* The recorded path is lower case with '/', whatever the spelling on disk (Windows opens it either
         * way); archives and installs use it. */
        f->path = path_lower;
        path_lower = NULL;
        f->request = req_lower;
        req_lower = NULL;
        f->size = size;
        f->deferred = deferred;
        w->b->total_size += size;
        if (!f->path) mb_error(w->b, "out of memory");
    }
    free(cause);
    free(req_lower);
    free(path_lower);
}

/* Every file below `dir` (rel: the folder's name), any depth: a folder holds as many
 * levels as Windows' path length allows, so the walk keeps its pending
 * folders on the heap rather than recursing. */
typedef struct mb_walk_dir_item { wchar_t *dir; char *rel; } mb_walk_dir_item;

static void mb_walk_dir(mb_walk *w, const wchar_t *top, const char *top_rel)
{
    mb_walk_dir_item *stack = NULL;
    size_t n = 0, cap = 0;
    mb_walk_dir_item cur;
    cur.dir = _wcsdup(top);
    cur.rel = mb_strdup(top_rel);
    if (!cur.dir || !cur.rel) { free(cur.dir); free(cur.rel); mb_error(w->b, "out of memory"); return; }
    for (;;) {
        WIN32_FIND_DATAW fd;
        wchar_t *pattern = mb_wjoin(cur.dir, L"*");
        HANDLE h = INVALID_HANDLE_VALUE;
        if (!pattern) mb_error(w->b, "out of memory");
        else {
            h = FindFirstFileExW(pattern, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, 0);
            free(pattern);
            if (h == INVALID_HANDLE_VALUE && GetLastError() != ERROR_FILE_NOT_FOUND)
                mb_error(w->b, "cannot list %s: %s", cur.rel, sh_reason_win32(GetLastError(), cur.rel, 0));
        }
        while (h != INVALID_HANDLE_VALUE) {
            char *name, *child;
            if (wcscmp(fd.cFileName, L".") != 0 && wcscmp(fd.cFileName, L"..") != 0) {
                name = sh_mb_utf8(fd.cFileName);
                child = name ? sh_textf("%s/%s", cur.rel, name) : NULL;
                if (!name) mb_error(w->b, "a file name under %s is not valid Unicode", cur.rel);
                else if (!child) mb_error(w->b, "out of memory");
                else if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
                    mb_error(w->b, "symbolic link or junction not allowed: %s", child);
                } else if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    mb_walk_dir_item sub;
                    sub.dir = mb_wjoin(cur.dir, fd.cFileName);
                    sub.rel = child;
                    if (n == cap) {
                        size_t grow = cap ? cap * 2 : 16;
                        mb_walk_dir_item *g = (mb_walk_dir_item *)realloc(stack, sizeof *stack * grow);
                        if (g) { stack = g; cap = grow; }
                    }
                    if (!sub.dir || n == cap) { free(sub.dir); mb_error(w->b, "out of memory"); }
                    else { stack[n++] = sub; child = NULL; }
                } else {
                    mb_walk_file(w, child, ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow);
                }
                free(child);
                free(name);
            }
            if (!FindNextFileW(h, &fd)) { FindClose(h); h = INVALID_HANDLE_VALUE; }
        }
        free(cur.dir);
        free(cur.rel);
        if (!n) break;
        cur = stack[--n];
    }
    free(stack);
}

/* The build has already translated author paths to engine names. Match the
 * provided type as well as the name, which may be shared across decl kinds. */
static void mb_skin_check(sh_mb_bundle *b)
{
    mpj *extra = sh_skin_extra(b->extra);
    const mpj *list = extra ? mpj_get(extra, "player_skins") : NULL;
    if (list && list->type != MPJ_ARR) mb_error(b, "mod.json player_skins must be an array");
    for (int i = 0; list && !b->errors && i < list->n; i++) {
        const mpj *row = list->items[i];
        const char *id = sh_skin_string(row, "id"), *name = sh_skin_string(row, "name");
        if (!id || strspn(id, "abcdefghijklmnopqrstuvwxyz0123456789_-") != strlen(id) ||
            6 + strlen(b->id) + sizeof SH_SKIN_PATH + strlen(id) > SH_SKIN_KEY_CAP) {
            mb_error(b, "mod.json player_skins entry %d needs a short id using a-z, 0-9, _ or -", i + 1);
            break;
        }
        if (sh_skin_row(extra, id) != row) mb_error(b, "mod.json player_skins repeats id %s", id);
        if (!name || !name[strspn(name, " \t\r\n")])
            mb_error(b, "mod.json player_skins %s needs a name", id);
        const mpj *desc = mpj_get(row, "description");
        if (desc && desc->type != MPJ_STR) mb_error(b, "mod.json player_skins %s description must be text", id);
        if (mpj_get(row, "fallback") && sh_skin_stock(sh_skin_string(row, "fallback")) < 0)
            mb_error(b, "mod.json player_skins %s fallback must be default, bare_hands or praetor", id);
        if (!mpj_get(row, "first_person") && !mpj_get(row, "third_person"))
            mb_error(b, "mod.json player_skins %s needs first_person or third_person", id);
        for (int third = 0; third < 2; third++) {
            const char *field = third ? "third_person" : "first_person";
            const char *model = sh_skin_string(row, field);
            int found = 0;
            if (!mpj_get(row, field)) continue;
            for (size_t k = 0; model && k < b->file_count && !found; k++) {
                const sh_mb_file *f = &b->files[k];
                if (f->absent || f->cls == SH_MB_CLASS_EDITOR || !f->ptype || !f->pname ||
                    _strnicmp(model, "mods/", 5) || _strnicmp(model + 5, b->id, strlen(b->id)) ||
                    model[5 + strlen(b->id)] != '/' || _stricmp(f->pname, model)) continue;
                found = !_stricmp(f->ptype, "md6Def") || (third && !_stricmp(f->ptype, "entityDef"));
            }
            if (!found) mb_error(b, "mod.json player_skins %s %s must name this mod's %s", id, field,
                                 third ? "entityDef or md6Def" : "md6Def");
        }
    }
    mpj_free(extra);
}

#include "modbundle_owners.inc"

int sh_mb_placeable(const sh_mb_bundle *b)
{
    if (b && (sh_skin_placeable(b->extra) || hud_placeable(b->extra))) return 1;
    /* on.input creates a Script node in the serving index, outside the
     * authored file list. Its shared scripts follow placements too. */
    if (b && b->scripts) {
        mpj *scripts = mpj_parse(b->scripts, strlen(b->scripts));
        const mpj *node = mpj_get(scripts, "node");
        int generated = node && node->type == MPJ_BOOL && node->b;
        mpj_free(scripts);
        if (generated) return 1;
    }
    for (size_t i = 0; b && i < b->file_count; i++) {
        const sh_mb_file *f = &b->files[i];
        if (((f->is_module || sh_mb_generated_tile(f)) && !f->stock && !f->shadowed) ||
            (f->ptype && ((!_stricmp(f->ptype, "snapEditorEntityDef") && f->cls != SH_MB_CLASS_EDITOR) ||
                          (!_stricmp(f->ptype, "snapAIEncounter") && f->pname)))) return 1;
    }
    return 0;
}

static void mb_walk_top(mb_walk *w)
{
    WIN32_FIND_DATAW fd;
    wchar_t *pattern = mb_wjoin(w->root, L"*");
    HANDLE h;
    if (!pattern) { mb_error(w->b, "out of memory"); return; }
    h = FindFirstFileExW(pattern, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, 0);
    free(pattern);
    if (h == INVALID_HANDLE_VALUE) { mb_error(w->b, "cannot list the mod folder: %s", sh_reason_win32(GetLastError(), "the mod folder", 0)); return; }
    do {
        char *name;
        /* The mod is mod.json and its folders by what things are (modauthor.h): a file beside mod.json (a
         * README, desktop.ini) and a folder whose name starts with '.' (.git) are ignored and never carried;
         * any other folder is a mistake the build names. */
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == L'.') continue;
        name = sh_mb_utf8(fd.cFileName);
        if (!name) { mb_error(w->b, "out of memory"); continue; }
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
            mb_error(w->b, "%s is a link to another folder; make it a real folder and press Refresh", name);
        } else if (!_stricmp(name, "rules")) {
            mb_error(w->b, "%s", sh_ma_retired_rules);
        } else if (_stricmp(name, "editor") && _stricmp(name, "player") && _stricmp(name, "gameplay") && _stricmp(name, "strings")) {
            wchar_t *sub = mb_wjoin(w->root, fd.cFileName);
            char *rel = sh_text(name);
            if (rel) mb_lower(rel);
            /* a folder that is none of the mod's: each file in it is refused by name */
            w->outside = !sh_ma_folder(name, strlen(name));
            if (sub && rel) mb_walk_dir(w, sub, rel);
            else mb_error(w->b, "out of memory");
            w->outside = 0;
            free(sub);
            free(rel);
        }
        free(name);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

/* ------------------------------------------------------ needs, namespace ---- */


static int mb_req_cmp(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }

int mb_req_has(const mb_req_index *ix, const char *r)
{
    return ix->n && bsearch(&r, ix->req, ix->n, sizeof(char *), mb_req_cmp) != NULL;
}

int mb_is_shadow(const sh_mb_bundle *b, const char *request)
{
    return b->shadow_count &&
           bsearch(&request, b->shadows, b->shadow_count, sizeof(char *), mb_str_cmp) != NULL;
}

/* The namespace `name` lies in when it is not this build's: its first "mods/<segment>/" component, when the
 * segment is not the build's salt (`*len` its length); NULL for a name in the build's namespace or in none. Asked
 * only of a name neither the build nor the game holds (a name the folder spells under an earlier salt is found in
 * the build first, mb_resolve_one), so a game name is never judged by its spelling. */
static const char *mb_foreign_name(const sh_mb_bundle *b, const char *name, size_t *len)
{
    const char *p, *seg, *end;
    size_t n;
    if (!b || !name) return NULL;
    for (p = name; *p; p++)
        if ((p == name || p[-1] == '/') && !_strnicmp(p, "mods/", 5)) break;
    if (!*p) return NULL;
    seg = p + 5;
    end = strchr(seg, '/');
    if (!end || end == seg) return NULL;
    n = (size_t)(end - seg);
    if (b->id[0] && strlen(b->id) == n && !_strnicmp(seg, b->id, n)) return NULL;
    *len = n;
    return seg;
}

/* 1 resolved, 0 absent, -1 cannot tell. */
static int mb_resolve_one(sh_mb_bundle *b, const mb_req_index *own, const sh_mb_resolver *r,
                          const sh_mb_need *need)
{
    char *cand[SH_MB_NEED_REQUESTS];
    int n = sh_mb_need_requests(need->type, need->name, cand, SH_MB_NEED_REQUESTS), i, unknown = 0, found = 0;
    if (n <= 0) return 0;
    for (i = 0; i < n && !found; i++) if (mb_req_has(own, cand[i])) { b->needs.local++; found = 1; }
    if (!found && b && b->spelled[0] && b->id[0] && _stricmp(b->spelled, b->id) != 0) {
        for (i = 0; i < n && !found; i++) {
            char *alt = NULL;
            if (sh_mb_rekey_path(cand[i], b->spelled, b->id, &alt) == 1 && alt) {
                mb_lower(alt);
                if (mb_req_has(own, alt)) { b->needs.local++; found = 1; }
                free(alt);
            }
        }
    }
    if (!found && (!r || !r->stock)) unknown = 1;
    else
        for (i = 0; i < n && !found; i++) {
            int got = r->stock(r->stock_context, cand[i]);
            if (got == 1) { b->needs.stock++; found = 1; }
            if (got < 0) unknown = 1;
        }
    sh_mb_requests_free(cand, n);
    return found ? 1 : unknown ? -1 : 0;
}

/* The installed text a file came from, for needs the game's own text leaves dangling: a pointer's text, or
 * the installed decl at a carried decl's request with the mods/<salt>/ segment cut (a copy of stock text
 * after the namespace rewrite). Loaded once per file, on its first unresolved need. */
typedef struct mb_twin {
    int state;                          /* 0 not looked up, 1 loaded, -1 none */
    sh_mb_file text;                    /* only needs, need_count used */
    char *source;
} mb_twin;

static void mb_twin_reset(mb_twin *t)
{
    size_t i;
    for (i = 0; i < t->text.need_count; i++) { free(t->text.needs[i].type); free(t->text.needs[i].name); }
    free(t->text.needs);
    free(t->source);
    memset(t, 0, sizeof *t);
}

static void mb_twin_load(mb_twin *t, const sh_mb_file *f)
{
    const sh_mb_stock_ops *ops = mb_stock();
    char sha[SH_MB_HASH_HEX + 1];
    unsigned long long size = 0;
    unsigned char *text = NULL;
    size_t len = 0;
    t->state = -1;
    if (!f->is_decl || !f->ptype || !ops || !ops->identify) return;
    if (!(t->source = sh_mb_strip_key(f->request))) return;
    if (ops->identify(ops->context, t->source, sha, &size) != SH_MB_STOCK_OK || strlen(sha) != SH_MB_HASH_HEX) return;
    if (sh_mb_stock_read(t->source, sha, &text, &len, f->path, NULL) != SH_MB_STOCK_OK) return;
    if (sh_decl_text_well_formed(text, len)) {
        mb_need_ctx nc = { &t->text, 0 };
        sh_mb_scan_needs(f->ptype, text, len, mb_need_cb, &nc);
        if (!nc.oom) t->state = 1;
    }
    HeapFree(GetProcessHeap(), 0, text);
}

/* The installed decl that names this unresolved need too, or NULL. */
static const char *mb_stock_names_too(mb_twin *t, const sh_mb_file *f, const sh_mb_need *need)
{
    char *cut;
    size_t i;
    if (f->stock && f->stock_source) return f->stock_source;
    if (!t->state) mb_twin_load(t, f);
    if (t->state != 1) return NULL;
    cut = sh_mb_strip_key(need->name);
    for (i = 0; i < t->text.need_count; i++) {
        const sh_mb_need *s = &t->text.needs[i];
        if (strcmp(s->type, need->type) != 0) continue;
        if (_stricmp(s->name, need->name) == 0 || (cut && _stricmp(s->name, cut) == 0)) { free(cut); return t->source; }
    }
    free(cut);
    return NULL;
}

/* What one file's scan found, joined to the build's: the first namespace other than the mod's own wins, as the
 * scan of every file in turn decides it (mb_spell_at). */
static void mb_spell_join(mb_spell *all, const char *one)
{
    if (!one[0]) return;
    if (!all->found[0] || (all->own && !strncmp(all->found, all->own, 8) && strncmp(one, all->own, 8))) {
        memcpy(all->found, one, 8);
        all->found[8] = 0;
    }
}

/* Keep a copy of the needs `f` holds from index `from` on in `x`. */
int mb_fact_needs(mb_fact *x, const sh_mb_file *f, size_t from)
{
    size_t k;
    if (f->need_count <= from) return 1;
    if (!(x->needs = (sh_mb_need *)calloc(f->need_count - from, sizeof *x->needs))) return 0;
    for (k = from; k < f->need_count; k++) {
        x->needs[x->need_count].type = mb_strdup(f->needs[k].type);
        x->needs[x->need_count].name = mb_strdup(f->needs[k].name);
        if (!x->needs[x->need_count].type || !x->needs[x->need_count].name) {
            free(x->needs[x->need_count].type);
            free(x->needs[x->need_count].name);
            return 0;
        }
        x->need_count++;
    }
    return 1;
}

static void mb_bank_event_cb(void *context, uint32_t id, uint32_t body_sum)
{
    sh_mb_file *f = (sh_mb_file *)context;
    if (!(f->bank_event_count & 63)) {
        uint32_t *ids = (uint32_t *)realloc(f->bank_ids, (f->bank_event_count + 64) * sizeof *ids), *sums;
        if (!ids) return;
        f->bank_ids = ids;
        if (!(sums = (uint32_t *)realloc(f->bank_sums, (f->bank_event_count + 64) * sizeof *sums))) return;
        f->bank_sums = sums;
    }
    f->bank_ids[f->bank_event_count] = id;
    f->bank_sums[f->bank_event_count++] = body_sum;
}

/* The bank of the build that holds the event `id`, or NULL. */
static const sh_mb_file *mb_bank_with(const sh_mb_bundle *b, uint32_t id)
{
    size_t i, k;
    for (i = 0; i < b->file_count; i++)
        for (k = 0; k < b->files[i].bank_event_count; k++)
            if (b->files[i].bank_ids[k] == id) return &b->files[i];
    return NULL;
}

typedef struct mb_bank_event { uint32_t id, sum; size_t file; } mb_bank_event;
static int mb_bank_event_cmp(const void *a, const void *b)
{
    const mb_bank_event *x = (const mb_bank_event *)a, *y = (const mb_bank_event *)b;
    return x->id != y->id ? (x->id < y->id ? -1 : 1) : x->file < y->file ? -1 : x->file > y->file;
}

/* The sound rules on a build's own sounds (modbundle.h): each broken one is one sentence. What would make the game
 * post another event than the mod's own stops the build; a sound that is only silent, or an event two banks make
 * differently, is a warning. */
static void mb_check_sounds(sh_mb_bundle *b)
{
    enum { SAID = 4 };
    char root[SH_MB_ID_MAX + 40];
    size_t i, k, rl, sl = strlen(b->id), banks = 0, events = 0, silent = 0, clashes = 0, ne = 0;
    mb_bank_event *all;
    _snprintf_s(root, sizeof root, _TRUNCATE, "generated/decls/sound/mods/%s/", b->id);
    rl = strlen(root);
    for (i = 0; i < b->file_count; i++) {
        char stem[SH_MB_BANK_STEM_MAX + 1];
        if (!b->files[i].stock && sh_mb_bank_stem(b->files[i].request, stem, sizeof stem)) banks++;
        events += b->files[i].bank_event_count;
    }
    for (i = 0; i < b->file_count; i++) {
        const sh_mb_file *f = &b->files[i];
        const char *rest, *leaf;
        char name[300];
        size_t ll, nl;
        uint32_t id;
        int ascii = 1;
        if (f->stock || f->speech || _strnicmp(f->request, root, rl)) continue;
        rest = f->request + rl;
        leaf = strrchr(rest, '/');
        leaf = leaf ? leaf + 1 : rest;
        ll = strlen(leaf);
        nl = strlen(rest);
        /* <leaf>_<salt>.decl: one of the mod's own sounds (a leaf without the ending borrows DOOM's event) */
        if (ll <= sl + 6 || _stricmp(leaf + ll - 5, ".decl") || leaf[ll - 6 - sl] != '_' || _strnicmp(leaf + ll - 5 - sl, b->id, sl))
            continue;
        ll -= sl + 6;
        for (k = 0; k < ll; k++) ascii &= (unsigned char)leaf[k] < 0x80;
        if (memchr(leaf, '.', ll)) {
            mb_error(b, "%s: a sound's file name can hold no '.' before its .decl, because the game cuts a sound's name "
                     "at its last '.' and would play another sound's event; rename the file", f->path);
            continue;
        }
        if (!ascii) {
            mb_error(b, "%s: a sound's file name can hold only unaccented letters, digits, _ and -, because the game "
                     "reads any other character two ways and would play another sound's event; rename the file", f->path);
            continue;
        }
        if (5 + sl + 1 + (nl - 5) > 255 || ll + 1 + sl > 250) {
            mb_error(b, "%s: this sound's name is too long for the game, which keeps a sound's name in 255 characters "
                     "and its last part in 250; shorten the file's name or its folders", f->path);
            continue;
        }
        if (ll + 6 > sizeof name) continue;
        _snprintf_s(name, sizeof name, _TRUNCATE, "play_%.*s", (int)ll, leaf);
        id = sh_mb_fnv1_lower(name, strlen(name));
        if (mb_bank_with(b, id)) continue;
        if (++silent > SAID) continue;
        if (!banks)
            mb_warn(b, "%s plays the event %s, and this mod has no sound bank to hold it, so it is silent; add the bank "
                    "that holds the event to sounds/, or borrow one of DOOM's events with a decl in decls/sound/", f->path, name);
        else if (ll > 5 && !_strnicmp(leaf, "play_", 5) && mb_bank_with(b, sh_mb_fnv1_lower(leaf, ll)))
            mb_warn(b, "%s plays the event %s, because the game adds play_ to a sound's name itself, and the mod's bank "
                    "holds %.*s; rename the file %.*s.decl", f->path, name, (int)ll, leaf, (int)(ll - 5), leaf + 5);
        else if (ll > 5 && !_strnicmp(leaf, "stop_", 5) && mb_bank_with(b, sh_mb_fnv1_lower(leaf, ll)))
            mb_warn(b, "%s plays the event %s, because the game adds play_ to every sound decl's name, so a decl "
                    "cannot post the bank's event %.*s; post it from a script with audio.post_event(\"%.*s\")", f->path,
                    name, (int)ll, leaf, (int)ll, leaf);
        else
            mb_warn(b, "%s plays the event %s, which none of this mod's sound banks holds, so it is silent; check the "
                    "file's name against the events in the bank", f->path, name);
    }
    if (silent > SAID)
        mb_warn(b, "%zu more sounds in sounds/ play events none of this mod's sound banks holds, so they are silent",
                silent - SAID);
    /* an event two banks hold is one event: made differently, the bank the game loaded first decides what plays */
    if (banks < 2 || !events || !(all = (mb_bank_event *)malloc(events * sizeof *all))) return;
    for (i = 0; i < b->file_count; i++)
        for (k = 0; k < b->files[i].bank_event_count; k++) {
            all[ne].id = b->files[i].bank_ids[k];
            all[ne].sum = b->files[i].bank_sums[k];
            all[ne++].file = i;
        }
    qsort(all, ne, sizeof *all, mb_bank_event_cmp);
    for (i = 1; i < ne; i++) {
        if (all[i].id != all[i - 1].id || all[i].file == all[i - 1].file || all[i].sum == all[i - 1].sum) continue;
        if (++clashes <= SAID)
            mb_warn(b, "%s and %s each hold an event of one name (id %08x) and make it differently, so the bank the "
                    "game loaded first decides which one plays; give the two events different names", b->files[all[i - 1].file].path,
                    b->files[all[i].file].path, all[i].id);
        while (i + 1 < ne && all[i + 1].id == all[i].id) i++;
    }
    if (clashes > SAID)
        mb_warn(b, "%zu more events are held by two of this mod's sound banks and made differently", clashes - SAID);
    free(all);
}

/* Speech decls (modbundle.h sh_mb_set_speech_baker), before the build reads its files: each is a source, taken
 * out of the build, and the line it speaks goes in as the file audio/<name>.wav. A decl in sounds/ that the file
 * cache holds unchanged was read as a sound decl by an earlier build and is not read again here. */
static void mb_speech_pass(sh_mb_bundle *b, const wchar_t *root, mb_cache *cache)
{
    sh_mb_speech_fn bake = (sh_mb_speech_fn)InterlockedCompareExchangePointer((PVOID volatile *)&g_mb_speech, NULL, NULL);
    typedef struct spoken { char *rel, *source; unsigned long long size; } spoken;
    spoken *lines = NULL;
    size_t i, k, n = b->file_count, nlines = 0, kept = 0;
    char *dir = NULL;
    if (bake) (void)bake(b->id, NULL, NULL, NULL, 0, NULL, NULL, NULL, NULL, 0);
    for (i = 0; i < n; i++) {
        sh_mb_file *f = &b->files[i];
        int in_audio = mb_starts(f->path, "audio/"), in_sounds = mb_starts(f->path, "sounds/"), made;
        unsigned long long mtime = 0;
        size_t len = 0, wav_len = 0, old_len = 0, skip = in_audio ? 6 : 7;
        unsigned char *text, *wav = NULL, *old;
        char why[400] = "", *name, *rel;
        wchar_t *full, *out;
        spoken *grown;
        if ((!in_audio && !in_sounds) || !mb_ends(f->path, ".decl") || strlen(f->path) <= skip + 5) continue;
        if (in_sounds && (!bake || (mb_cache_time(cache, f->path, f->size, &mtime) && mb_cache_find(cache, f->path, f->size, mtime))))
            continue;
        f->speech = in_audio;                              /* audio/ holds no decl the game reads */
        if (!bake) {
            mb_error(b, "%s: a speech decl is baked by Snapmap+ when it builds the mod, and this program cannot; build "
                     "the mod in Snapmap+", f->path);
            continue;
        }
        full = mb_file_wpath(root, f->path);
        text = full ? mb_read_wfile(full, MB_ANY_SIZE, &len) : NULL;
        free(full);
        if (!text) {
            if (in_audio) mb_error(b, "cannot read %s", f->path);
            continue;                                      /* a sound decl that does not read is named when it is read */
        }
        if (!dir) {
            wchar_t *probe = mb_speech_path(root, "audio/x.wav", 1), *leaf = probe ? wcsrchr(probe, L'\\') : NULL;
            if (leaf) *leaf = 0;
            dir = probe ? sh_mb_utf8(probe) : NULL;
            free(probe);
        }
        name = mb_strndup(f->path + skip, strlen(f->path) - skip - 5);
        rel = name ? sh_textf("audio/%s.wav", name) : NULL;
        made = dir && rel ? bake(b->id, name, f->path, (const char *)text, len, dir, &wav, &wav_len, why, sizeof why) : SH_LOOK_OOM;
        free(text);
        free(name);
        if (made == SH_LOOK_SAME) {
            if (in_audio)
                mb_error(b, "%s: audio/ holds .wav files and speech decls (a decl that begins with type speech), and "
                         "this is neither; move it to the folder for what it is", f->path);
            free(rel);
            continue;
        }
        f->speech = 1;
        if (made != SH_LOOK_CHANGED || !wav || !wav_len) {
            mb_error(b, "%s", made == SH_LOOK_MISTAKE && why[0] ? why : "out of memory");
            free(wav);
            free(rel);
            continue;
        }
        /* the line's own file beside the build: written when it is not there with these bytes */
        out = mb_speech_path(root, rel, 1);
        old = out ? mb_read_wfile(out, MB_ANY_SIZE, &old_len) : NULL;
        if (!out || ((!old || old_len != wav_len || memcmp(old, wav, wav_len)) && !mb_write_wfile(out, wav, wav_len))) {
            mb_error(b, "%s: the line it speaks could not be written under the mod's .build folder; check that the "
                     "folder can be written to and press Refresh", f->path);
            free(old);
            free(out);
            free(wav);
            free(rel);
            continue;
        }
        free(old);
        free(out);
        free(wav);
        if (!(grown = (spoken *)realloc(lines, (nlines + 1) * sizeof *grown))) { mb_error(b, "out of memory"); free(rel); continue; }
        lines = grown;
        lines[nlines].rel = rel;
        lines[nlines].source = mb_strdup(f->path);
        lines[nlines++].size = wav_len;
    }
    free(dir);
    for (i = 0; i < b->file_count; i++) {
        if (b->files[i].speech) { mb_file_free(&b->files[i]); continue; }
        if (kept != i) b->files[kept] = b->files[i];
        kept++;
    }
    b->file_count = kept;
    for (k = 0; k < nlines; k++) {
        sh_mb_file *f = NULL;
        char *request = NULL;
        for (i = 0; i < b->file_count && !f; i++) if (!strcmp(b->files[i].path, lines[k].rel)) f = &b->files[i];
        if (f)
            mb_error(b, "%s and the speech decl %s both make the mod's file %s; remove one of them", f->path,
                     lines[k].source ? lines[k].source : "", lines[k].rel);
        else if (!sh_ma_request(b->id, lines[k].rel, &request, NULL) || !(f = mb_add_file(b))) {
            mb_error(b, "out of memory");
            free(request);
        } else {
            f->path = lines[k].rel;
            lines[k].rel = NULL;
            f->request = request;
            f->size = lines[k].size;
        }
        free(lines[k].rel);
        free(lines[k].source);
    }
    free(lines);
}

#include "modbundle_weapon.inc"
#include "modbundle_enemy.inc"

/* Compile companions before indexing the payload. A compiler may append
 * files and reallocate the array, so walk the original indices only. */
static void mb_entity_sources(mb_walk *w, mb_enemies *plan)
{
    sh_mb_bundle *b = w->b;
    size_t count = b->file_count;
    if (!count) return;
    qsort(b->files, count, sizeof *b->files, mb_file_cmp);
    for (size_t i = 0; i < count && !b->errors; ++i) {
        const sh_mb_file *f = b->files + i;
        int entity = mb_starts(f->path, "entities/") && strlen(f->path) > 14;
        if (f->stock || f->absent || f->deferred || !mb_ends(f->path, ".decl") ||
            (!entity && !mb_starts(f->path, "decls/weapon/"))) continue;
        size_t len = 0;
        wchar_t *path = mb_file_wpath(w->root, f->path);
        char *text = path ? (char *)mb_read_wfile(path, MB_ANY_SIZE, &len) : NULL;
        free(path);
        char kind[48];
        if (text && sdk_first_type(text, len, kind, sizeof kind)) {
            if (!strcmp(kind, "weapon")) mb_wr_source(b, w->root, i, text, len);
            else if (entity && !strcmp(kind, "enemy")) mb_enemy_source(w, plan, i, text, len);
        }
        free(text);
    }
}

void mb_check_files(sh_mb_bundle *b, const wchar_t *root, const sh_mb_resolver *r, int from_unit)
{
    char ns_decl[SH_MB_ID_MAX + 8], ns_raw[SH_MB_ID_MAX + 8];
    mb_req_index own = { NULL, 0 };
    mb_names absent_own = { NULL, 0 }, synth = { NULL, 0 };
    const sh_mb_stock_ops *stock = mb_stock();
    mb_scripts scripts;
    mb_spell spell;
    mb_cache *cache = (mb_cache *)b->file_cache;
    size_t i, k;

    memset(&scripts, 0, sizeof scripts);
    memset(&spell, 0, sizeof spell);
    spell.own = b->id;
    _snprintf_s(ns_decl, sizeof ns_decl, _TRUNCATE, "mods/%s/", b->id);
    _snprintf_s(ns_raw, sizeof ns_raw, _TRUNCATE, "/mods/%s/", b->id);

    if (!from_unit) {
        mb_speech_pass(b, root, cache);
        sh_module_compile(b, root);
        if (b->errors) return;
    }
    qsort(b->files, b->file_count, sizeof(sh_mb_file), mb_file_cmp);
    own.req = (const char **)malloc(sizeof(char *) * (b->file_count ? b->file_count : 1));
    if (!own.req) { mb_error(b, "out of memory"); return; }
    for (i = 0; i < b->file_count; i++) own.req[i] = b->files[i].request;
    own.n = b->file_count;
    qsort(own.req, own.n, sizeof(char *), mb_req_cmp);
    for (i = 1; i < own.n; i++)
        if (strcmp(own.req[i - 1], own.req[i]) == 0) mb_error(b, "two files of this mod land on one game path, %s (they differ only in letter case); delete one",
                                                          own.req[i]);

    if (stock && stock->match && stock->expect && b->file_count) {
        const char **requests = (const char **)malloc(sizeof *requests * b->file_count);
        unsigned long long *sizes = (unsigned long long *)malloc(sizeof *sizes * b->file_count);
        if (requests && sizes) {
            for (i = 0; i < b->file_count; i++) { requests[i] = b->files[i].request; sizes[i] = b->files[i].size; }
            stock->expect(stock->context, requests, sizes, b->file_count);
        }
        free((void *)requests);
        free(sizes);
    }

    if (cache) {
        cache->of = (mb_fact **)calloc(b->file_count + 1, sizeof *cache->of);
        cache->hit = (unsigned char *)calloc(b->file_count + 1, 1);
        cache->nof = cache->of && cache->hit ? b->file_count : 0;
        if (!cache->nof || !mb_cache_reserve(cache, b->file_count)) cache = NULL;
    }

    for (i = 0; i < b->file_count; i++) {
        sh_mb_file *f = &b->files[i];
        char type[SH_MB_TYPE_CAP], *name = NULL;
        wchar_t *full;
        unsigned long long got = 0, mtime = 0;
        mb_head head;
        const char *forbidden = mb_rp_forbidden(f->request);
        /* what the cache holds of the file as it stands, and what this build learns of it */
        mb_fact *known = NULL, *made = NULL;
        mb_spell one;
        unsigned errors_before = b->errors;
        size_t notes_before = b->note_count, warns_before = b->warning_list_count;
        int timed = mb_cache_time(cache, f->path, f->size, &mtime), cacheable = 0;
        char kind = 'b';

        head.len = 0;
        memset(&one, 0, sizeof one);
        one.own = b->id;
        if (timed) known = mb_cache_find(cache, f->path, f->size, mtime);

        if (forbidden && f->deferred != 3) {
            mb_error(b, "%s may not ship: %s", f->path, forbidden);
            continue;
        }
        if (!sh_mb_logical_name(f->request, type, &name)) {
            if (f->deferred == 1) mb_error(b, "file type not allowed: %s", f->path);
            else mb_error(b, "%s: generated/decls/<type>/ names no decl type this game ships, or the name is empty", f->path);
            continue;
        }
        f->ptype = mb_strdup(type);
        f->pname = name;
        f->is_decl = mb_starts(f->request, "generated/decls/");
        f->is_module = strcmp(f->ptype ? f->ptype : type, "snapModule") == 0;
        f->shadowed = mb_is_shadow(b, f->request);
        if (!f->ptype || !f->pname) { mb_error(b, "out of memory"); continue; }

        if (f->absent && f->stock) continue;
        full = sh_mb_payload_wpath(root, f->path);
        if (!full) { mb_error(b, "out of memory"); continue; }

        if (known && (f->is_decl || f->is_module || sh_mb_is_map_material_decl(f->request) ||
                      (f->ptype && !strcmp(f->ptype, "handsSubweb"))
                      ? known->kind == 'd' && !mb_compiled_type(f->ptype)
                      : mb_ends(f->request, ".bnk") ? known->kind == 'k'
                      : known->kind == 'b' && sh_mb_script_request(f->request, NULL, NULL) <= 0)) {
            /* Unchanged since a build read it: what that build learned stands. */
            memcpy(f->blob, known->sha, sizeof f->blob);
            got = f->size;
            memcpy(head.bytes, known->head, known->head_len);
            head.len = known->head_len;
            strcpy_s(one.found, sizeof one.found, known->spell);
            if (known->kind == 'd') {
                mb_need_ctx nc = { f, 0, b };
                for (k = 0; k < known->need_count && !nc.oom; k++)
                    if (!mb_add_need(f, known->needs[k].type, known->needs[k].name, strlen(known->needs[k].name))) nc.oom = 1;
                for (k = 0; k < known->event_count && !nc.oom; k++)
                    mb_need_cb(&nc, MB_SOUND_EVENT, known->events[k], strlen(known->events[k]));
                for (k = 0; k < known->note_count; k++) mb_note(b, "%s", known->notes[k]);
                for (k = 0; k < known->warn_count; k++) mb_warn(b, "%s", known->warns[k]);
                if (nc.oom) mb_error(b, "out of memory");
            } else if (known->kind == 'k') {
                /* a bank's events, as "<id> <digest>" */
                for (k = 0; k < known->event_count; k++) {
                    char *sum = NULL;
                    uint32_t id = (uint32_t)strtoul(known->events[k], &sum, 16);
                    mb_bank_event_cb(f, id, sum ? (uint32_t)strtoul(sum, NULL, 16) : 0);
                }
            }
            known->live = 1;
            cache->of[i] = known;
            cache->hit[i] = 1;
            cache->hits++;
        } else if (f->is_decl || f->is_module || sh_mb_is_map_material_decl(f->request) ||
                   (f->ptype && !strcmp(f->ptype, "handsSubweb"))) {
            size_t len = 0;
            int stock_text = !_stricmp(b->id, SH_SALT_STOCK);
            unsigned char *text = mb_read_wfile(full, MB_ANY_SIZE, &len);
            if (!text) { mb_error(b, "cannot read %s", f->path); free(full); continue; }
            sh_mb_sha256_hex(text, len, f->blob);
            got = len;
            mb_head_feed(&head, text, len);
            mb_spelled_text(b, f, text, len, &one);
            kind = 'd';
            cacheable = !mb_compiled_type(f->ptype);
            if (!stock_text && stock && stock->match) {
                char *source = NULL;
                if (stock->match(stock->context, f->request, got, f->blob, head.bytes, head.len, &source) == SH_MB_STOCK_OK &&
                    source && sh_mb_check_source(source, NULL))
                    stock_text = 1;
                free(source);
            }
            if (!stock_text && stock && mb_decl_text(f)) {
                char ssha[SH_MB_HASH_HEX + 1];
                unsigned long long ssize = 0;
                unsigned char *game = NULL;
                size_t glen = 0;
                if (sh_mb_stock_identify(f->request, ssha, &ssize) == SH_MB_STOCK_OK &&
                    sh_mb_stock_read(f->request, ssha, &game, &glen, f->path, NULL) == SH_MB_STOCK_OK) {
                    stock_text = sh_mb_text_same(game, glen, text, len);
                    HeapFree(GetProcessHeap(), 0, game);
                }
            }
            /* read as the engine will: DOOM's own text as written, or the mod's names as the engine names them */
            if (!stock_text && f->ptype && !strcmp(f->ptype, "entityDef") && mb_starts(f->pname, ns_decl)) {
                mb_component_lookup lookup = { &own, r };
                char *bound = NULL;
                int has_bare = 0;
                if (!sh_mb_bind_use_components(b->id, (const char *)text, len, mb_bind_local_component, &lookup,
                                               &bound, &len, &has_bare)) {
                    mb_error(b, "out of memory"); free(text); free(full); continue;
                }
                if (has_bare) cacheable = 0;  /* a sibling component can be added or removed between builds */
                if (bound) { free(text); text = (unsigned char *)bound; }
            }
            if (!stock_text && !(text = mb_engine_text(b, text, &len))) { mb_error(b, "out of memory"); free(full); continue; }
            const char *blocked = NULL;
            if (!sh_decl_text_well_formed(text, len)) {
                mb_error(b, "%s is not a well-formed decl (unbalanced braces, quotes or comments, or a NUL byte)", f->path);
            } else if (!stock_text && (blocked = mb_forbidden_anim_event((const char *)text, len)) != NULL) {
                mb_error(b, "Remove %s from %s because this animation event changes settings or achievements outside the map.",
                         blocked, f->path);
                cacheable = 0;
            } else if (f->is_module) {
                mb_need_ctx nc = { f, 0, b };
                sh_dt *tree = sh_dt_parse((const char *)text, len, NULL, 0);
                sh_dt_node *entities = tree ? sh_dt_at(sh_dt_root(tree), "edit/module/entities") : NULL;
                mb_scan_refs("snapModule",text,len,mb_optional_need,mb_need_cb,&nc);
                for (int j=0; entities && j<entities->nkids; j++) {
                    sh_dt_node *v = sh_dt_child(entities->kids[j], "text");
                    if (!v || !v->val || v->val_n<2) continue;
                    mpj *s = mpj_parse_decoded(v->val,v->val_n,0);
                    if (s && s->type==MPJ_STR)
                        mb_scan_refs("entityDef",(const unsigned char *)s->text,s->len,mb_optional_need,mb_need_cb,&nc);
                    mpj_free(s);
                }
                sh_dt_free(tree);
                if (nc.oom) mb_error(b,"out of memory");
                qsort(f->needs,f->need_count,sizeof(sh_mb_need),mb_need_cmp);
            } else if (f->ptype && !strcmp(f->ptype, "handsSubweb")) {
                mb_need_ctx nc = { f, 0, b };
                mb_scan_refs("animWeb", text, len, mb_optional_need, mb_need_cb, &nc);
                if (nc.oom) mb_error(b, "out of memory");
                qsort(f->needs, f->need_count, sizeof(sh_mb_need), mb_need_cmp);
            } else {
                mb_need_ctx nc = { f, 0, b };
                mb_bare_ctx bc = { b, f };
                char *look = NULL, *notes = NULL;
                size_t look_len = 0;
                /* A material is read as the engine will read it: a look compiled (a mistake in one stops the
                 * build with its sentence) and the compiled text scanned. */
                sh_mb_look_fn look_fn = (sh_mb_look_fn)InterlockedCompareExchangePointer((PVOID volatile *)&g_mb_look, NULL, NULL);
                sh_mb_sdk_fn sdk_fn = (sh_mb_sdk_fn)InterlockedCompareExchangePointer((PVOID volatile *)&g_mb_sdk, NULL, NULL);
                int refused = 0, is_mat = !strcmp(f->ptype, "material") || !strcmp(f->ptype, "material2");
                char *sdk_needs = NULL;
                if (sdk_fn && mb_compiled_type(f->ptype)) {
                    /* the SDK's compilers: a look, an effect, an environment, values that change; the request path
                     * names the decl's type and name (an effect's emitter is named after it) */
                    char why[400];
                    int lr = sdk_fn(f->request, (const char *)text, len, &look, &look_len, why, sizeof why, &notes,
                                    &sdk_needs, from_unit);
                    if (lr == SH_LOOK_MISTAKE) {
                        /* the sentence names the file by its base name; the build names the file */
                        mb_error(b, "%s", why);
                        refused = 1;
                    } else if (lr == SH_LOOK_OOM) { mb_error(b, "out of memory"); refused = 1; }
                    for (char *n = notes; n && *n;) {
                        char *e = strchr(n, '\n');
                        if (e) *e = 0;
                        mb_note(b, "%s", n);
                        n = e ? e + 1 : NULL;
                    }
                    free(notes);
                    notes = NULL;
                    for (char *n = sdk_needs; !refused && n && *n;) {
                        char *e = strchr(n, '\n'), *sp = strchr(n, ' ');
                        if (e) *e = 0;
                        if (sp && (!e || sp < e)) {
                            *sp = 0;
                            if (!strcmp(n, "provides")) {
                                char *sp2 = strchr(sp + 1, ' ');
                                if (sp2) {
                                    char *cand[SH_MB_NEED_REQUESTS];
                                    int nc2, ci;
                                    *sp2 = 0;
                                    nc2 = sh_mb_need_requests(sp + 1, sp2 + 1, cand, SH_MB_NEED_REQUESTS);
                                    for (ci = 0; ci < nc2; ci++) {
                                        mb_names_add(&synth, cand[ci]);
                                        if (!mb_record_generated(f, cand[ci])) nc.oom = 1;
                                    }
                                    sh_mb_requests_free(cand, nc2);
                                }
                            } else {
                                mb_need_cb(&nc, n, sp + 1, strlen(sp + 1));
                            }
                        }
                        n = e ? e + 1 : NULL;
                    }
                    free(sdk_needs);
                } else if (look_fn && is_mat) {
                    char why[400];
                    int lr = look_fn(f->path, (const char *)text, len, &look, &look_len, why, sizeof why, &notes);
                    if (lr == SH_LOOK_MISTAKE) { mb_error(b, "%s", why); refused = 1; }
                    else if (lr == SH_LOOK_OOM) { mb_error(b, "out of memory"); refused = 1; }
                    for (char *n = notes; n && *n;) {
                        char *e = strchr(n, '\n');
                        if (e) *e = 0;
                        mb_note(b, "%s", n);
                        n = e ? e + 1 : NULL;
                    }
                    free(notes);
                }
                if (!refused)
                    mb_scan_refs(f->ptype, look ? (const unsigned char *)look : text, look ? look_len : len, mb_optional_need, mb_need_cb, &nc);
                free(look);
                if (nc.oom) mb_error(b, "out of memory");
                qsort(f->needs, f->need_count, sizeof(sh_mb_need), mb_need_cmp);
                sh_mb_scan_bare_hyphen(text, len, mb_bare_cb, &bc);
            }
            free(text);
        } else if (mb_ends(f->request, ".bnk")) {
            /* A bank is read whole: its header must name the id the game will
             * load it as. */
            size_t len = 0;
            unsigned char *bytes = mb_read_wfile(full, MB_ANY_SIZE, &len);
            char stem[SH_MB_BANK_STEM_MAX + 1], *cause = NULL;
            if (!bytes) { mb_error(b, "cannot read %s", f->path); free(full); continue; }
            sh_mb_sha256_hex(bytes, len, f->blob);
            got = len;
            mb_head_feed(&head, bytes, len);
            if (sh_mb_bank_stem(f->request, stem, sizeof stem) && !sh_mb_bank_header_ok(bytes, len, stem, &cause))
                mb_error(b, "%s: %s", f->path, cause);
            free(cause);
            (void)sh_mb_bank_event_ids(bytes, len, mb_bank_event_cb, f);
            free(bytes);
            kind = 'k';
            cacheable = 1;
        } else if (sh_mb_script_request(f->request, NULL, NULL) > 0) {
            /* A script is read whole: checked, compiled and scanned (mb_script_file). */
            size_t len = 0;
            unsigned char *text = mb_read_wfile(full, (size_t)-1, &len);
            if (!text) { mb_error(b, "cannot read %s", f->path); free(full); continue; }
            sh_mb_sha256_hex(text, len, f->blob);
            got = len;
            mb_head_feed(&head, text, len);
            mb_spelled_text(b, f, text, len, &one);
            scripts.files++;
            scripts.bytes += len;
            if (got == f->size) mb_script_file(b, i, text, len, &scripts, r);
            free(text);
        } else if (!mb_hash_wfile_spell(full, &got, f->blob, sh_mb_pixel_kind(f->request) ? NULL : &one, &head)) {
            mb_error(b, "cannot read %s", f->path);
            free(full);
            continue;
        } else cacheable = 1;
        free(full);
        mb_spell_join(&spell, one.found);
        if (got != f->size) { mb_error(b, "%s changed while Snapmap+ was building the mod; save your work and press Refresh", f->path); continue; }
        if (cache && !cache->of[i]) cache->misses++;
        if (cache && !cache->of[i] && cacheable && timed && b->errors == errors_before &&
            (made = mb_cache_new(cache, f->path, f->size, mtime)) != NULL) {
            /* What reading it gave, for the next build. */
            int kept = 1;
            memcpy(made->sha, f->blob, sizeof made->sha);
            made->kind = kind;
            strcpy_s(made->spell, sizeof made->spell, one.found);
            memcpy(made->head, head.bytes, head.len);
            made->head_len = (unsigned)head.len;
            if (kind == 'd') {
                kept = mb_fact_needs(made, f, 0);
                for (k = 0; kept && k < f->event_count; k++) kept = mb_cache_push(&made->events, &made->event_count, f->events[k]);
                for (k = notes_before; kept && k < b->note_count; k++) kept = mb_cache_push(&made->notes, &made->note_count, b->notes[k]);
                for (k = warns_before; kept && k < b->warning_list_count; k++)
                    kept = mb_cache_push(&made->warns, &made->warn_count, b->warning_list[k]);
            } else if (kind == 'k') {
                for (k = 0; kept && k < f->bank_event_count; k++) {
                    char pair[24];
                    _snprintf_s(pair, sizeof pair, _TRUNCATE, "%x %x", f->bank_ids[k], f->bank_sums[k]);
                    kept = mb_cache_push(&made->events, &made->event_count, pair);
                }
            }
            if (kept) cache->of[i] = made;
            else { mb_fact_free(made); cache->n--; }
        }

        /* A carried copy of installed content becomes a stock pointer,
         * matched by size and hash (path first, then renamed copies). */
        if (stock && stock->match) {
            char *source = NULL;
            if (stock->match(stock->context, f->request, f->size, f->blob, head.bytes, head.len, &source) == SH_MB_STOCK_OK &&
                source &&
                sh_mb_check_source(source, NULL)) {
                f->stock = 1;
                f->stock_source = source;
            } else {
                free(source);
            }
        }
        /* Identity of decl text is textual: line ends are not content. */
        if (!f->stock && stock && mb_decl_text(f)) mb_text_pointer(b, f, root);
        if (!f->stock && sh_module_binary_path(f->request)) {
            size_t bytes=0;
            wchar_t *file=sh_mb_payload_wpath(root,f->path);
            unsigned char *data=file?mb_read_wfile(file,16u<<20,&bytes):NULL;
            char *owner=sh_textf("%.*s.decl",(int)(strrchr(f->request,'/')-f->request),f->request);
            int valid=owner && mb_req_has(&own,owner) && data &&
                (mb_ends(f->request,".sbsp") ? sh_module_sound_valid(data,bytes) : sh_module_ambient_valid(data,bytes));
            if (!valid) mb_error(b,"%s: check the module owner and rebuild the invalid sound or lighting data.",f->path);
            free(owner);free(file);free(data);
        }
        if (!f->stock && f->deferred) {
            if (f->deferred == 3) mb_error(b, "%s may not ship: %s", f->path, forbidden ? forbidden : "it is not the game's own file");
            else if (f->deferred == 1 && sh_mb_pointer_only_kind(f->request))
                mb_error(b, "%s is not the game's own file: a .sbsp, .ambientsh, .tome or .pages file can only be an "
                         "unchanged copy of the game's; delete it", f->path);
            else mb_error(b, "file type not allowed: %s", f->path);
            continue;
        }
        if (f->stock && f->deferred == 3) {
            /* The game's include: what its text includes in turn is needed with it (mb_closure_add reads a
             * borrowed one the same way). */
            unsigned char *inc = NULL;
            size_t inc_len = 0;
            if (sh_mb_stock_read(f->stock_source, f->blob, &inc, &inc_len, f->path, NULL) == SH_MB_STOCK_OK) {
                mb_need_ctx nc = { f, 0, b };
                mb_scan_refs(SH_MB_RENDER_INCLUDE, inc, inc_len, mb_optional_need, mb_need_cb, &nc);
                HeapFree(GetProcessHeap(), 0, inc);
                if (nc.oom) mb_error(b, "out of memory");
                qsort(f->needs, f->need_count, sizeof(sh_mb_need), mb_need_cmp);
            }
        }

        {
            /* The file's path and bytes decide what it is (mb_class_of): installed content under the game's
             * own name is a surface, a name under the key an addition or a borrow, any other game name a
             * shadow (an edited copy for a decl, mb_derive_edits) or an editor tweak; a binary there is
             * refused. */
            char *why = NULL;
            int restore = f->stock && f->stock_source && sh_mb_stock_restore(f->request, f->stock_source);
            int in_ns = !restore && mb_ns_test(b, f, &why);
            if (restore) {
                /* a surface: the game's own bytes at the game's own name */
            } else if (mb_ends(f->request, ".bnk")) {
                if (in_ns && f->stock) {
                    mb_error(b, "%s is a copy of a game sound bank; a mod's bank must be its own, so delete it or rebuild it under "
                                "its own name", f->path);
                } else if (!in_ns) {
                    int got = r && r->stock ? r->stock(r->stock_context, f->request) : -1;
                    if (got == 1)
                        mb_error(b, "%s: the game loads its own sound banks before mods, so a mod cannot replace one; "
                                 "delete it and put your sounds in a bank of your own", f->path);
                    else mb_error(b, "%s", why);
                }
            } else if (in_ns) {
                /* A family member is named by its family, which must be the mod's own. */
                /* "virtualtextures/" then "/mods/<salt>/" from its '/' on */
                if (!f->is_decl && sh_mb_vt_member(f->request, NULL, NULL) &&
                    _strnicmp(f->request + 15, ns_raw, strlen(ns_raw)) != 0)
                    mb_error(b, "%s: a virtual-texture family member must be virtualtextures/mods/<this folder's name>/<family>_sq<N>.mega2",
                             f->path);
            } else {
                int got = r && r->stock ? r->stock(r->stock_context, f->request) : -1;
                /* A changed DOOM file (native/): a decl is an edited copy (mb_derive_edits), any other kind
                 * a replacement served at DOOM's name only in maps that use the mod (a shadow). A native/
                 * path DOOM does not hold is the mod's own and goes in its kind's folder. */
                if (got == 1) {
                    f->shadowed = 1;
                } else if (got == 0) {
                    char *own_path = sh_ma_kind_path(f->request);
                    if (own_path)
                        mb_error(b, "This mod was not built: %s is not one of DOOM's files, so it is the mod's own; move "
                                 "it to %s.", f->path, own_path);
                    else
                        mb_error(b, "This mod was not built: %s is not one of DOOM's files, so it is the mod's own. %s",
                                 f->path, sh_ma_kind_list());
                    free(own_path);
                } else {
                    mb_error(b, "%s: %s, and Snapmap+ could not read the game's files to tell whether it replaces "
                             "one; start DOOM normally and press Refresh", f->path, why);
                }
            }
            free(why);
        }
    }

    memcpy(b->spelled, spell.found, sizeof b->spelled);
    if (!from_unit) mb_check_sounds(b);   /* the author's build holds the rules; a composition serves what was published */
    mb_companion_needs(b);
    mb_scene_needs(b);

    /* A module is placed through its snapModuleInfo, which must travel with it. */
    for (i = 0; i < b->file_count; i++) {
        char *info;
        if (!b->files[i].is_module) continue;
        info = sh_mb_module_info_request(b->files[i].request);
        if (!info || !mb_req_has(&own, info)) {
            char *where = info ? sh_ma_path(b->id, info) : NULL;
            mb_error(b, "%s: a snapModule needs its snapModuleInfo %s in the same mod", b->files[i].path,
                     where ? where : info ? info : "?");
            free(where);
        }
        free(info);
    }

    /* Pointers carry nothing: the caps count the carried files only. */
    b->total_size = 0;
    b->stock_count = 0;
    b->stock_bytes = 0;
    for (i = 0; i < b->file_count; i++) {
        if (b->files[i].stock) { b->stock_count++; b->stock_bytes += b->files[i].size; }
        else b->total_size += b->files[i].size;
    }

    /* Additive mods: the shadows are derived from the files, so the
     * canonical manifest of a mod that listed exactly its replacements keeps
     * its text and hash. */
    mb_derive_shadows(b);

    /* Each md6Def's model is whole: its mesh's skeleton and default clip. */
    for (i = 0; i < b->file_count; i++)
        if (!mb_cooked_material_needs(b, i, root) || (b->files[i].is_decl && !mb_model_needs(b, i, r, root)))
            mb_error(b, "out of memory");

    /* Campaign-only content the served decls need joins the bundle as
     * pointers before the needs are resolved. */
    if (!b->errors) {
        size_t before = b->file_count;
        mb_close_campaign(b, r, root);
        if (b->file_count != before) {
            b->stock_count=0;b->stock_bytes=0;
            for (i = 0; i < b->file_count; i++)
                if (b->files[i].stock) {
                    b->stock_count++;b->stock_bytes+=b->files[i].size;
                }
            free(own.req);
            own.req = (const char **)malloc(sizeof(char *) * (b->file_count + synth.n));
            own.n = 0;
            if (!own.req) { mb_error(b, "out of memory"); mb_names_free(&synth); mb_scripts_free(&scripts); return; }
            for (i = 0; i < b->file_count; i++) own.req[own.n++] = b->files[i].request;
            for (i = 0; i < synth.n; i++) own.req[own.n++] = synth.v[i];
            qsort(own.req, own.n, sizeof(char *), mb_req_cmp);
        }
    }
    if (synth.n && own.n == b->file_count) {
        const char **grown = (const char **)realloc((void *)own.req, sizeof(char *) * (b->file_count + synth.n));
        if (!grown) { mb_error(b, "out of memory"); mb_names_free(&synth); mb_scripts_free(&scripts); free(own.req); return; }
        own.req = grown;
        for (i = 0; i < synth.n; i++) own.req[own.n++] = synth.v[i];
        qsort(own.req, own.n, sizeof(char *), mb_req_cmp);
    }

    /* Needs: the mod's own files, then the game's. A mod is whole in itself: nothing another mod holds settles a
     * need, and a name in another mod's namespace is refused (mb_foreign_name). */
    for (i = 0; i < b->file_count; i++) {
        sh_mb_file *f = &b->files[i];
        mb_twin twin;
        memset(&twin, 0, sizeof twin);
        for (k = 0; k < f->need_count; k++) {
            int got = mb_resolve_one(b, &own, r, &f->needs[k]);
            const char *also, *foreign;
            size_t foreign_len = 0;
            b->needs.total++;
            if (got == 1) continue;
            b->needs.unresolved++;
            if (got == 0 && f->shadowed && f->needs[k].name && b->id[0] && !_strnicmp(f->needs[k].name, "mods/", 5) &&
                !_strnicmp(f->needs[k].name + 5, b->id, strlen(b->id)) && f->needs[k].name[5 + strlen(b->id)] == '/')
                mb_names_add(&absent_own, f->needs[k].name);
            /* Game text brought along for completeness: what it names and no
             * archive holds, the game already plays without. */
            if (f->closure) continue;
            if (got == 0 && (foreign = mb_foreign_name(b, f->needs[k].name, &foreign_len)) != NULL) {
                mb_error(b, "%s names %s %s, which this mod does not hold: mods/%.*s/ is not this mod's namespace, and "
                         "a mod uses only its own files and DOOM's. Copy what it names into this mod and name the copy "
                         "by its folder.", f->path, f->needs[k].type, f->needs[k].name, (int)foreign_len, foreign);
                continue;
            }
            /* Stock materials name virtual-texture source images that have no
             * standalone image resource, so an unresolved image is reported,
             * not refused. */
            if (strcmp(f->needs[k].type, "image") == 0 || strcmp(f->needs[k].type, "transsortatlas") == 0)
                mb_warn(b, "%s needs %s %s, which resolves to nothing", f->path, f->needs[k].type, f->needs[k].name);
            /* A shadow replaces a stock file whose own text may name content the game ships without (the
             * stock hands model names six animations no archive holds); the engine already tolerates those
             * names, so a replacement that keeps them is reported, not refused. */
            else if (f->shadowed && got == 0)
                mb_warn(b, "%s needs %s %s, which resolves to nothing (a replaced stock file: reported, not refused)",
                        f->path, f->needs[k].type, f->needs[k].name);
            /* The game's own text of the decl this file is a copy of names the same missing resource (stock
             * md6Defs keep event and alias blocks of clips no archive holds): the engine tolerates it, so
             * the copy is reported, not refused. A need only the mod introduces stays an error. */
            else if (got == 0 && (also = mb_stock_names_too(&twin, f, &f->needs[k])) != NULL)
                mb_warn(b, "%s names %s %s, which no archive holds; the game's own %s names it too", f->path,
                        f->needs[k].type, f->needs[k].name, also);
            /* An animWeb clip no archive holds is reported, not refused (the
             * engine tolerates it). */
            else if (got == 0 && f->ptype && strcmp(f->ptype, "animWeb") == 0 && strcmp(f->needs[k].type, "anim") == 0)
                mb_warn(b, "%s names anim %s, which no archive holds (an animWeb clip: reported, not refused)", f->path,
                        f->needs[k].name);
            /* A clip a animation_events md6Def gives rows to and the mod does not carry: those rows never
             * play, and the mod still builds (clip_events.h). */
            else if (got == 0 && f->ptype && !strcmp(f->ptype, "md6Def") && !strcmp(f->needs[k].type, "anim") &&
                     mb_ce_listed(b, f->pname))
                mb_warn(b, "mod.json animation_events: \"%s\" adds rows to \"%s\", which this mod does not carry, so those "
                        "rows never play. Check the clip's name, or add the clip to the mod.", f->pname,
                        f->needs[k].name);
            /* Effects, particles, ribbons and movies likewise. */
            else if (got == 0 && (!strcmp(f->needs[k].type, "particle") || !strcmp(f->needs[k].type, "ribbon") ||
                                  !strcmp(f->needs[k].type, "swf") ||
                                  (f->ptype && (!strcmp(f->ptype, "fx") || !strcmp(f->ptype, "particle") ||
                                                !strcmp(f->ptype, "ribbon")))))
                mb_warn(b, "%s names %s %s, which no archive holds (an effect's or a movie's reference: reported, not "
                        "refused)", f->path, f->needs[k].type, f->needs[k].name);
            else if (got < 0)
                mb_error(b, "%s needs %s %s, which this mod does not include, and Snapmap+ could not read the game's "
                         "files to look for it; start DOOM normally and press Refresh",
                         f->path, f->needs[k].type, f->needs[k].name);
            else
                mb_error(b, "%s needs %s %s, which resolves to nothing", f->path, f->needs[k].type, f->needs[k].name);
        }
        mb_twin_reset(&twin);
    }
    mb_warn_native_same(b);
    mb_scripts_finish(b, &own, &scripts);
    mb_scripts_free(&scripts);
    mb_classify_all(b);
    mb_derive_edits(b, root, &absent_own);
    mb_names_free(&absent_own);
    mb_names_free(&synth);
    mb_registries(b, root);
    mb_report(b);
    free(own.req);
    if (!b->errors) mb_check_renderprogs(b, root);
}

char *sh_mb_read_unit_source(const sh_mb_bundle *b, const char *folder, size_t *size)
{
    if (b->unit_source && !b->cvar_source_hash[0]) {
        *size = strlen(b->unit_source);
        return mb_strdup(b->unit_source);
    }
    char *path = sh_textf("%s\\mod.json", folder);
    char *source = path ? (char *)sh_mb_read_file(path, MB_ANY_SIZE, size) : NULL;
    free(path);
    if (source && b->cvar_source_hash[0]) {
        char *completed;
        int ok = mb_source_update(b, source, *size, &completed, size, NULL);
        if (!ok || completed) { free(source); source = completed; }
    }
    if (source && b->unit_source) {
        free(source);
        source = mb_strdup(b->unit_source);
        *size = source ? strlen(source) : 0;
    }
    return source;
}

static int mb_write_manifest(const sh_mb_bundle *b, const char *folder, const char *block, char **cause)
{
    wchar_t *root = folder ? sh_mb_wpath(folder) : NULL, *path = NULL, *manifest = NULL;
    char *existing = NULL, *synth = NULL, *source = NULL;
    const char *input;
    size_t size = 0, length = 0;
    mpj *doc = NULL;
    const mpj *identity;
    const char *salt;
    int ok = 0;
    if (!block || !root || !(path = mb_wjoin(root, L"mod.json"))) { mb_cause(cause, "out of memory"); goto done; }
    existing = (char *)mb_read_wfile(path, MB_ANY_SIZE, &size);
    if (!existing && GetLastError() != ERROR_FILE_NOT_FOUND) { mb_cause(cause, "cannot read mod.json"); goto done; }
    if (!existing) synth = mb_author_synth(b, &size);
    if ((!existing && !synth) || !(doc = mb_json_parse(existing ? existing : synth, size, NULL)) || doc->type != MPJ_OBJ) {
        mb_cause(cause, "mod.json is missing or is not a JSON object");
        goto done;
    }
    identity = mpj_get(doc, SH_MB_BLOCK_KEY);
    salt = mb_identity(identity);
    if (identity && (!salt || strcmp(salt, b->id))) { mb_cause(cause, "The mod's identity changed; press Refresh."); goto done; }
    input = existing ? existing : synth;
    /* Only the identity belongs in the local descriptor. Never commit the
     * campaign projection, even when adding the first salt. */
    if (!mb_source_current(b, existing, size, cause)) goto done;
    if (!identity || identity->n > (mpj_get(identity, "campaign_cvars") ? 3 : 2)) {
        source = existing ? sh_mb_salt_modjson(input, size, NULL, b->id, &length)
                          : mb_salt_source(input, size, NULL, b->id, b->campaign_cvars, &length);
        if (!source) { mb_cause(cause, "cannot prepare mod.json"); goto done; }
        input = source;
        size = length;
    }
    if ((!existing || strcmp(input, existing)) && !mb_write_wfile(path, input, size)) {
        mb_cause(cause, "cannot save mod.json"); goto done;
    }
    manifest = mb_manifest_path(root, 1);
    ok = manifest && mb_write_wfile(manifest, block, strlen(block));
    if (ok && b->validated) mb_editor_prune(root, b);
    if (!ok) mb_cause(cause, "cannot save the mod's build: %s", sh_reason_win32(GetLastError(), ".build", strlen(block)));
done:
    mpj_free(doc);
    free(existing);
    free(synth);
    free(source);
    free(manifest);
    free(path);
    free(root);
    return ok;
}

static void mb_cache_write(const sh_mb_bundle *b, const char *folder)
{
    /* A build saved somewhere else (a copy of the mod in a store) takes no cache: its files are other files. */
    const mb_cache *c = (const mb_cache *)b->file_cache;
    wchar_t *root = c && c->root && folder ? sh_mb_wpath(folder) : NULL;
    if (root && !_wcsicmp(root, c->root)) mb_cache_save(b, root);
    free(root);
}

int sh_mb_write(const sh_mb_bundle *b, const char *folder, char **cause)
{
    char *block;
    int ok;
    if (!b || b->errors || !b->canonical) return mb_cause(cause, "the mod has errors, so its build cannot be saved");
    block = mb_block_text(b, 0);
    ok = mb_write_manifest(b, folder, block, cause);
    free(block);
    if (ok) mb_cache_write(b, folder);
    return ok;
}

int sh_mb_write_failed(const sh_mb_bundle *b, const char *folder, char **why)
{
    char *block, num[32];
    mb_buf o = {0};
    int ok;
    if (!b || !sh_salt_valid(b->id, strlen(b->id))) return mb_cause(why, "This mod folder has not been scanned yet; press Refresh in the Mods tab");
    mb_puts(&o, "{\"format\":2,\"salt\":");
    mb_put_jcstr(&o, b->id);
    _snprintf_s(num, sizeof num, _TRUNCATE, ",\"rules\":%d", SH_MB_RULES);
    mb_puts(&o, num);
    if (b->built > 0) {
        _snprintf_s(num, sizeof num, _TRUNCATE, ",\"built\":%lld", b->built);
        mb_puts(&o, num);
    }
    if (b->tree[0]) { mb_puts(&o, ",\"tree\":"); mb_put_jcstr(&o, b->tree); }
    mb_puts(&o, ",\"cause\":");
    mb_put_jcstr(&o, b->first_cause && b->first_cause[0] ? b->first_cause : "the build failed");
    mb_puts(&o, "}");
    block = o.oom ? NULL : mb_pretty(o.p, o.n);
    ok = mb_write_manifest(b, folder, block, why);
    free(o.p);
    free(block);
    /* what the files that did read gave is kept: the next Refresh reads the one being corrected */
    if (ok) mb_cache_write(b, folder);
    return ok;
}

int sh_mb_set_state(const char *folder, int validated, const char *cause, char **why)
{
    sh_mb_bundle b;
    int ok;
    if (!sh_mb_load_folder(folder, &b)) {
        mb_cause(why, "%s", sh_mb_first_cause(&b));
        sh_mb_free(&b);
        return 0;
    }
    if (b.validated == (validated != 0) && strcmp(sh_mb_state_cause(&b), validated ? "" : (cause ? cause : "")) == 0) {
        sh_mb_free(&b);
        return 1;
    }
    b.validated = validated != 0;
    if (!sh_mb_set_state_cause(&b, validated ? NULL : (cause ? cause : ""))) {
        sh_mb_free(&b);
        return mb_cause(why, "out of memory");
    }
    ok = sh_mb_write(&b, folder, why);
    sh_mb_free(&b);
    return ok;
}

/* -------------------------------------------------------- salt paths ---- */

int sh_mb_salt_paths_check(const sh_mb_bundle *b, char **cause)
{
    size_t i;
    int pass;
    if (!b || !sh_salt_valid(b->id, strlen(b->id))) return mb_cause(cause, "This mod folder has not been scanned yet; press Refresh in the Mods tab");
    for (i = 0; i < b->file_count; i++) {
        const sh_mb_file *f = &b->files[i];
        for (pass = 0; pass < 2; pass++) {
            const char *t = pass ? f->pname : f->request;
            size_t at;
            if (!t) continue;
            for (at = 0; t[at]; at++) {
                const char *seg, *end;
                if (_strnicmp(t + at, "mods/", 5) != 0 || (at && t[at - 1] != '/')) continue;
                seg = t + at + 5;
                end = strchr(seg, '/');
                if (!end || end == seg) continue;
                if ((size_t)(end - seg) == SH_SALT_LEN && _strnicmp(seg, b->id, SH_SALT_LEN) == 0) continue;
                return mb_cause(cause, "%s is under mods/%.*s/, which is not under this mod folder's name; "
                                "move it under a mods folder named like this folder and press Refresh",
                                f->path ? f->path : t, (int)(end - seg), seg);

            }
        }
    }
    return 1;
}

/* -------------------------------------------------------------- build ---- */

static int mb_tree_hash(const char *folder, char out[SH_MB_HASH_HEX + 1],
                        mb_cache *times);

static int mb_build_in(const char *folder, const char *salt, const sh_mb_resolver *resolver, sh_mb_bundle *out,
                       int from_unit,const mpj *aliases);

/* One build, inside the stock reader's scope for it (sh_mb_stock_ops.scope). */
static int mb_build(const char *folder, const char *salt, const sh_mb_resolver *resolver, sh_mb_bundle *out, int from_unit,const mpj *aliases)
{
    const sh_mb_stock_ops *ops = mb_stock();
    int ok;
    if (ops && ops->scope) ops->scope(ops->context, 1);
    ok = mb_build_in(folder, salt, resolver, out, from_unit,aliases);
    if (ops && ops->scope) ops->scope(ops->context, 0);
    return ok;
}

static int mb_build_in(const char *folder, const char *salt, const sh_mb_resolver *resolver, sh_mb_bundle *out,
                       int from_unit,const mpj *aliases)
{
    wchar_t *root, *desc_mod, *desc_pkg;
    DWORD attr;
    int has_mod, has_pkg;
    unsigned char *text = NULL;
    char *effective = NULL;
    size_t len = 0, effective_len = 0;
    long long prev_built = 0;
    mpj *rootj = NULL;
    mb_walk w = {0};

    if (!out) return 0;
    memset(out, 0, sizeof *out);
    root = folder ? sh_mb_wpath(folder) : NULL;
    if (!root) { mb_error(out, "no mod folder given"); return 0; }
    attr = GetFileAttributesW(root);
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        mb_error(out, "%s is not a folder", folder);
        free(root);
        return 0;
    }
    if (attr & FILE_ATTRIBUTE_REPARSE_POINT) {
        mb_error(out, "the mod folder is a symbolic link or junction");
        free(root);
        return 0;
    }
    /* A mod folder's build keeps what it learns of each file for the next one (the file cache); a composition is
     * built once from files whose hashes its units name. */
    out->from_unit = from_unit != 0;
    if (!from_unit) out->file_cache = calloc(1, sizeof(mb_cache));
    /* The rebuild rule's key, recorded in the block (failed or not). */
    if (!mb_tree_hash(folder, out->tree, (mb_cache *)out->file_cache)) out->tree[0] = 0;
    desc_mod = mb_wjoin(root, L"mod.json");
    desc_pkg = mb_wjoin(root, L"package.json");
    has_mod = desc_mod && GetFileAttributesW(desc_mod) != INVALID_FILE_ATTRIBUTES;
    has_pkg = desc_pkg && GetFileAttributesW(desc_pkg) != INVALID_FILE_ATTRIBUTES;
    if (!has_mod && has_pkg) {
        mb_error(out, SH_MB_EARLIER);
    } else if (!has_mod) {
        mb_error(out, "the mod folder has no mod.json");
    } else {
        char *cause = NULL;
        text = mb_read_wfile(desc_mod, MB_ANY_SIZE, &len);
        if (!text) mb_error(out, "cannot read mod.json (missing or unreadable)");
        else if ((effective = mb_editor_source(from_unit ? NULL : root, (const char *)text, len, &effective_len, &cause)) == NULL && cause)
            mb_error(out, "%s", cause);
        else if (!(rootj = mb_json_parse(effective ? effective : (const char *)text, effective ? effective_len : len, &cause)))
            mb_error(out, "mod.json: %s", cause ? cause : "out of memory");
        else if (!from_unit && !effective && mpj_get(rootj, "editor"))
            mb_error(out, "move mod.json editor definitions into editor/*.json");
        else {
            const mpj *block = mpj_get(rootj, SH_MB_BLOCK_KEY), *fmt = NULL, *bs = NULL, *pt;
            if (block && block->type == MPJ_OBJ) {
                fmt = mpj_get(block, "format");
                bs = mpj_get(block, "salt");
            }
            if (block && !mb_source_format(block)) {
                mb_error(out, sh_mb_format_refusal(fmt ? fmt->text : NULL, fmt && fmt->type == MPJ_NUM));
            } else if (bs && (bs->type != MPJ_STR || !sh_salt_valid(bs->text, bs->len))) {
                mb_error(out, "The part of mod.json that Snapmap+ writes (\"" SH_MB_BLOCK_KEY "\") is damaged, so this mod cannot be told apart; put back mod.json from a backup, or make the mod again with New mod");
            } else if (bs && salt && (strlen(salt) != bs->len || memcmp(salt, bs->text, bs->len) != 0)) {
                mb_error(out, "This folder's mod.json belongs to another mod; put back this folder's own mod.json from a backup, or make the mod again with New mod");
            } else if (!bs && !(salt && sh_salt_valid(salt, strlen(salt)))) {
                mb_error(out, "This mod folder has not been scanned yet; press Refresh in the Mods tab");
            } else {
                const char *id = bs ? bs->text : salt;
                size_t en = 0;
                char *engine;
                memcpy(out->id, id, SH_SALT_LEN);
                out->id[SH_SALT_LEN] = 0;
                if (!mb_cvar_ownership(block, &out->campaign_cvars))
                    mb_error(out, "mod.json has invalid campaign CVar ownership");
                /* The author's part read as the engine names it (modauthor.h): the mod's names under its salt and
                 * its strings keys <salt>_<key>. The file itself keeps the author's text. */
                const char *author = effective ? effective : (const char *)text;
                size_t author_len = effective ? effective_len : len;
                if (!sh_ma_string_keys(author, author_len, sh_strkey_author, &out->own_keys, &out->own_key_count))
                    mb_error(out, "out of memory");
                engine = sh_ma_json(out->id, author, author_len, sh_strkey_author, &en);
                if (engine) {
                    /* The author's text parsed; the engine's does not only when two strings keys are one string
                     * ("#str_<name>" beside "<name>", "#swf_x" beside "swf_x"). */
                    char *why = NULL;
                    mpj *again = mb_json_parse(engine, en, &why);
                    if (again) {
                        mpj_free(rootj);
                        rootj = again;
                        block = mpj_get(rootj, SH_MB_BLOCK_KEY);
                    } else if (why) {
                        char *twice = sh_ma_string_twice(author, author_len, sh_strkey_author);
                        if (twice)
                            mb_error(out, "the strings give %s twice (a key may be written with or "
                                     "without its #str_ or #, not both); keep one", twice);
                        else mb_error(out, "mod.json: %s", why);
                        free(twice);
                    } else mb_error(out, "out of memory");
                    free(why);
                    free(engine);
                } else if (en == (size_t)-1) mb_error(out, "out of memory");
                int rooted = mb_descriptor_root(out, rootj, block, 1) && block;
                if (rooted && !from_unit && mb_cache_previous(root, out->id, &prev_built, out->prev_hash)) {
                    /* the folder's last manifest, as the file cache recorded it: not read again */
                } else if (rooted) {
                    mpj *previous = mb_read_manifest(root, out->id);
                    pt = mpj_get(previous, "built");
                    if (pt && pt->type == MPJ_NUM && mpj_is_plain_int(pt->text, pt->len) && pt->text[0] != '-')
                        prev_built = _strtoi64(pt->text, NULL, 10);
                    pt = mpj_get(previous, "build");
                    if (mb_is_hex64(pt)) memcpy(out->prev_hash, pt->text, SH_MB_HASH_HEX + 1);
                    if (!mb_units_of_read(out, previous)) mb_error(out, "the stored unit list is invalid");
                    mpj_free(previous);
                }
            }
        }
        free(cause);
    }
    mpj_free(rootj);
    free(desc_mod);
    free(desc_pkg);
    out->built = prev_built;
    out->rules = SH_MB_RULES;
    if (out->errors) goto finish;

    w.b = out;
    w.root = root;
    {
        const wchar_t *leaf = wcsrchr(root, L'\\');
        w.folder = sh_mb_utf8(leaf ? leaf + 1 : root);
    }
    w.stock = mb_stock() != NULL && mb_stock()->match != NULL;
    w.r = resolver;
    w.outside = 0;
    w.editor_native = 0;
    w.authored = !from_unit;
    mb_walk_top(&w);
    if (!out->errors) mb_hud_compile(&w);
    mpj_free(w.font_files);
    w.font_files = NULL;
    if (!from_unit && effective && !out->errors) {
        wchar_t *native = mb_file_wpath(root, "editor/native");
        DWORD attr = native ? GetFileAttributesW(native) : INVALID_FILE_ATTRIBUTES;
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) && !(attr & FILE_ATTRIBUTE_REPARSE_POINT)) {
            w.editor_native = 1;
            mb_walk_dir(&w, native, "native");
            w.editor_native = 0;
        }
        free(native);
    }
    /* A release can have normalized strings and editor metadata, but its
     * tiles are already compiled. Templates belong to the author folder. */
    if (!from_unit && !out->errors && effective) mb_editor_build(&w, effective, effective_len);
    mb_enemies enemies = { 0 };
    if (!out->errors) mb_entity_sources(&w, &enemies);
    free((void *)w.folder);
    if (!out->errors) {
        /* Identity: the folder's files live under mods/<its salt>/. */
        char *cause = NULL;
        sh_mb_bundle names;
        memset(&names, 0, sizeof names);
        memcpy(names.id, out->id, sizeof names.id);
        names.files = out->files;
        names.file_count = out->file_count;
        if (!sh_mb_salt_paths_check(&names, &cause)) mb_error(out, "%s", cause ? cause : "out of memory");
        free(cause);
    }
    if (!out->errors && out->extra && g_mb_extra_check) {
        /* The content blocks the game reads later ("scenes", "hud"),
         * checked now so a mistake is the build's cause. */
        char *cause = NULL;
        if (!g_mb_extra_check(out->id, out->extra, strlen(out->extra), &cause))
            mb_error(out, "%s", cause ? cause : "out of memory");
        free(cause);
    }
    if (!out->errors && out->file_cache) mb_cache_load((mb_cache *)out->file_cache, out, root);
    if (!out->errors && aliases && !sh_module_restore(out,aliases))
        mb_error(out,"Check the installed version of the source map and its module files.");
    if (!out->errors) mb_check_files(out, root, resolver, from_unit);
    if (!out->errors) mb_enemy_links(out, &enemies);
    if (!out->errors) mb_enemy_edits(out, &enemies);
    mb_enemies_free(&enemies);
    if (!out->errors) mb_skin_check(out);
    if (!out->errors) mb_hud_check(out);

    if (!out->errors) {
        int needed = mb_uses_campaign(out);
        if ((needed || out->campaign_cvars) && !mb_plan_campaign_cvars(out, (const char *)text, len, needed, effective))
            mb_error(out, "cannot prepare campaign console settings");
    }
    if (!out->errors && out->updated_source) {
        const char *completed = out->updated_source;
        size_t size = strlen(completed), en = 0;
        char *engine = sh_ma_json(out->id, completed, size, sh_strkey_author, &en);
        if (!engine && en == (size_t)-1) mb_error(out, "out of memory");
        else if (mb_read_completed_requirements(out, engine ? engine : completed, engine ? en : size))
            mb_note(out, "Applied campaign console settings to this build.");
        free(engine);
    }
    mb_finish(out);
    out->validated = out->errors == 0;
    if (out->validated && effective && !out->updated_source) {
        out->unit_source = effective;
        effective = NULL;
    }
    if (out->validated && out->built <= 0) out->built = mb_now();
finish:
    free(effective);
    free(text);
    free(root);
    return out->errors == 0;
}

int sh_mb_build(const char *folder, const char *salt, const sh_mb_resolver *resolver, sh_mb_bundle *out)
{
    return mb_build(folder, salt, resolver, out, 0,NULL);
}

int sh_mb_build_module_composition(const char *folder,const char *salt,const sh_mb_resolver *resolver,
                                   sh_mb_bundle *out,const mpj *aliases)
{
    return mb_build(folder,salt,resolver,out,1,aliases);
}

int sh_mb_build_composition(const char *folder, const char *salt, const sh_mb_resolver *resolver, sh_mb_bundle *out)
{
    return mb_build(folder, salt, resolver, out, 1,NULL);
}

/* ---------------------------------------------------------- tree hash ---- */

typedef struct mb_tent { char *rel; wchar_t *full; unsigned long long size, mtime; } mb_tent;
typedef struct mb_tlist { mb_tent *e; size_t n, cap; int failed; volatile LONG next; } mb_tlist;

/* The file's own size and write time, not the folder listing's copy of them: the listing keeps stale ones while
 * another program still holds a file it wrote (an editor that keeps it open), so a Refresh would see no change.
 * A large folder is asked by a few threads at once; each entry is asked once. */
#define MB_TREE_THREADS 6
#define MB_TREE_BATCH   64
static DWORD WINAPI mb_tree_stat_run(LPVOID arg)
{
    mb_tlist *l = (mb_tlist *)arg;
    for (;;) {
        size_t i = (size_t)(InterlockedExchangeAdd(&l->next, MB_TREE_BATCH)), end;
        if (i >= l->n) break;
        end = i + MB_TREE_BATCH < l->n ? i + MB_TREE_BATCH : l->n;
        for (; i < end; i++) {
            WIN32_FILE_ATTRIBUTE_DATA a;
            if (l->e[i].full && GetFileAttributesExW(l->e[i].full, GetFileExInfoStandard, &a)) {
                l->e[i].size = ((unsigned long long)a.nFileSizeHigh << 32) | a.nFileSizeLow;
                l->e[i].mtime = ((unsigned long long)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;
            }
            free(l->e[i].full);
            l->e[i].full = NULL;
        }
    }
    return 0;
}

static void mb_tree_stat(mb_tlist *l)
{
    HANDLE threads[MB_TREE_THREADS];
    int started = 0, t;
    l->next = 0;
    if (l->n >= 4 * MB_TREE_BATCH && l->n < 0x40000000u)
        for (t = 0; t < MB_TREE_THREADS - 1; t++) {
            threads[started] = CreateThread(NULL, 0, mb_tree_stat_run, l, 0, NULL);
            if (threads[started]) started++;
        }
    mb_tree_stat_run(l);
    if (started) WaitForMultipleObjects((DWORD)started, threads, TRUE, INFINITE);
    for (t = 0; t < started; t++) CloseHandle(threads[t]);
}

/* Every file below `top` at any depth (the entries are sorted afterwards, so
 * the order of the walk does not matter); pending folders on the heap. */
static void mb_tree_walk(mb_tlist *l, const wchar_t *top, const char *top_rel)
{
    mb_walk_dir_item *stack = NULL, cur;
    size_t n = 0, cap = 0;
    cur.dir = _wcsdup(top);
    cur.rel = mb_strdup(top_rel);
    if (!cur.dir || !cur.rel) { free(cur.dir); free(cur.rel); l->failed = 1; return; }
    for (;;) {
        WIN32_FIND_DATAW fd;
        wchar_t *pattern = mb_wjoin(cur.dir, L"*");
        HANDLE h = pattern ? FindFirstFileExW(pattern, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, 0)
                           : INVALID_HANDLE_VALUE;
        if (!pattern) l->failed = 1;
        free(pattern);
        while (h != INVALID_HANDLE_VALUE) {
            if (wcscmp(fd.cFileName, L".") != 0 && wcscmp(fd.cFileName, L"..") != 0) {
                char *name = sh_mb_utf8(fd.cFileName);
                char *child = name ? sh_textf("%s/%s", cur.rel, name) : NULL;
                free(name);
                if (!child) l->failed = 1;
                else if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                         !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                    mb_walk_dir_item sub;
                    sub.dir = mb_wjoin(cur.dir, fd.cFileName);
                    sub.rel = child;
                    if (n == cap) {
                        size_t grow = cap ? cap * 2 : 16;
                        mb_walk_dir_item *g = (mb_walk_dir_item *)realloc(stack, sizeof *stack * grow);
                        if (g) { stack = g; cap = grow; }
                    }
                    if (!sub.dir || n == cap) { free(sub.dir); free(child); l->failed = 1; }
                    else stack[n++] = sub;
                } else {
                    if (l->n == l->cap) {
                        size_t grow = l->cap ? l->cap * 2 : 256;
                        mb_tent *grown = (mb_tent *)realloc(l->e, sizeof *grown * grow);
                        if (grown) { l->e = grown; l->cap = grow; }
                    }
                    if (l->n == l->cap) { free(child); l->failed = 1; }
                    else {
                        /* the listing's size and time stand only where the file itself cannot be asked
                         * (mb_tree_stat) */
                        l->e[l->n].full = mb_wjoin(cur.dir, fd.cFileName);
                        l->e[l->n].rel = child;
                        l->e[l->n].size = ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
                        l->e[l->n].mtime = ((unsigned long long)fd.ftLastWriteTime.dwHighDateTime << 32) |
                                           fd.ftLastWriteTime.dwLowDateTime;
                        l->n++;
                    }
                }
            }
            if (!FindNextFileW(h, &fd)) { FindClose(h); h = INVALID_HANDLE_VALUE; }
        }
        free(cur.dir);
        free(cur.rel);
        if (!n) break;
        cur = stack[--n];
    }
    free(stack);
}

static int mb_tent_cmp(const void *a, const void *b)
{
    return strcmp(((const mb_tent *)a)->rel, ((const mb_tent *)b)->rel);
}

/* `times` (optional) takes the listing: each file's path in lower case with its size and write time, sorted, for
 * the file cache's lookups. */
static int mb_tree_hash(const char *folder, char out[SH_MB_HASH_HEX + 1],
                        mb_cache *times)
{
    wchar_t *root = folder ? sh_mb_wpath(folder) : NULL, *p, *assets;
    unsigned char *text = NULL;
    char *own = NULL;
    size_t own_len = 0, i;
    mb_tlist l;
    sh_sha256 s;
    int ok = 0;
    out[0] = 0;
    if (!root) return 0;
    memset(&l, 0, sizeof l);
    size_t len = 0;
    p = mb_wjoin(root, L"mod.json");
    if (p) text = mb_read_wfile(p, MB_ANY_SIZE, &len);
    free(p);
    if (text) own = sh_mb_author_bytes((const char *)text, len, &own_len, NULL);
    if (!own) goto done;
    sh_sha256_init(&s);
    sh_sha256_update(&s, "snapmap-plus tree 1\n", 20);
    sh_sha256_update(&s, own, own_len);
    sh_sha256_update(&s, "\n", 1);
    /* every folder of the mod (modauthor.h), and any other folder but a dot folder, whose files the build reads or
     * names in its cause */
    assets = mb_wjoin(root, L"*");
    if (assets) {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileExW(assets, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, 0);
        free(assets);
        while (h != INVALID_HANDLE_VALUE) {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && fd.cFileName[0] != L'.') {
                wchar_t *sub = mb_wjoin(root, fd.cFileName);
                char *rel = sh_mb_utf8(fd.cFileName);
                if (rel) mb_lower(rel);
                if (sub && rel) mb_tree_walk(&l, sub, rel);
                else l.failed = 1;
                free(sub);
                free(rel);
            }
            if (!FindNextFileW(h, &fd)) { FindClose(h); h = INVALID_HANDLE_VALUE; }
        }
    } else l.failed = 1;
    if (l.failed) goto done;
    mb_tree_stat(&l);
    if (l.n > 1) qsort(l.e, l.n, sizeof *l.e, mb_tent_cmp);
    for (i = 0; i < l.n; i++) {
        char meta[64];
        int n = _snprintf_s(meta, sizeof meta, _TRUNCATE, " %llu %llu\n", l.e[i].size, l.e[i].mtime);
        sh_sha256_update(&s, l.e[i].rel, strlen(l.e[i].rel));
        if (n > 0) sh_sha256_update(&s, meta, (size_t)n);
    }
    sh_sha256_hex(&s, out, SH_MB_HASH_HEX);
    ok = 1;
    if (times && !times->times && l.n && (times->times = (mb_time *)calloc(l.n, sizeof *times->times)) != NULL) {
        for (i = 0; i < l.n; i++) {
            mb_lower(l.e[i].rel);
            times->times[i].path = l.e[i].rel;
            times->times[i].size = l.e[i].size;
            times->times[i].mtime = l.e[i].mtime;
            l.e[i].rel = NULL;
        }
        times->ntimes = l.n;
        qsort(times->times, times->ntimes, sizeof *times->times, mb_time_cmp);
    }
done:
    for (i = 0; i < l.n; i++) { free(l.e[i].rel); free(l.e[i].full); }
    free(l.e);
    free(own);
    free(text);
    free(root);
    return ok;
}

int sh_mb_tree_hash(const char *folder, char out[SH_MB_HASH_HEX + 1])
{
    return mb_tree_hash(folder, out, NULL);
}

/* ---------------------------------------------------- product record ---- */

/* The mods folder's named lock (store_lock.h), shared by every process that writes the folder or its record.
 * One mutex per folder serves both the store lock (modlibrary_lock) and the record lock below; it is recursive
 * within a thread, so a store step that writes the record holds it once more. Handles are opened once per
 * folder and kept. */
static SRWLOCK g_lock_open = SRWLOCK_INIT;
static struct { wchar_t name[64]; HANDLE h; } g_lock_handles[32];
static unsigned g_lock_next;
static volatile LONG g_lock_waiting;   /* threads of this process waiting for it now */
static volatile LONG g_lock_waits;     /* waits so far */

void *sh_mb_store_mutex(const char *mods_root)
{
    wchar_t *w = mods_root && mods_root[0] ? sh_mb_wpath(mods_root) : NULL, name[64];
    HANDLE h = NULL;
    unsigned i;
    int named = w && sh_store_lock_name(w, name, 64);
    free(w);
    if (!named) return NULL;
    AcquireSRWLockExclusive(&g_lock_open);
    for (i = 0; i < 32 && !h; i++) if (g_lock_handles[i].h && !wcscmp(g_lock_handles[i].name, name)) h = g_lock_handles[i].h;
    if (!h && (h = CreateMutexW(NULL, FALSE, name)) != NULL) {
        /* Only a test walks more than 32 folders; an older handle stays open,
         * since a thread may still hold it. */
        i = g_lock_next++ % 32;
        wcscpy_s(g_lock_handles[i].name, 64, name);
        g_lock_handles[i].h = h;
    }
    ReleaseSRWLockExclusive(&g_lock_open);
    return h;
}

void sh_mb_store_wait(void *h)
{
    DWORD w = WaitForSingleObject(h, 0);
    if (w == WAIT_TIMEOUT) {
        /* The waiting count is raised before the wait count, so a holder that
         * sees a new wait always finds the waiter (modlibrary.c's yield). */
        InterlockedIncrement(&g_lock_waiting);
        InterlockedIncrement(&g_lock_waits);
        backend_log("MODS: store: waiting for another store operation to finish (an install, a download or a build)");
        w = WaitForSingleObject(h, INFINITE);
        InterlockedDecrement(&g_lock_waiting);
    }
    if (w == WAIT_ABANDONED)
        backend_log("MODS: store: another Snapmap+ process ended while it was changing the mods folder; continuing");
}

long sh_mb_store_waiting(void) { return InterlockedCompareExchange(&g_lock_waiting, 0, 0); }
unsigned sh_mb_store_waits(void) { return (unsigned)InterlockedCompareExchange(&g_lock_waits, 0, 0); }

static __declspec(thread) HANDLE t_rec_held;
static __declspec(thread) LONG   t_rec_depth;

void sh_mb_record_lock(const char *mods_root)
{
    HANDLE h;
    if (t_rec_depth > 0) { t_rec_depth++; return; }
    h = sh_mb_store_mutex(mods_root);
    if (h) sh_mb_store_wait(h);
    else backend_log("MODS: record: the mods folder's lock could not be opened; the record is read and written unguarded");
    t_rec_held = h;
    t_rec_depth = 1;
}

void sh_mb_record_unlock(void)
{
    if (t_rec_depth <= 0) return;
    if (--t_rec_depth == 0 && t_rec_held) {
        HANDLE h = t_rec_held;
        t_rec_held = NULL;
        ReleaseMutex(h);
    }
}

static wchar_t *mb_record_path(const char *mods_root)
{
    char *path;
    wchar_t *w;
    if (!mods_root || !mods_root[0]) return NULL;
    if (!(path = sh_textf("%s\\" SH_MB_RECORD_FILE, mods_root))) return NULL;
    w = sh_mb_wpath(path);
    free(path);
    return w;
}

/* The record's root object: *state 1 read, 0 absent, -1 the file cannot be read (`why` says why), -2 it is
 * not a JSON object. Another program holding the file without read sharing (a backup tool, an editor, a
 * scanner) is waited for, up to a second. */
/* `why` holds a short phrase of its own (no name): MB_REC_WHY bytes. */
#define MB_REC_WHY 96
static mpj *mb_record_read(const wchar_t *path, int *state, char why[MB_REC_WHY])
{
    unsigned char *text = NULL;
    size_t len = 0;
    mpj *root;
    DWORD err = 0;
    int attempt;
    *state = 0;
    if (!path || GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) return NULL;
    for (attempt = 0; attempt < 20; attempt++) {
        SetLastError(ERROR_SUCCESS);
        text = mb_read_wfile(path, MB_ANY_SIZE, &len);
        if (text) break;
        err = GetLastError();
        if (err != ERROR_SHARING_VIOLATION && err != ERROR_LOCK_VIOLATION) break;
        Sleep(50);
    }
    if (!text) {
        *state = -1;
        if (err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION)
            _snprintf_s(why, MB_REC_WHY, _TRUNCATE, "another program has it open");
        else _snprintf_s(why, MB_REC_WHY, _TRUNCATE, "Windows error %lu", err);
        return NULL;
    }
    root = mb_json_parse((const char *)text, len, NULL);
    free(text);
    if (!root || root->type != MPJ_OBJ) { mpj_free(root); *state = -2; return NULL; }
    *state = 1;
    return root;
}

static void mb_rec_log(const char *fmt, ...)
{
    char *line;
    va_list ap;
    va_start(ap, fmt);
    line = sh_vtextf(fmt, ap);
    va_end(ap);
    backend_log(line ? line : "MODS: record: a line could not be written (out of memory)");
    free(line);
}

/* The sentence a caller shows the player about the last record read or write
 * this thread could not make: the file and the next step. */
static __declspec(thread) char *g_rec_why;

static void mb_rec_why(const char *name, const char *why)
{
    char *text = sh_text("Snapmap+'s record of your mods could not be saved; close any program that holds files in "
                         "your mods folder, then try again.");
    mb_rec_log("MODS: record: %s could not be used (%s)", name ? name : SH_MB_RECORD_FILE,
               why && why[0] ? why : "it could not be read");
    if (!text) return;
    free(g_rec_why);
    g_rec_why = text;
}

void sh_mb_record_why_clear(void) { free(g_rec_why); g_rec_why = NULL; }

const char *sh_mb_record_why(void) { return g_rec_why; }

/* The record's path for a log line: UTF-8, without the \\?\ prefix (malloc'd). */
static char *mb_record_name(const wchar_t *path)
{
    char *u = sh_mb_utf8(path && !wcsncmp(path, L"\\\\?\\", 4) ? path + 4 : path);
    return u ? u : mb_strdup(SH_MB_RECORD_FILE);
}

/* Sections whose last read failed (root and section): a section read as
 * absent after a failure and written back would drop what it holds, so it
 * is not written until a read of it succeeds again. Under the record lock. */
#define MB_REC_FAILED_MAX 16
static unsigned long long g_rec_failed[MB_REC_FAILED_MAX];
static unsigned g_rec_failed_next;

static unsigned long long mb_rec_key(const char *mods_root, const char *section)
{
    unsigned long long h = 1469598103934665603ull;
    const char *p;
    for (p = mods_root; *p; p++) { h ^= (unsigned char)tolower((unsigned char)*p); h *= 1099511628211ull; }
    h ^= '|'; h *= 1099511628211ull;
    for (p = section; *p; p++) { h ^= (unsigned char)*p; h *= 1099511628211ull; }
    return h ? h : 1;
}

static int mb_rec_failed_at(unsigned long long key)
{
    int i;
    for (i = 0; i < MB_REC_FAILED_MAX; i++) if (g_rec_failed[i] == key) return i;
    return -1;
}

int sh_mb_record_get(const char *mods_root, const char *section, char **json_out)
{
    wchar_t *path = mb_record_path(mods_root);
    mpj *root;
    const mpj *v;
    mb_buf o = {0};
    int state, r = 0, at;
    char why[MB_REC_WHY] = "";
    unsigned long long key;
    if (json_out) *json_out = NULL;
    if (!path || !section) { free(path); return -1; }
    key = mb_rec_key(mods_root, section);
    sh_mb_record_lock(mods_root);
    root = mb_record_read(path, &state, why);
    at = mb_rec_failed_at(key);
    if (state == -1) {
        char *name = mb_record_name(path);
        if (at < 0) g_rec_failed[g_rec_failed_next++ % MB_REC_FAILED_MAX] = key;
        mb_rec_log("MODS: record: cannot read %s (%s); its \"%s\" section is not written until it reads again",
                   name ? name : SH_MB_RECORD_FILE, why, section);
        mb_rec_why(name ? name : SH_MB_RECORD_FILE, why);
        free(name);
    } else if (at >= 0) g_rec_failed[at] = 0;
    sh_mb_record_unlock();
    free(path);
    if (state < 0) return -1;
    v = root ? mpj_get(root, section) : NULL;
    if (v && mb_json_canon(v, &o, NULL) && !o.oom) {
        r = 1;
        if (json_out) { *json_out = o.p; o.p = NULL; }
    }
    free(o.p);
    mpj_free(root);
    return r;
}

int sh_mb_record_put(const char *mods_root, const char *section, const char *json)
{
    wchar_t *path = mb_record_path(mods_root), *dir;
    mpj *root, *value = NULL;
    mb_buf o = {0};
    char *pretty = NULL;
    int i, state, placed = 0, ok = 0;
    char why[MB_REC_WHY] = "", *name;
    if (!path || !section || !section[0] || !strcmp(section, "format")) { free(path); return 0; }
    if (json && !(value = mb_json_parse(json, strlen(json), NULL))) { free(path); return 0; }
    if (!(name = mb_record_name(path))) { mpj_free(value); free(path); return 0; }
    sh_mb_record_lock(mods_root);
    if (mb_rec_failed_at(mb_rec_key(mods_root, section)) >= 0) {
        /* The caller's text was built from a failed read: writing it would
         * replace what the section holds with less. */
        mb_rec_log("MODS: record: the \"%s\" section of %s was not written: its last read failed, and the write would "
                   "drop what it holds; it is written once it reads again", section, name);
        if (!g_rec_why) mb_rec_why(name, "it could not be read a moment ago");
        sh_mb_record_unlock();
        mpj_free(value);
        free(path);
        free(name);
        return 0;
    }
    root = mb_record_read(path, &state, why);
    if (state == -1) {
        mb_rec_log("MODS: record: the \"%s\" section of %s was not written: the record cannot be read (%s)", section, name,
                   why);
        mb_rec_why(name, why);
        sh_mb_record_unlock();
        mpj_free(value);
        free(path);
        free(name);
        return 0;
    }
    if (state < 0) {
        /* Never silently lost: the unreadable record is kept beside it. */
        size_t pn = wcslen(path) + 40;
        wchar_t *aside = (wchar_t *)malloc(sizeof(wchar_t) * pn);
        char *aname = NULL;
        DWORD err = ERROR_NOT_ENOUGH_MEMORY;
        int moved = 0;
        if (aside) {
            _snwprintf_s(aside, pn, _TRUNCATE, L"%s.unreadable-%lld", path, mb_now());
            aname = mb_record_name(aside);
            moved = MoveFileExW(path, aside, MOVEFILE_REPLACE_EXISTING) != 0;
            if (!moved) err = GetLastError();
        }
        if (moved) {
            mb_rec_log("MODS: record: %s is not valid JSON; it was kept as %s and a new record started (the published "
                       "maps' links and claims it held are in that file)", name, aname ? aname : "a file beside it");
        } else {
            mb_rec_log("MODS: record: the \"%s\" section of %s was not written: the record is not valid JSON and could not "
                       "be moved aside (Windows error %lu)", section, name, err);
            mb_rec_why(name, "it is not valid JSON and could not be moved aside");
        }
        free(aname);
        free(aside);
        if (!moved) {
            sh_mb_record_unlock();
            mpj_free(value);
            free(path);
            free(name);
            return 0;
        }
    }
    mb_puts(&o, "{\"format\":1");
    for (i = 0; root && i < root->n; i++) {
        const mpj *v = root->items[i];
        if (root->klens[i] == 6 && memcmp(root->keys[i], "format", 6) == 0) continue;
        if (root->klens[i] == strlen(section) && memcmp(root->keys[i], section, root->klens[i]) == 0) {
            placed = 1;
            if (!value) continue;
            v = value;
        }
        mb_put(&o, ",", 1);
        mb_put_jstr(&o, root->keys[i], root->klens[i]);
        mb_put(&o, ":", 1);
        if (!mb_json_canon(v, &o, NULL)) o.oom = 1;
    }
    if (!placed && value) {
        mb_put(&o, ",", 1);
        mb_put_jcstr(&o, section);
        mb_put(&o, ":", 1);
        if (!mb_json_canon(value, &o, NULL)) o.oom = 1;
    }
    mb_put(&o, "}", 1);
    if (!o.oom) pretty = mb_pretty(o.p, o.n);
    if (pretty) {
        /* The store folder may not exist yet (a claim before any install). */
        dir = (wchar_t *)malloc(sizeof(wchar_t) * (wcslen(path) + 1));
        if (dir) {
            wchar_t *slash;
            wcscpy_s(dir, wcslen(path) + 1, path);
            slash = wcsrchr(dir, L'\\');
            if (slash) { *slash = 0; CreateDirectoryW(dir, NULL); }
            free(dir);
        }
        ok = mb_write_wfile(path, pretty, strlen(pretty));
        if (!ok) {
            DWORD err = GetLastError();
            _snprintf_s(why, sizeof why, _TRUNCATE, err == ERROR_SHARING_VIOLATION || err == ERROR_ACCESS_DENIED
                        ? "another program has it open" : "Windows error %lu", err);
            mb_rec_log("MODS: record: the \"%s\" section of %s was not written (%s)", section, name, why);
            mb_rec_why(name, why);
        }
    }
    sh_mb_record_unlock();
    free(pretty);
    free(o.p);
    mpj_free(root);
    mpj_free(value);
    free(path);
    free(name);
    return ok;
}

static int mb_section_in_list(const char *key, size_t klen, const char *const *sections, size_t count)
{
    size_t j;
    if (klen == 6 && memcmp(key, "format", 6) == 0) return 0;
    for (j = 0; j < count; j++) {
        const char *s = sections[j];
        if (s && s[0] && strlen(s) == klen && memcmp(key, s, klen) == 0) return 1;
    }
    return 0;
}

int sh_mb_record_prune(const char *mods_root, const char *const *sections, size_t count)
{
    wchar_t *path;
    mpj *root;
    mb_buf o = {0};
    char *pretty = NULL, *name = NULL, why[MB_REC_WHY] = "";
    int i, state, ok = 0;
    unsigned dropped = 0;
    if (!mods_root || !mods_root[0]) return 0;
    if (!sections || !count) return 1;
    if (!(path = mb_record_path(mods_root))) return 0;
    sh_mb_record_lock(mods_root);
    root = mb_record_read(path, &state, why);
    if (state == 0) {
        sh_mb_record_unlock();
        free(path);
        return 1;
    }
    if (state < 0) {
        sh_mb_record_unlock();
        mpj_free(root);
        free(path);
        return 0;
    }
    for (i = 0; root && i < root->n; i++)
        if (mb_section_in_list(root->keys[i], root->klens[i], sections, count)) dropped++;
    if (!dropped) {
        sh_mb_record_unlock();
        mpj_free(root);
        free(path);
        return 1;
    }
    name = mb_record_name(path);
    mb_puts(&o, "{\"format\":1");
    for (i = 0; root && i < root->n; i++) {
        if (root->klens[i] == 6 && memcmp(root->keys[i], "format", 6) == 0) continue;
        if (mb_section_in_list(root->keys[i], root->klens[i], sections, count)) continue;
        mb_put(&o, ",", 1);
        mb_put_jstr(&o, root->keys[i], root->klens[i]);
        mb_put(&o, ":", 1);
        if (!mb_json_canon(root->items[i], &o, NULL)) o.oom = 1;
    }
    mb_put(&o, "}", 1);
    if (!o.oom) pretty = mb_pretty(o.p, o.n);
    if (pretty) {
        ok = mb_write_wfile(path, pretty, strlen(pretty));
        if (ok) mb_rec_log("MODS: record: %s: %u retired section(s) removed", name ? name : SH_MB_RECORD_FILE, dropped);
        else {
            DWORD err = GetLastError();
            _snprintf_s(why, sizeof why, _TRUNCATE, err == ERROR_SHARING_VIOLATION || err == ERROR_ACCESS_DENIED
                        ? "another program has it open" : "Windows error %lu", err);
            mb_rec_log("MODS: record: %s: retired sections could not be removed (%s)", name ? name : SH_MB_RECORD_FILE, why);
        }
    }
    sh_mb_record_unlock();
    free(pretty);
    free(o.p);
    free(name);
    mpj_free(root);
    free(path);
    return ok;
}

