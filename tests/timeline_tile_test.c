/* The Timeline palette tile: its baked decl text, the prototype record text
 * and the rebind decision. No game needed. */
#include <stdio.h>
#include <string.h>

#include "overrides_baked.h"
#include "timeline_tile.h"
#include "image_sites.h"

static int g_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

#define BAKED_COUNT (sizeof g_ov_baked_decls / sizeof g_ov_baked_decls[0])

static const ov_baked_decl_t *baked(const char *name)
{
    size_t i;
    for (i = 0; i < BAKED_COUNT; ++i)
        if (!strcmp(g_ov_baked_decls[i].name, name)) return &g_ov_baked_decls[i];
    return NULL;
}

/* Copy a baked decl into a terminated buffer. */
static const char *text_of(const ov_baked_decl_t *d, char *buf, size_t cap)
{
    if (!d || d->len + 1 > cap) return "";
    memcpy(buf, d->text, d->len);
    buf[d->len] = 0;
    return buf;
}

/* The text from `from` to the end of the edit block (the last "\t}"). */
static size_t tail_len(const char *from)
{
    const char *end = strstr(from, "\n\t}\n}");
    return end ? (size_t)(end - from) : 0;
}

static void test_table(void)
{
    size_t i;
    for (i = 0; i < BAKED_COUNT; ++i) {
        size_t j;
        CHECK(strstr(g_ov_baked_decls[i].name, "placeholder_target") == NULL);
        CHECK(strncmp(g_ov_baked_decls[i].name, "generated/decls/entitydef/", 26) != 0);
        for (j = 0; j < g_ov_baked_decls[i].len; ++j) CHECK(g_ov_baked_decls[i].text[j] != '\r');
    }
    CHECK(BAKED_COUNT == 4);
    CHECK(baked("generated/decls/snapeditorentitydef/custom/timeline.decl") != NULL);
    CHECK(baked("generated/decls/snapeditorentitydef/unknown/unknown.decl") != NULL);
    CHECK(baked("generated/decls/snapeditorentitydef/func/lift.decl") != NULL);
    CHECK(baked("generated/decls/snapeditorentitydef/volume/blocking.decl") != NULL);
    CHECK(!strcmp(SH_TL_TILE_PATH, "snapeditorentitydef/" SH_TL_TILE_SEDEF ".decl"));
}

