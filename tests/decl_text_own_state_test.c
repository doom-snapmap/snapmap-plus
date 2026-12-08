/* sh_decl_text_own_state: compute a placed entity's own decl delta from its
 * effective prepared text and its inherit's. The Entities tab displays the full
 * effective text (defsub + 0x140), while every save/commit path strips unmodified
 * inherited leaves through sh_decl_text_own_state so inherited defaults are never
 * frozen onto the entity's own delta (defsub + 0x38). */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../src/backend/decl_text.h"

static int own(const char *prepared, const char *inherited, char *out, size_t cap)
{
    size_t n = 0;
    int ok = sh_decl_text_own_state((const unsigned char *)prepared, strlen(prepared),
                                    (const unsigned char *)inherited,
                                    inherited ? strlen(inherited) : 0, out, cap, &n);
    if (ok) assert(n == strlen(out));
    else assert(out[0] == '\0');
    return ok;
}

static void expect(const char *prepared, const char *inherited, const char *want)
{
    char out[4096];
    int ok = own(prepared, inherited, out, sizeof out);
    if (!ok || strcmp(out, want) != 0) {
        printf("FAIL\n--- got (%d)\n%s\n--- want\n%s\n", ok, out, want);
        assert(0);
    }
}

/* A mod prop: its entityDef carries the whole edit block, the map only the position. */
static const char *ROCK_PARENT =
    "edit = {\n"
    "\trenderModelInfo = {\n"
    "\t\tmodel = \"mods/local.rocks/models/mapobjects/hell_terrain/boulder_kit_a.lwo\";\n"
    "\t}\n"
    "\tclipModelInfo = {\n"
    "\t\ttype = \"CLIPMODEL_BOX\";\n"
    "\t\tsize = {\n\t\t\tx = 256;\n\t\t\ty = 128;\n\t\t\tz = 128;\n\t\t}\n"
    "\t}\n"
    "\tisSolid = true;\n"
    "\tdynamicObstacle = true;\n"
    "}";
static const char *ROCK_ENTITY =
    "edit = {\n"
    "\trenderModelInfo = {\n"
    "\t\tmodel = \"mods/local.rocks/models/mapobjects/hell_terrain/boulder_kit_a.lwo\";\n"
    "\t}\n"
    "\tclipModelInfo = {\n"
    "\t\ttype = \"CLIPMODEL_BOX\";\n"
    "\t\tsize = {\n\t\t\tx = 256;\n\t\t\ty = 128;\n\t\t\tz = 128;\n\t\t}\n"
    "\t}\n"
    "\tisSolid = true;\n"
    "\tdynamicObstacle = true;\n"
    "\tspawnPosition = {\n\t\tx = 1100;\n\t\ty = 1500;\n\t\tz = 0.25;\n\t}\n"
    "}";


static void rebase(const char *prepared, const char *previous, const char *next, const char *want)
{
    char out[4096];
    size_t n = 0;
    int ok = sh_decl_text_rebase((const unsigned char *)prepared, strlen(prepared),
                                 (const unsigned char *)previous, previous ? strlen(previous) : 0,
                                 (const unsigned char *)next, next ? strlen(next) : 0, out, sizeof out, &n);
    if (!ok || strcmp(out, want) != 0 || n != strlen(out)) {
        printf("FAIL rebase\n--- got (%d)\n%s\n--- want\n%s\n", ok, out, want);
        assert(0);
    }
}

static int has_state(const char *text)
{
    return sh_decl_text_has_edit_state((const unsigned char *)text, text ? strlen(text) : 0);
}

/* Two demons and the stateless definition a custom entity stands on. */
static const char *IMP =
    "{\n\tclass = \"idAI2\";\n\tedit = {\n"
    "\t\trenderModelInfo = {\n\t\t\tmodel = \"imp.md6\";\n\t\t}\n"
    "\t\tmass = 40;\n\t\tfactionName = \"imp\";\n\t}\n}";
static const char *KNIGHT =
    "{\n\tclass = \"idAI2\";\n\tedit = {\n"
    "\t\trenderModelInfo = {\n\t\t\tmodel = \"knight.md6\";\n\t\t}\n"
    "\t\tmass = 400;\n\t\tfactionName = \"knight\";\n\t}\n}";
