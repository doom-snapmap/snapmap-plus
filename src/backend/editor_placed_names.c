#include "editor_placed_names.h"
#include "safe_read.h"
#include "editor_undo.h"
#include <stdlib.h>
#include <string.h>

const char *sh_editor_module_name(const uint8_t *records, int index)
{
    void *module = NULL, *name = NULL;
    if (!sh_read_ptr(records + (size_t)index * MOD_STRIDE, &module) || !module ||
        !sh_read_ptr((const uint8_t *)module + MOD_NAME_OFF, &name)) return NULL;
    return (const char *)name;
}

const char *sh_editor_module_decl_name(const uint8_t *records, int index)
{
    void *wrapper = NULL, *decl = NULL, *name = NULL;
    if (!records || index < 0 || !sh_read_ptr(records + (size_t)index * MOD_STRIDE, &wrapper) ||
        !wrapper || !sh_read_ptr(wrapper, &decl) || !decl ||
        !sh_read_ptr((const uint8_t *)decl + 8, &name)) return NULL;
    return (const char *)name;
}

/* Native strings are borrowed. Keep one scratch buffer for the entire walk and emit only complete values. */
typedef struct placed_text {
    char *p;
    size_t cap;
} placed_text;

static int placed_copy(placed_text *text, const char *source)
{
    size_t n;
    __try { n = strlen(source) + 1; } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    if (n > text->cap) {
        char *p = (char *)realloc(text->p, n);
        if (!p) return 0;
        text->p = p;
        text->cap = n;
    }
    __try { memcpy(text->p, source, n); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    return 1;
}

/* 1 when `ent` is an editor entity that EditorMapToJson keeps (non-null idDeclSnapEditorEntity at +0x8 whose
 * moduleAutomation at +0x3c8 is not SNAP_MODULE_AUTO_VIEW; VK 0x141200ff0 / GL 0x1412003c0), 0 when empty or
 * module-baked view decoration, -1 when unreadable. */
static int placed_serialized_ent(const void *ent)
{
    void *sedef = NULL;
    int32_t automation = 0;
    if (!sh_read_ptr((const uint8_t *)ent + ENT_VALID_OFF, &sedef)) return -1;
    if (!sedef) return 0;
    if (!sh_read_i32((const uint8_t *)sedef + SEDEF_AUTO_OFF, &automation)) return -1;
    return automation != SNAP_MODULE_AUTO_VIEW;
}

/* 1 when `map` keeps entity `id` in an active partition (or leaves the partition table unset), 0 when unassigned
 * (-1), -1 when the present partition entry cannot be read. */
static int placed_partitioned_id(const void *inst, uint32_t inst_count, uint32_t id)
{
    int32_t bucket = 0;
    if (!inst || !inst_count) return 1;
    if (id >= inst_count) return 0;
    if (!sh_read_i32((const uint8_t *)inst + (size_t)id * sizeof bucket, &bucket)) return -1;
    return bucket >= 0;
}

/* One entity's names: its inherit, then every string value of its declaration text. 1 read, 0 when it has no
 * definition, -1 unreadable. */
static int placed_entity(const void *ent, placed_text *text, sh_modscope_name_fn emit, void *context)
{
    void *def = NULL, *inherit = NULL, *blob = NULL;
    char *p;
    if (!sh_read_ptr((const uint8_t *)ent + ENT_DEFSUB_OFF, &def)) return -1;
    if (!def) return 0;
    if (!sh_read_ptr((const uint8_t *)def + DEFSUB_INHERIT_OFF, &inherit)) return -1;
    if (inherit) {
        if (!placed_copy(text, (const char *)inherit)) return -1;
        emit(context, text->p);
    }
    if (!sh_read_ptr((const uint8_t *)def + DECL_BLOB_B_OFF, &blob)) return -1;
    if (!blob) return 1;
    if (!placed_copy(text, (const char *)blob)) return -1;
    for (p = text->p; (p = strchr(p, '"')) != NULL;) {
        char *q = ++p;
        while (*q && *q != '"') q += (q[0] == '\\' && q[1]) ? 2 : 1;
        if (!*q) break;
        *q = '\0';
        if (*p) emit(context, p);
        p = q + 1;
    }
    return 1;
}

/* The present modules of one map's table. 0 when a record cannot be read. */
static int placed_modules(const uint8_t *map, placed_text *text, sh_modscope_name_fn emit, void *context)
{
    void *modules = NULL;
    int mod_count = 0, i;
    if (!sh_read_i32(map + LM_INSTANCES_CNT_OFF, &mod_count) || mod_count < 0 || mod_count > 8192 ||
        (mod_count && (!sh_read_ptr(map + LM_MODTABLE_OFF, &modules) || !modules))) return 0;
    for (i = 0; i < mod_count; i++) {
        const uint8_t *record = (const uint8_t *)modules + (size_t)i * MOD_STRIDE;
        const char *name;
        uint8_t present;
        if (!sh_read_u8(record + 0x30, &present)) return 0;
        if (!present) continue;
        name = sh_editor_module_decl_name((const uint8_t *)modules, i);
        if (!name || !placed_copy(text, name)) return 0;
        emit(context, text->p);
    }
    return 1;
}

int sh_editor_history_names(const uint8_t *editor, sh_modscope_name_fn emit, void *context)
{
    const uint8_t *committed = (const uint8_t *)sh_editor_committed_map(editor);
    void *list = NULL, *data = NULL, *held = NULL, *prev = NULL;
    uint32_t entries = 0, held_count = 0, prev_count = 0, i, id;
    int read = 0;
    placed_text text = {0};
    if (!committed || !emit || !sh_read_ptr(editor + SH_EDITOR_UNDO_LIST_OFF, &list) || !list ||
        !sh_read_ptr(list, &data) || !data ||
        !sh_read_u32((const uint8_t *)list + SH_EDITOR_UNDO_COUNT_OFF, &entries) || entries > (1u << 20) ||
        !sh_read_ptr(committed + ARR_ENT_ARRAY_OFF, &held) ||
        !sh_read_u32(committed + ARR_ENT_COUNT_OFF, &held_count) || held_count > ENT_COUNT_CAP ||
        (held_count && !held)) return -1;
    for (i = 0; i < entries; i++) {
        void *snapshot = NULL, *array = NULL, *inst = NULL;
        uint32_t count = 0, inst_count = 0;
        if (!sh_read_ptr((const uint8_t *)data + (size_t)i * sizeof snapshot, &snapshot)) goto failed;
        if (!snapshot || snapshot == (const void *)committed) continue;
        if (!sh_read_ptr((const uint8_t *)snapshot + ARR_ENT_ARRAY_OFF, &array) ||
            !sh_read_u32((const uint8_t *)snapshot + ARR_ENT_COUNT_OFF, &count) || count > ENT_COUNT_CAP ||
            (count && !array) ||
            !sh_read_ptr((const uint8_t *)snapshot + LM_ENTINST_ARR_OFF, &inst) ||
            !sh_read_u32((const uint8_t *)snapshot + LM_ENTINST_CNT_OFF, &inst_count) ||
            inst_count > ENT_COUNT_CAP || (inst_count && !inst)) goto failed;
        if (!placed_modules((const uint8_t *)snapshot, &text, emit, context)) goto failed;
        for (id = ENT_SERIALIZED_FIRST; id < count; id++) {
            void *ent = NULL, *same = NULL;
            int p, s, r;
            if (!sh_read_ptr((const uint8_t *)array + (size_t)id * sizeof ent, &ent)) goto failed;
            if (!ent) continue;
            p = placed_partitioned_id(inst, inst_count, id);
            if (p < 0) goto failed;
            if (!p) continue;
            /* Snapshots share an entity until an edit copies it: one the committed map or the snapshot before
             * holds at this id has been read. */
            if (id < held_count && sh_read_ptr((const uint8_t *)held + (size_t)id * sizeof same, &same) && same == ent)
                continue;
            if (id < prev_count && sh_read_ptr((const uint8_t *)prev + (size_t)id * sizeof same, &same) && same == ent)
                continue;
            s = placed_serialized_ent(ent);
            if (s < 0) goto failed;
            if (!s) continue;
            r = placed_entity(ent, &text, emit, context);
            if (r < 0) goto failed;
            read += r;
        }
        prev = array;
        prev_count = count;
    }
    free(text.p);
    return read;

failed:
    free(text.p);
    return -1;
}

int sh_editor_preview_root(const uint8_t *editor, char *out, size_t cap)
{
    const uint8_t *map = sh_editor_committed_map(editor);
    void *live = NULL, *array = NULL, *committed = NULL;
    uint32_t n = 0, saved = 0;
    if (!map || !out || !cap || !sh_read_ptr(editor + ED_LIVE_MAP_OFF, &live) || !live || live == map ||
        !sh_read_ptr((const uint8_t *)live + ARR_ENT_ARRAY_OFF, &array) || !array ||
        !sh_read_u32((const uint8_t *)live + ARR_ENT_COUNT_OFF, &n) || n > ENT_COUNT_CAP ||
        !sh_read_ptr(map + ARR_ENT_ARRAY_OFF, &committed) ||
        !sh_read_u32(map + ARR_ENT_COUNT_OFF, &saved) || saved > ENT_COUNT_CAP || (saved && !committed)) return 0;
    /* The picker can reuse an empty slot. A replacement of an occupied
     * slot belongs to the committed entity, as in sh_editor_placed_names. */
    for (uint32_t id = n; id > ENT_SERIALIZED_FIRST; ) {
        void *ent = NULL, *old = NULL, *def = NULL, *name = NULL;
        --id;
        if (!sh_read_ptr((void **)array + id, &ent) || !ent) continue;
        if (id < saved && (!sh_read_ptr((void **)committed + id, &old) || old == ent ||
                           (old && placed_serialized_ent(old) != 0))) continue;
        if (placed_serialized_ent(ent) != 1 ||
            !sh_read_ptr((const uint8_t *)ent + ENT_DEFSUB_OFF, &def) || !def ||
            !sh_read_ptr((const uint8_t *)def + DEFSUB_INHERIT_OFF, &name) || !name) continue;
        __try {
            if (_strnicmp(name, "mods/", 5)) continue;
            size_t len = strnlen(name, cap);
            if (len == cap) continue;
            memcpy(out, name, len + 1);
            return 1;
        } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    }
    return 0;
}

int sh_editor_placed_names(const uint8_t *editor, sh_modscope_name_fn emit, void *context)
{
    const uint8_t *map = (const uint8_t *)sh_editor_committed_map(editor);
    void *array = NULL, *modules = NULL, *inst = NULL, *live_map = NULL, *live_array = NULL;
    uint32_t count = 0, inst_count = 0, live_count = 0, id;
    int read = 0, mod_count = 0;
    placed_text text = {0};
    if (!map || !emit || !sh_read_ptr(map + ARR_ENT_ARRAY_OFF, &array) ||
        !sh_read_u32(map + ARR_ENT_COUNT_OFF, &count) || count > ENT_COUNT_CAP || (count && !array) ||
        !sh_read_ptr(map + LM_ENTINST_ARR_OFF, &inst) ||
        !sh_read_u32(map + LM_ENTINST_CNT_OFF, &inst_count) || inst_count > ENT_COUNT_CAP || (inst_count && !inst) ||
        !sh_read_i32(map + LM_INSTANCES_CNT_OFF, &mod_count) || mod_count < 0 || mod_count > 8192 ||
        (mod_count && (!sh_read_ptr(map + LM_MODTABLE_OFF, &modules) || !modules))) return -1;
    if (!editor || !sh_read_ptr(editor + ED_LIVE_MAP_OFF, &live_map) || live_map == map ||
        !sh_read_ptr((const uint8_t *)live_map + ARR_ENT_ARRAY_OFF, &live_array) ||
        !sh_read_u32((const uint8_t *)live_map + ARR_ENT_COUNT_OFF, &live_count) ||
        live_count > ENT_COUNT_CAP || (live_count && !live_array)) {
        live_array = NULL;
        live_count = 0;
    }
    if (!placed_modules(map, &text, emit, context)) goto failed;
    for (id = ENT_SERIALIZED_FIRST; id < count; id++) {
        void *ent = NULL;
        int p, s, r;
        if (!sh_read_ptr((const uint8_t *)array + (size_t)id * sizeof ent, &ent)) goto failed;
        if (!ent) continue;
        p = placed_partitioned_id(inst, inst_count, id);
        if (p < 0) goto failed;
        if (!p) continue;
        s = placed_serialized_ent(ent);
        if (s < 0) goto failed;
        if (!s) continue;
        /* Copy-on-write deshare replaces a committed entity's holder in the live map before an undo step is pushed
         * (or when ModuleMode cannot push one). Uncommitted Toybox previews allocate new or empty slots and stay out. */
        if (live_array && id < live_count) {
            void *lent = NULL;
            if (sh_read_ptr((const uint8_t *)live_array + (size_t)id * sizeof lent, &lent) &&
                lent && lent != ent && placed_serialized_ent(lent) > 0)
                ent = lent;
        }
        r = placed_entity(ent, &text, emit, context);
        if (r < 0) goto failed;
        read += r;
    }
    free(text.p);
    return read;

failed:
    free(text.p);
    return -1;
}