static void test_tile(void)
{
    static char tl_buf[8192], un_buf[8192];
    const char *tl = text_of(baked("generated/decls/snapeditorentitydef/custom/timeline.decl"), tl_buf, sizeof tl_buf);
    const char *un = text_of(baked("generated/decls/snapeditorentitydef/unknown/unknown.decl"), un_buf, sizeof un_buf);
    const char *tl_ps = strstr(tl, "\t\tpropertySheets = {");
    const char *un_ps = strstr(un, "\t\tpropertySheets = {");
    const char *flags = strstr(tl, "\t\tflags = {\n");
    CHECK(strstr(tl, "\t\tentityDef = \"snapmaps/unknown\";\n") != NULL);
    CHECK(strstr(tl, "displayNameTag = \"#str_sh_timeline\";") != NULL);
    CHECK(strstr(tl, "displayDescriptionTag = \"#str_sh_timeline_desc\";") != NULL);
    CHECK(strstr(tl, "metaCategoryNameTag = \"#str_snapentity_metacategory_toybox\";") != NULL);
    CHECK(strstr(tl, "categoryNameTag = \"#str_sh_category_1\";") != NULL);
    CHECK(strstr(tl, "placementFlags = \"SNAP_ENTITY_PLACE_AIR\";") != NULL);
    CHECK(strstr(tl, "alwaysDrawBounds = true;") != NULL);
    CHECK(strstr(tl, "alwaysDrawLabel = true;") != NULL);
    CHECK(strstr(tl, "checkRenderModelForBounds = true;") != NULL);
    CHECK(strstr(tl, "moduleAutomation = \"SNAP_MODULE_AUTO_EDIT\";") != NULL);
    CHECK(strstr(tl, "class") == NULL);           /* a sedef carries no class */
    CHECK(strstr(tl, "placeholder") == NULL);
    /* Flag bits 0..23 must match the Unknown row's: the same four set, nothing else. */
    CHECK(flags != NULL);
    if (flags) {
        static const char want[] = "\t\tflags = {\n\t\t\teditable = true;\n\t\t\tisMoveable = true;\n"
                                   "\t\t\tisDeletable = true;\n\t\t\tshowPlacementArrow = true;\n\t\t}\n";
        CHECK(!strncmp(flags, want, sizeof want - 1));
    }
    /* Same propertySheets and inputs as the Unknown tile, so the reference-slot
     * counts and wiring lists agree; no outputs on either. */
    CHECK(tl_ps != NULL && un_ps != NULL);
    if (tl_ps && un_ps) {
        size_t n = tail_len(un_ps);
        CHECK(n > 0 && n == tail_len(tl_ps));
        CHECK(!strncmp(tl_ps, un_ps, n));
        CHECK(strstr(tl_ps, "inspector = \"display_name_inspector\";") != NULL);
        CHECK(strstr(tl_ps, "inputs = {") != NULL);
    }
    CHECK(strstr(tl, "outputs") == NULL && strstr(un, "outputs") == NULL);
    /* The Unknown tile draws its label; its placement line is load-bearing. */
    CHECK(strstr(un, "alwaysDrawLabel = true;") != NULL);
    CHECK(strstr(un, "alwaysDrawLabel = false;") == NULL);
    CHECK(strstr(un, "placementFlags = \"SNAP_ENTITY_PLACE_AIR_UNALIGNED\";") != NULL);
    CHECK(strstr(un, "entityDef = \"snapmaps/unknown\";") != NULL);
}

static void test_record_json(void)
{
    const char *j = sh_tl_record_json;
    int depth = 0, min_depth = 0;
    size_t i;
    CHECK(strstr(j, "\"className\":\"idTarget_Timeline\"") != NULL);
    CHECK(strstr(j, "\"inherit\":\"snapmaps/unknown\"") != NULL);
    CHECK(strstr(j, "\"state\":{\"edit\":{}}") != NULL);
    CHECK(strstr(j, "\"~type\":\"idDeclEntityDef\"") != NULL);
    CHECK(strstr(j, "\"~type\":\"idSnapEntity\"}") != NULL);
    for (i = 0; j[i]; ++i) {
        if (j[i] == '{') ++depth;
        else if (j[i] == '}' && --depth < min_depth) min_depth = depth;
    }
    CHECK(depth == 0 && min_depth == 0);
    CHECK(j[0] == '{' && j[strlen(j) - 1] == '}');
}

static void test_rebind_decision(void)
{
    int tile, unknown, other;
    const void *t = &tile, *u = &unknown, *o = &other;
    /* A timeline on the Unknown row moves to the tile, and stays there. */
    CHECK(sh_tl_wanted_sedef("snapmaps/unknown", "idTarget_Timeline", u, t, u) == t);
    CHECK(sh_tl_wanted_sedef("snapmaps/unknown", "idTarget_Timeline", t, t, u) == t);
    /* Anything else on snapmaps/unknown belongs on the Unknown row. */
    CHECK(sh_tl_wanted_sedef("snapmaps/unknown", "idEntity", t, t, u) == u);
    CHECK(sh_tl_wanted_sedef("snapmaps/unknown", "idEncounterManager", t, t, u) == u);
    CHECK(sh_tl_wanted_sedef("snapmaps/unknown", "", u, t, u) == u);
    CHECK(sh_tl_wanted_sedef("snapmaps/unknown", NULL, t, t, u) == u);
    /* Other inherits, other rows and missing rows are left alone. */
    CHECK(sh_tl_wanted_sedef("snapmaps/editor_only/placeholder_target", "idTarget_Timeline", u, t, u) == NULL);
    CHECK(sh_tl_wanted_sedef("snapmaps/unknownx", "idTarget_Timeline", u, t, u) == NULL);
    CHECK(sh_tl_wanted_sedef(NULL, "idTarget_Timeline", u, t, u) == NULL);
    CHECK(sh_tl_wanted_sedef("snapmaps/unknown", "idTarget_Timeline", o, t, u) == NULL);
    CHECK(sh_tl_wanted_sedef("snapmaps/unknown", "idTarget_Timeline", u, NULL, u) == NULL);
    CHECK(sh_tl_wanted_sedef("snapmaps/unknown", "idEntity", t, t, NULL) == NULL);
    /* AddObject (3), MoveEntity (4), MoveLink (7) and AddFilter (9) defer the pass. */
    CHECK(sh_tl_substate_blocks_rebind(3) && sh_tl_substate_blocks_rebind(4) &&
          sh_tl_substate_blocks_rebind(7) && sh_tl_substate_blocks_rebind(9));
    CHECK(!sh_tl_substate_blocks_rebind(0) && !sh_tl_substate_blocks_rebind(1) &&
          !sh_tl_substate_blocks_rebind(2) && !sh_tl_substate_blocks_rebind(5) &&
          !sh_tl_substate_blocks_rebind(6) && !sh_tl_substate_blocks_rebind(8));
}