static const char *UNKNOWN = "{\n\tclass = \"idEntity\";\n\tedit = {\n\t}\n}";
/* A placed imp as Entity State shows it: every inherited value, one the player changed, and its position. */
static const char *IMP_ENTITY =
    "edit = {\n"
    "\trenderModelInfo = {\n\t\tmodel = \"imp.md6\";\n\t}\n"
    "\tmass = 55;\n\tfactionName = \"imp\";\n"
    "\tspawnPosition = {\n\t\tx = 8;\n\t}\n}";

int main(void)
{
    char small[16];

    /* Only the members the entity sets itself are its own. */
    expect(ROCK_ENTITY, ROCK_PARENT,
           "edit = {\n\tspawnPosition = {\n\t\tx = 1100;\n\t\ty = 1500;\n\t\tz = 0.25;\n\t}\n}");

    /* A map-owned idAI2 keeps its behavior; the Toybox placement inherits its encounter. */
    const char *direct =
        "edit = {\n\taiEditable = {\n\t\tbehaviors = {\n"
        "\t\t\tdecl = \"mods/orbit913/behaviors/ranger/orbit\";\n\t\t}\n\t}\n}";
    expect(direct, "edit = {\n}", direct);
    expect("edit = {\n\tencounterToSpawn = \"mods/orbit913/encounters/ranger\";\n"
           "\tspawnPosition = {\n\t\tz = 0.25;\n\t}\n}",
           "edit = {\n\tencounterToSpawn = \"mods/orbit913/encounters/ranger\";\n}",
           "edit = {\n\tspawnPosition = {\n\t\tz = 0.25;\n\t}\n}");

    /* A changed leaf keeps its block path, and only that leaf of it. */
    expect("edit = {\n\tclipModelInfo = {\n\t\ttype = \"CLIPMODEL_BOX\";\n\t\tsize = {\n\t\t\tx = 64;\n\t\t\ty = 128;\n\t\t}\n\t}\n\tisSolid = false;\n}",
           ROCK_PARENT,
           "edit = {\n\tclipModelInfo = {\n\t\tsize = {\n\t\t\tx = 64;\n\t\t}\n\t}\n\tisSolid = false;\n}");

    /* Nothing of its own: the first statement is still written, empty. */
    expect(ROCK_PARENT, ROCK_PARENT, "edit = {\n}");

    /* A stock player start: initial comes from the inherit. */
    expect("edit = {\n\tinitial = true;\n\tspawnPosition = {\n\t\tx = -1397.2294921875;\n\t}\n}",
           "edit = {\n\tinitial = true;\n}",
           "edit = {\n\tspawnPosition = {\n\t\tx = -1397.2294921875;\n\t}\n}");

    /* Equality is by spelling; a different value or a key the inherit lacks is kept. */
    expect("edit = {\n\tisSolid = 1;\n\tnewKey = \"a;b{c}\";\n}",
           "edit = {\n\tisSolid = true;\n}",
           "edit = {\n\tisSolid = 1;\n\tnewKey = \"a;b{c}\";\n}");

    /* A leaf over an inherited block, and a block over an inherited leaf, are kept. */
    expect("edit = {\n\tscale = 2;\n\tcolor = {\n\t\tr = 1;\n\t}\n}",
           "edit = {\n\tscale = {\n\t\tx = 2;\n\t}\n\tcolor = 1;\n}",
           "edit = {\n\tscale = 2;\n\tcolor = {\n\t\tr = 1;\n\t}\n}");

    /* Indexed items compare by their own key. */
    expect("edit = {\n\tattachments = {\n\t\tnum = 2;\n\t\titem[0] = {\n\t\t\ttagName = \"a\";\n\t\t}\n\t\titem[1] = {\n\t\t\ttagName = \"b\";\n\t\t}\n\t}\n}",
           "edit = {\n\tattachments = {\n\t\tnum = 1;\n\t\titem[0] = {\n\t\t\ttagName = \"a\";\n\t\t}\n\t}\n}",
           "edit = {\n\tattachments = {\n\t\tnum = 2;\n\t\titem[1] = {\n\t\t\ttagName = \"b\";\n\t\t}\n\t}\n}");

    /* No inherit text: everything is own, reformatted the engine's way. */
    expect("edit = {\n    a = 1 ;\n    b = ( 1, 1, 1, 1 );\n}", NULL,
           "edit = {\n\ta = 1;\n\tb = ( 1, 1, 1, 1 );\n}");

    /* Dialect 1: type-annotated and quoted keys ("idEntity" "" edit, "bool" "" "noFlood", "item[0]"). */
    expect("\"idEntity\" \"\" edit = {\n"
           "\t\"bool\" \"\" \"noFlood\" = true;\n"
           "\t\"bool\" \"\" \"isSolid\" = false;\n"
           "\t\"idList\" \"\" \"renderParms\" = {\n"
           "\t\t\"int\" \"\" \"num\" = 2;\n"
           "\t\t\"item[0]\" = {\n"
           "\t\t\t\"decl\" \"\" \"parm\" = \"virtualmapping\";\n"
           "\t\t}\n"
           "\t\t\"item[1]\" = {\n"
           "\t\t\t\"decl\" \"\" \"parm\" = \"ramp1\";\n"
           "\t\t}\n"
           "\t}\n"
           "}",
           "edit = {\n"
           "\tnoFlood = true;\n"
           "\tisSolid = true;\n"
           "\trenderParms = {\n"
           "\t\tnum = 1;\n"
           "\t\titem[0] = {\n"
           "\t\t\tparm = \"virtualmapping\";\n"
           "\t\t}\n"
           "\t}\n"
           "}",
           "edit = {\n"
           "\tisSolid = false;\n"
           "\trenderParms = {\n"
           "\t\tnum = 2;\n"
           "\t\titem[1] = {\n"
           "\t\t\tparm = \"ramp1\";\n"
           "\t\t}\n"
           "\t}\n"
           "}");

    /* Dialect 2: reset-marked blocks (key = ! { ... }) parse cleanly and emit kept blocks as key = {. */
    expect("edit = ! {\n"
           "\trenderModelInfo = ! {\n"
           "\t\tmodel = \"models/props/custom.lwo\";\n"
           "\t\tcustomMaterial = \"material/snapmap/dynamic_block_textured\";\n"
           "\t}\n"
           "\tclipModelInfo = ! {\n"
           "\t\ttype = \"CLIPMODEL_NONE\";\n"
           "\t}\n"
           "}",
           "edit = {\n"
           "\trenderModelInfo = ! {\n"
           "\t\tcustomMaterial = \"material/snapmap/dynamic_block_textured\";\n"
           "\t}\n"
           "\tclipModelInfo = {\n"
           "\t\ttype = \"CLIPMODEL_NONE\";\n"
           "\t}\n"
           "}",
           "edit = {\n"
           "\trenderModelInfo = {\n"
           "\t\tmodel = \"models/props/custom.lwo\";\n"
           "\t}\n"
           "}");

    /* Dialect 3: inline // and block comments inside scalar values (including ; { } " inside comments). */
    expect("edit = {\n"
           "\thealth = 100 /* inherited ; { } \"comment\" */ ;\n"
           "\tarmor = 50 // custom armor ; } {\n"
           "\t;\n"
           "\tlabel = \"keep // literal /* text */\" /* trailing comment */ ;\n"
           "\tcount = 7 // comment without semicolon before closing brace\n"
           "}",
           "edit = {\n"
           "\thealth = 100;\n"
           "\tarmor = 25;\n"
           "}",
           "edit = {\n"
           "\tarmor = 50;\n"
           "\tlabel = \"keep // literal /* text */\";\n"
           "\tcount = 7;\n"
           "}");

    /* Dialect 4: optional outer { edit = { ... } } anonymous wrapper block at depth 0. */
    expect("{\n"
           "\tedit = {\n"
           "\t\tnoFlood = true;\n"
           "\t\tspawnPosition = {\n"
           "\t\t\tx = 128;\n"
           "\t\t}\n"
           "\t}\n"
           "}",
           "{\n"
           "\tinherit = \"func/blocking\";\n"
           "\tclass = \"idVolume_Blocking\";\n"
           "\tedit = {\n"
           "\t\tnoFlood = true;\n"
           "\t}\n"
           "}",
           "edit = {\n"
           "\tspawnPosition = {\n"
           "\t\tx = 128;\n"
           "\t}\n"
           "}");

    /* Truncated or malformed text, and a full output buffer, are refused. */
    assert(!own("edit = {\n\ta = 1;\n", NULL, small, sizeof small));
    assert(!own("edit = {\n\ta = \"x;\n}", NULL, small, sizeof small));
    assert(!own("edit = {\n\t\"\" = 1;\n}", NULL, small, sizeof small));
    assert(!own("edit = {\n\ta = 1 /* unclosed;\n}", NULL, small, sizeof small));
    assert(!own("{ edit = {\n\ta = 1;\n} } trailing", NULL, small, sizeof small));
    assert(!own(ROCK_ENTITY, NULL, small, sizeof small));
    assert(!own("edit = {\n}", "edit = {", small, sizeof small));

    /* A definition gives its entities state when its edit block holds a value, at any depth. */
    assert(has_state(IMP));
    assert(!has_state(UNKNOWN));
    assert(!has_state("{\n\tclass = \"idEntity\";\n}"));
    assert(has_state("edit = {\n\ta = {\n\t\tb = 1;\n\t}\n}"));
    assert(!has_state("edit = {\n\ta = {\n\t}\n}"));
    assert(!has_state(NULL) && !has_state(""));
    assert(!has_state("edit = {\n\ta = 1;\n"));

    /* Concrete to concrete: the first demon's untouched defaults go, so the second demon's take their place;
     * what the player changed and the position stay. */
    rebase(IMP_ENTITY, IMP, KNIGHT,
           "edit = {\n\tmass = 55;\n\tspawnPosition = {\n\t\tx = 8;\n\t}\n}");
    /* A value the two demons share is still not the entity's own. */
    rebase("edit = {\n\tmass = 40;\n\tspawnPosition = {\n\t\tx = 8;\n\t}\n}", IMP,
           "{\n\tedit = {\n\t\tmass = 40;\n\t}\n}",
           "edit = {\n\tspawnPosition = {\n\t\tx = 8;\n\t}\n}");

    /* Concrete to a stateless definition detaches the entity: every materialized value is kept as its own,
     * which is what makes a custom demon out of a stock one. */
    rebase(IMP_ENTITY, IMP, UNKNOWN, IMP_ENTITY);
    rebase(IMP_ENTITY, IMP, "", IMP_ENTITY);
    rebase(IMP_ENTITY, IMP, NULL, IMP_ENTITY);

    /* Back from the stateless definition to a demon: the custom values that differ from it stay, the ones it
     * already gives are inherited again. */
    rebase(IMP_ENTITY, UNKNOWN, IMP,
           "edit = {\n\tmass = 55;\n\tspawnPosition = {\n\t\tx = 8;\n\t}\n}");
    rebase(IMP_ENTITY, UNKNOWN, KNIGHT, IMP_ENTITY);

    /* No previous definition is an ordinary own-state pass against the next one. */
    rebase(IMP_ENTITY, NULL, IMP,
           "edit = {\n\tmass = 55;\n\tspawnPosition = {\n\t\tx = 8;\n\t}\n}");

    /* Malformed text and a full buffer are refused as in the own-state pass. */
    {
        size_t n = 7;
        const char *cut = "edit = {\n\ta = 1;\n";
        assert(!sh_decl_text_rebase((const unsigned char *)cut, strlen(cut), (const unsigned char *)IMP,
                                    strlen(IMP), (const unsigned char *)KNIGHT, strlen(KNIGHT), small, sizeof small, &n));
        assert(n == 0 && small[0] == '\0');
        assert(!sh_decl_text_rebase((const unsigned char *)IMP_ENTITY, strlen(IMP_ENTITY), (const unsigned char *)IMP,
                                    strlen(IMP), (const unsigned char *)UNKNOWN, strlen(UNKNOWN), small, sizeof small, &n));
        assert(!sh_decl_text_rebase(NULL, 0, NULL, 0, NULL, 0, small, sizeof small, &n));
    }

    printf("decl_text_own_state_test: OK\n");
    return 0;
}