static void test_palette_built_before_install(void)
{
    static unsigned char editor[0x20660 + 0x60];
    unsigned char *palette = editor + 0x20660;
    int entries, type;
    CHECK(!sh_tl_populated_palette(NULL, &type) && !sh_tl_populated_palette(editor, &type));
    *(void **)palette = &type;
    *(int *)(palette + 0x18) = 1480;
    CHECK(!sh_tl_populated_palette(editor, &type));
    *(void **)(palette + 0x10) = &entries;
    CHECK(sh_tl_populated_palette(editor, &type) == palette);
    CHECK(!sh_tl_populated_palette(editor, &entries));
    *(int *)(palette + 0x18) = 0;
    CHECK(!sh_tl_populated_palette(editor, &type));
}

/* A stock entity bound to a mod's row on the same entityDef goes to the stock row; an editor tweak (a stock
 * row's own name) and the stock row itself stay; nothing moves without a stock row. */
static void test_stock_row_first(void)
{
    int stock, mod;
    const void *s = &stock, *m = &mod;
    CHECK(sh_tl_stock_row_first("mods/abcdefgh/demons/ed1brk_enc", m, s) == s);
    CHECK(sh_tl_stock_row_first("demons/hellknight_enc", s, s) == NULL);
    CHECK(sh_tl_stock_row_first("demons/hellknight_enc", m, s) == NULL);   /* an editor tweak shadows the stock name */
    CHECK(sh_tl_stock_row_first("mods/abcdefgh/demons/ed1brk_enc", m, NULL) == NULL);
    CHECK(sh_tl_stock_row_first(NULL, m, s) == NULL);
}

static void test_actor_picker(void)
{
#define DIGEST "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
    CHECK(!sh_tl_picker_offers(1, "custom/direct_actors/" DIGEST));
    CHECK(!sh_tl_picker_offers(0, "custom/direct_actors/" DIGEST));
    CHECK(sh_tl_picker_offers(1, "unknown/unknown"));
    CHECK(sh_tl_picker_offers(1, "mods/example1/demons/encounter"));
    CHECK(!sh_tl_picker_offers(0, "mods/example1/demons/encounter"));
    CHECK(sh_tl_picker_offers(1, "mods/example1/custom/direct_actors/" DIGEST));
    CHECK(sh_tl_picker_offers(1, "custom/direct_actors/" DIGEST "/other"));
    CHECK(sh_tl_picker_offers(1, "custom/direct_actors/fe"));
#undef DIGEST
}

static unsigned char *partition_test(unsigned char *first, unsigned char *end, const sh_tl_predicate *predicate)
{
    unsigned char copy[6 * SH_TL_PALETTE_STRIDE];
    size_t n = 0, kept = 0;
    for (int keep = 1; keep >= 0; keep--) {
        for (unsigned char *r = first; r < end; r += SH_TL_PALETTE_STRIDE) {
            if ((predicate->matches(r) == *predicate->keep) != keep) continue;
            memcpy(copy + n, r, SH_TL_PALETTE_STRIDE);
            n += SH_TL_PALETTE_STRIDE;
            if (keep) kept = n;
        }
    }
    memcpy(first, copy, n);
    return first + kept;
}

static void test_equal_category_captions(void)
{
    unsigned char rows[6][SH_TL_PALETTE_STRIDE] = {0}, sedefs[6][0xa0] = {0};
    const uint32_t tags[] = { 9, 7, 9, 8, 7, 1 };
    unsigned char *first = rows[0], *end = rows[5];
    for (int i = 0; i < 6; i++) {
        *(uint32_t *)(sedefs[i] + 0x94) = tags[i];
        *(unsigned char **)rows[i] = sedefs[i];
        rows[i][32] = (unsigned char)i;
    }
    /* Five visible rows have one translated caption, the sixth is outside the picker's range. */
    CHECK(sh_tl_category_end(first, end, partition_test) == rows[2]);
    CHECK(rows[0][32] == 1 && rows[1][32] == 4);
    CHECK(sh_tl_category_end(rows[2], end, partition_test) == rows[3] && rows[2][32] == 3);
    CHECK(sh_tl_category_end(rows[3], end, NULL) == end && rows[3][32] == 0 && rows[4][32] == 2);
    CHECK(rows[5][32] == 5 && sh_tl_category_end(end, end, NULL) == end);
}

static void test_custom_category_first(void)
{
    unsigned char rows[6][SH_TL_PALETTE_STRIDE] = {0}, sedefs[6][0xa0] = {0};
    for (int i = 0; i < 6; i++) {
        *(uint32_t *)(sedefs[i] + 0x94) = i == 2 || i == 4 ? 0x6c261296u : (unsigned)i;
        *(unsigned char **)rows[i] = sedefs[i];
        rows[i][32] = (unsigned char)i;
    }
    CHECK(sh_tl_first_custom(rows[0], rows[5], partition_test) == rows[2]);
    CHECK(rows[0][32] == 2 && rows[1][32] == 4 && rows[2][32] == 0 && rows[3][32] == 1 && rows[4][32] == 3);
    CHECK(sh_tl_first_custom(rows[0], rows[5], NULL) == rows[2]);
    CHECK(sh_tl_first_custom(rows[2], rows[5], NULL) == rows[2] && rows[5][32] == 5);
}

/* The native move exchanges owned prototype records. The old record is
 * released by the temporary's destructor, including after a failed preflight. */
static unsigned char sedef[3][0x480];
static int actor[4], made, assigned, released, refuse, wrong_class;
static const void *base_actor;
static int test_parent(const void *target, const void **parent)
{
    *parent = target == actor ? base_actor : NULL;
    return 1;
}

static int admit_row(const void *decl, const char *name, const char *inherit)
{
    return decl != NULL && name && inherit && !refuse;
}

static void *make_row(void *entry, const void *decl)
{
    unsigned char *dst = entry, *record = calloc(1, 0x168);
    *(const void **)dst = decl;
    *(unsigned char **)(dst + 0x150) = record;
    *(const char **)(record + 0x58) = decl == sedef[2] ? "other" : "shared";
    *(const char **)(record + 0x60) = wrong_class && decl == sedef[1] ? "changed" : "class";
    if (decl == sedef[2]) {
        *(const char **)(dst + 0x1b0) = sedef[2][0x274] ? "mods/demo/new.lwo" : "mods/demo/Box-A.lwo";
        *(const char **)(dst + 0x238) = "mods/demo/clip.ase";
        *(void **)(dst + 0x328) = actor + 3;
    }
    dst[0x2c4] = ((const unsigned char *)decl)[0x274];
    made++;
    return dst;
}

static void *assign_row(void *dst, void *src)
{
    unsigned char *a = dst, *b = src;
    void *old_record = *(void **)(a + 0x150);
    CHECK(*(void **)a == *(void **)b);
    *(void **)(a + 0x150) = *(void **)(b + 0x150);
    *(void **)(b + 0x150) = old_record;
    a[0x2c4] = b[0x2c4];
    *(const char **)(a + 0x1b0) = *(const char **)(b + 0x1b0);
    assigned++;
    return dst;
}

static void destroy_row(void *entry)
{
    free(*(void **)((unsigned char *)entry + 0x150));
    released++;
}

static void test_palette_rows(void)
{
    sh_tl_row_ops ops = {make_row, assign_row, destroy_row, NULL, NULL};
    unsigned char palette[0x60] = {0}, entries[3][SH_TL_PALETTE_STRIDE] = {0};
    const char *names[] = {"first", "second", "third"};
    *(int *)(palette + 8) = 2;
    *(void **)(palette + 0x10) = entries;
    *(int *)(palette + 0x18) = 3;
    base_actor = actor + 1;
    for (int i = 0; i < 3; i++) {
        *(const char **)(sedef[i] + 8) = names[i];
        *(void **)(sedef[i] + 0x1c8) = i == 2 ? actor + 2 : actor;
        make_row(entries[i], sedef[i]);
    }
    sh_tl_rows *map = sh_tl_rows_capture(palette, test_parent);
    CHECK(map != NULL);
    CHECK(sh_tl_rows_mark(map, palette, actor + 3, 0) == 0);
    CHECK(sh_tl_rows_mark(map, palette, actor + 3, 1) < 0);
    CHECK(sh_tl_rows_mark(map, palette, sedef[1], 1) == 1);
    CHECK(sh_tl_rows_mark(map, palette, actor, 0) == 1);
    CHECK(sh_tl_rows_mark(map, palette, actor + 1, 0) == 1);
    /* The editor can reorder equal keys between capture and repair. */
    *(void **)entries[0] = sedef[1];
    *(void **)entries[1] = sedef[0];
    sedef[0][0x274] = 17;
    sedef[1][0x274] = 29;
    wrong_class = 1;
    CHECK(!sh_tl_rows_apply(map, palette, &ops, admit_row));
    CHECK(made == 5 && released == 2 && !assigned);
    wrong_class = 0;
    CHECK(sh_tl_rows_apply(map, palette, &ops, admit_row) == 2);
    CHECK(entries[0][0x2c4] == 29 && entries[1][0x2c4] == 17 && !entries[2][0x2c4]);
    CHECK(assigned == 2 && released == 4 && *(int *)(palette + 8) == 2);
    CHECK(sh_tl_rows_mark(map, palette, actor + 1, 0) == 1);
    base_actor = actor + 3;
    CHECK(!sh_tl_rows_apply(map, palette, &ops, admit_row));
    base_actor = actor + 1;
    sedef[1][0x94]++;
    CHECK(!sh_tl_rows_apply(map, palette, &ops, admit_row));
    sedef[1][0x94]--;
    sedef[1][0x3cc] = 2;
    CHECK(!sh_tl_rows_apply(map, palette, &ops, admit_row));
    sedef[1][0x3cc] = 0;
    *(void **)(sedef[0] + 0x1c8) = actor + 2;
    CHECK(!sh_tl_rows_apply(map, palette, &ops, admit_row));
    *(void **)(sedef[0] + 0x1c8) = actor;
    refuse = 1;
    CHECK(!sh_tl_rows_apply(map, palette, &ops, admit_row));
    refuse = 0;
    CHECK(assigned == 2 && made == 7);
    CHECK(sh_tl_rows_apply(map, palette, &ops, admit_row) == 2);
    CHECK(sh_tl_rows_mark(map, palette, sedef[1], 1) == 1);
    CHECK(sh_tl_rows_apply(map, palette, &ops, admit_row) == 1);
    CHECK(!sh_tl_rows_mark_model(map, palette, NULL, "mods/demo/unrelated.lwo", NULL));
    CHECK(sh_tl_rows_mark_model(map, palette, NULL, "other", "cooked/model/mods/demo/box_a.bmodel") == 1);
    CHECK(sh_tl_rows_mark_model(map, palette, actor + 3, "different", NULL) == 1);
    CHECK(sh_tl_rows_mark_model(map, palette, NULL, "mods\\demo\\CLIP.ase", NULL) == 1);
    sedef[2][0x274] = 32;
    CHECK(sh_tl_rows_apply(map, palette, &ops, admit_row) == 1 && entries[2][0x2c4] == 32);
    CHECK(!sh_tl_rows_mark_model(map, palette, NULL, "mods/demo/box-a.lwo", NULL));
    CHECK(sh_tl_rows_mark_model(map, palette, NULL, "mods/demo/new.lwo", NULL) == 1);
    *(int *)(palette + 0x18) = 2;
    CHECK(sh_tl_rows_mark(map, palette, actor, 0) < 0);
    sh_tl_rows_free(map);
    for (int i = 0; i < 3; i++) destroy_row(entries[i]);
    CHECK(made == released && assigned == 6);
}

static int inserted, sorted, grouped;
static unsigned char admit_decl(void *d) { return d != NULL; }
static void *insert_row(void *list, int index, void *row)
{
    int *count = (int *)((unsigned char *)list + 8);
    CHECK(index == *count);
    unsigned char *dest = *(unsigned char **)list + index * SH_TL_PALETTE_STRIDE;
    memcpy(dest, row, SH_TL_PALETTE_STRIDE);
    *(void **)((unsigned char *)row + 0x150) = NULL; /* transferred */
    (*count)++;
    ++inserted;
    return dest;
}
static void sort_rows(void *p)
{
    unsigned char *palette = p;
    CHECK(*(int *)(palette + 8) == 0 && *(int *)(palette + 0x18) == 3);
    CHECK(*(unsigned char **)(palette + 0x28) == *(unsigned char **)(palette + 0x10) + 3 * SH_TL_PALETTE_STRIDE);
    CHECK(inserted == 2);
    ++sorted;
}
static void group_rows(void *palette, unsigned char a, unsigned char b, void *context)
{
    CHECK(palette && !a && !b && context && sorted == 1);
    ++grouped;
}
static void test_palette_extension(void)
{
    unsigned char palette[0x60] = {0}, entries[3][SH_TL_PALETTE_STRIDE] = {0};
    sh_tl_row_ops ops = {make_row, assign_row, destroy_row, insert_row, group_rows};
    void *roster[] = {sedef[1], sedef[0], sedef[2]};
    *(void **)(palette + 0x10) = entries;
    *(int *)(palette + 0x18) = 1;
    *(int *)(palette + 8) = 7;
    *(const char **)(sedef[1] + 8) = "mods/demo/a";
    *(const char **)(sedef[2] + 8) = "mods/demo/b";
    make_row(entries[0], sedef[0]);
    void *first = *(void **)(entries[0] + 0x150);
    sh_tl_rows *rows = sh_tl_rows_capture(palette, test_parent);
    CHECK(rows != NULL);
#define EXTEND() sh_tl_rows_extend(rows, palette, &ops, roster, 3, admit_decl, admit_row, sort_rows)
    CHECK(!EXTEND()); /* new row shares an existing target */
    *(void **)(sedef[1] + 0x1c8) = actor + 3;
    roster[1] = sedef[2];
    CHECK(!EXTEND()); /* missing old row, duplicate input */
    roster[1] = sedef[0];
    sedef[0][0x94]++;
    CHECK(!EXTEND()); /* existing category changed */
    sedef[0][0x94]--;
    refuse = 1;
    CHECK(!EXTEND()); /* failed retention check after construction */
    refuse = 0;
    CHECK(!inserted && !sorted && !grouped && *(int *)(palette + 8) == 7);
    CHECK(sh_tl_rows_mark(rows, palette, sedef[0], 1) == 1 && !EXTEND());
    sh_tl_rows_free(rows);
    rows = sh_tl_rows_capture(palette, test_parent);
    CHECK(EXTEND() == 2);
    CHECK(inserted == 2 && sorted == 1 && grouped == 1);
    CHECK(*(void **)(entries[0] + 0x150) == first);
    CHECK(*(void **)entries[1] == sedef[1] && *(void **)entries[2] == sedef[2]);
    CHECK(!EXTEND()); /* stale count */
#undef EXTEND
    sh_tl_rows_free(rows);
    for (int i = 0; i < 3; i++) destroy_row(entries[i]);
    CHECK(made + inserted == released);
}

static int synthetic_main(void)
{
    test_table();
    test_tile();
    test_record_json();
    test_rebind_decision();
    test_palette_built_before_install();
    test_stock_row_first();
    test_actor_picker();
    test_equal_category_captions();
    test_custom_category_first();
    test_palette_rows();
    test_palette_extension();
    if (g_fail) { printf("timeline_tile_test: FAILED\n"); return 1; }
    printf("timeline_tile_test: all passed\n");
    return 0;
}

/* The sort-guard's byte check (timeline_tile.c sh_timeline_tile_sort_target, the function the install calls) on each
 * build 13954591 executable named on the command line: SnapPaletteSortCall + 37 is an E8 to a sort that starts with
 * the wrapper's prologue. */
static void check_image(const char *path)
{
    const sh_build_identity *identity;
    uint8_t *base = image_open(path, &identity);
    sig_result *results;
    size_t n, cap = sig_db_count();
    uintptr_t lo, hi;
    if (!base) return;
    lo = (uintptr_t)base;
    hi = lo + ((IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew))->OptionalHeader.SizeOfImage;
    results = (sig_result *)calloc(cap, sizeof *results);
    if (!results) { g_image_fail = 1; free(base); return; }
    n = sig_resolve_all(base, results, cap);
    const uint8_t *build = image_site(base, results, n, "SnapPaletteBuild", identity->vulkan);
    IMG_CHECK(image_site(base, results, n, "SnapPaletteStablePartition", identity->vulkan) != NULL);
    IMG_CHECK(image_site(base, results, n, "SnapPaletteCategoryBound", identity->vulkan) != NULL);
    const unsigned char *admit = sh_timeline_tile_admit_target(build);
    IMG_CHECK(admit && (uintptr_t)admit > lo && (uintptr_t)admit < hi);
    IMG_CHECK(admit && (uintptr_t)admit - lo == (identity->vulkan ? 0x1159300u : 0x11584f0u));
    sh_tl_row_ops rows;
    IMG_CHECK(sh_tl_row_targets(build, &rows));
    IMG_CHECK((uintptr_t)rows.construct - lo == (identity->vulkan ? 0x119bd20u : 0x119af50u));
    IMG_CHECK((uintptr_t)rows.assign - lo == (identity->vulkan ? 0x119e370u : 0x119d5a0u));
    IMG_CHECK((uintptr_t)rows.destroy - lo == (identity->vulkan ? 0x360330u : 0x35fd00u));
    IMG_CHECK((uintptr_t)rows.insert - lo == (identity->vulkan ? 0x11a61d0u : 0x11a53f0u));
    IMG_CHECK((uintptr_t)rows.headings - lo == (identity->vulkan ? 0x11a6020u : 0x11a5240u));
    const uint8_t *site = image_site(base, results, n, "SnapPaletteSortCall", identity->vulkan);
    if (site) {
        const unsigned char *target = sh_timeline_tile_sort_target(site + SH_TIMELINE_SORT_CALL_OFF);
        printf("  SnapPaletteSortCall +%d E8 and the sort's prologue: %s\n", SH_TIMELINE_SORT_CALL_OFF,
               target ? "holds" : "FAIL");
        IMG_CHECK(target != NULL);
        IMG_CHECK((uintptr_t)target > lo && (uintptr_t)target < hi);
    }
    free(results);
    (void)sh_host_test_bind_image(NULL, NULL);
    free(base);
}

IMAGE_TEST_MAIN("timeline_tile_test", check_image, synthetic_main)
