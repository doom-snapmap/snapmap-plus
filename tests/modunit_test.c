/* modunit_test.c -- the unit (modunit.h): the closure of one root inside one mod build (a placed object, an asset a
 * map names, or the map root: what the mod gives every map that uses it), its identity and proof, registry and
 * enumerated decls, boards, scripts, composition and storing.
 *
 *   modunit_test.exe
 */
#include "heap_out.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "modauthor.h"
#include "modbundle.h"
#include "modunit.h"
#include "modfont.h"
#include "mod_test_util.h"

#define SALT "pk7salt1"

static int failures;
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); failures++; } } while (0)

static char g_last_log[512];
void backend_log(const char *message) { if (message) strcpy_s(g_last_log, sizeof g_last_log, message); }

/* The game holds every name outside mods/; nothing under it. */
static int game_exists(void *ctx, const char *request)
{
    (void)ctx;
    return strstr(request, "mods/") ? 0 : 1;
}

static const sh_mb_resolver g_game = { game_exists, NULL };

/* The unit environment's game: the same answer with a fixed hash. */
static int game_where(void *ctx, const char *request, char sha[SH_MB_HASH_HEX + 1], char *source, size_t cap)
{
    (void)ctx;
    if (strstr(request, "mods/")) return 0;
    memset(sha, 'a', SH_MB_HASH_HEX);
    sha[SH_MB_HASH_HEX] = 0;
    strcpy_s(source, cap, "snap_gameresources");
    return 1;
}

static int script_ok(const char *file, int entry, const char *text, size_t len, int *line, char **what, char **todo)
{
    (void)file; (void)entry; (void)text; (void)len; (void)line; (void)what; (void)todo;
    return 1;
}

/* A binary whose bytes spell `name` between other bytes, as a mesh names its material. */
static void put_binary(const char *folder, const char *rel, const char *name, size_t pad, unsigned seed)
{
    char path[MAX_PATH * 2];
    FILE *f = NULL;
    size_t i;
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\%s", folder, rel);
    mt_mkdirs_for(path);
    if (fopen_s(&f, path, "wb") || !f) return;
    for (i = 0; i < pad; i++) fputc((int)((i * 7 + seed) % 251), f);
    if (name) { fputc(0, f); fwrite(name, 1, strlen(name), f); fputc(0, f); }
    for (i = 0; i < 64; i++) fputc(0, f);
    fclose(f);
}

/* One object as a Toybox mod lays it out: entityDef -> model (a binary naming its material) -> material -> image,
 * and a Toybox row (decls/snapeditorentitydef/<n>_row.decl) naming the entityDef. `mat_extra` goes into the material. */
static void add_object(const char *folder, const char *n, size_t pad, const char *mat_extra)
{
    char rel[MAX_PATH], text[1024], spell[128];
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "entities\\%s.decl", n);
    _snprintf_s(text, sizeof text, _TRUNCATE,
                "{\n\tinherit = \"snapmaps/props/crate\";\n\tedit = {\n\t\trenderModelInfo = {\n"
                "\t\t\tmodel = \"mods/" SALT "/models/%s.lwo\";\n\t\t}\n\t}\n}\n", n);
    mt_write(folder, rel, text);
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "meshes\\models\\%s.bmodel", n);
    _snprintf_s(spell, sizeof spell, _TRUNCATE, "mods/" SALT "/%s_skin", n);
    put_binary(folder, rel, spell, pad, 1);
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "materials\\%s_skin.decl", n);
    _snprintf_s(text, sizeof text, _TRUNCATE, "{\ndiffusemap\t\"mods/" SALT "/%s_d.tga\"\n%s}\n", n,
                mat_extra ? mat_extra : "");
    mt_write(folder, rel, text);
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "images\\%s_d.bimage", n);
    put_binary(folder, rel, NULL, pad, 3);
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "decls\\snapeditorentitydef\\%s_row.decl", n);
    _snprintf_s(text, sizeof text, _TRUNCATE,
                "{\n\tinherit = \"action/door/open\";\n\tedit = {\n\t\tentityDef = \"mods/" SALT "/%s\";\n"
                "\t\tname = \"#str_%s_name\";\n\t}\n}\n", n, n);
    mt_write(folder, rel, text);
}

static void write_modjson(const char *folder)
{
    mt_write(folder, "mod.json",
             "{\n  \"name\": \"Crates and barrels\",\n  \"description\": \"Props.\",\n"
             "  \"strings\": { \"en\": { \"crate_name\": \"Crate\", \"barrel_name\": \"Barrel\", \"lever_name\": \"Lever\" } }\n}\n");
}

static void write_pack(const char *folder)
{
    write_modjson(folder);
    add_object(folder, "crate", 200, NULL);
    add_object(folder, "barrel", 3000, NULL);
}

static int build(const char *folder, sh_mb_bundle *b)
{
    memset(b, 0, sizeof *b);
    if (!sh_mb_build(folder, SALT, &g_game, b) || b->errors) {
        fprintf(stderr, "build of %s: %s\n", folder, sh_mb_first_cause(b) ? sh_mb_first_cause(b) : "(no cause)");
        failures++;
        return 0;
    }
    return 1;
}

static sh_unit_env make_env(void)
{
    sh_unit_env e;
    memset(&e, 0, sizeof e);
    e.game = game_where;
    return e;
}

/* The unit of `name`; prints the reason when it fails. */
static int unit(const sh_mb_bundle *b, const char *folder, const char *name, sh_unit *u)
{
    sh_unit_env env = make_env();
    char *why = NULL;
    int ok = sh_unit_of(b, folder, name, &env, u, &why);
    if (!ok) fprintf(stderr, "unit %s: %s\n", name, why ? why : "(no reason)");
    free(why);
    return ok;
}

/* 1 kept, 0 not kept, -1 no such file (reported). `path` is the mod-relative path. */
static int kept(const sh_mb_bundle *b, const sh_unit *u, const char *path)
{
    size_t i;
    for (i = 0; i < b->file_count; i++)
        if (!_stricmp(b->files[i].path, path)) return u->keep && u->keep[i] ? 1 : 0;
    fprintf(stderr, "no file %s in the build\n", path);
    failures++;
    return -1;
}

static size_t count_of(const char *hay, const char *needle)
{
    size_t n = 0, l = strlen(needle);
    const char *p = hay;
    while ((p = strstr(p, needle)) != NULL) { n++; p += l; }
    return n;
}

static void test_keys(void)
{
    char *k;
    CHECK((k = sh_unit_key("generated/image/mods/" SALT "/a/b-c.tga$mips", 99, SALT, SALT)) && !strcmp(k, "mods/" SALT "/a/b_c"));
    free(k);
    CHECK((k = sh_unit_key("mods/othersal/x.decl", 20, "othersal", SALT)) && !strcmp(k, "mods/" SALT "/x"));
    free(k);
    CHECK(!sh_unit_key("mods/" SALT "/", 14, SALT, SALT));
    CHECK(sh_unit_enumerated_type("snapAIScore") && sh_unit_enumerated_type("snapaiencounter"));
    CHECK(!sh_unit_enumerated_type("entityDef"));
}

/* The native reader needs inherit before edit to import isSWFObject
 * and the base monitor's bounds. Exercise a generated and a templated row. */
static void test_monitor_inheritance(const char *top)
{
    char folder[MAX_PATH * 2];
    const char *keys[] = {"marquee", "templated"};
    sh_mb_bundle b;
    size_t i;
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\marquee", top);
    mt_write(folder, "mod.json", "{\"name\":\"Screens\"}");
    mt_write(folder, "entities\\screen.decl",
             "{ class = \"idSnapGuiEntity\"; edit = { guiFile = \"swf/props/marquee_bfg.swf\"; } }");
    mt_write(folder, "editor\\templates\\monitor.decl", "{ edit = { sortPriority = 9; } }");
    mt_write(folder, "editor\\tiles.json", "{\"tiles\":{"
             "\"marquee\":{\"entity\":\"entities/screen\",\"base\":\"prop/gui/bfg_monitor1\"},"
             "\"templated\":{\"entity\":\"entities/screen\",\"base\":\"prop/gui/bfg_monitor1\","
             "\"template\":\"editor/templates/monitor.decl\"}}}");
    if (!build(folder, &b)) { sh_mb_free(&b); return; }
    for (i = 0; i < 2; ++i) {
        char logical[128], *physical, *source;
        size_t len;
        snprintf(logical, sizeof logical, "decls/snapeditorentitydef/%s.decl", keys[i]);
        physical = sh_mb_payload_path(folder, logical);
        source = physical ? (char *)sh_mb_read_file(physical, (size_t)-1, &len) : NULL;
        CHECK(source && strstr(source, "inherit = \"prop/gui/bfg_monitor1\"") && strstr(source, "edit =") &&
              strstr(source, "inherit =") < strstr(source, "edit ="));
        CHECK(!i || (source && strstr(source, "sortPriority = 9;")));
        free(source); free(physical);
    }
    sh_mb_free(&b);
}

static void test_published_labels(const char *top)
{
    char folder[MAX_PATH * 2];
    sh_mb_bundle b;
    const char *tables[] = {
        "{\"en\":{\"tile\":\"Frame\"}}", "{\"it\":{\"tile\":\"Frame\"}}",
        "{\"z\":{\"tile\":\"Last\"},\"Aa\":{\"tile\":\"Frame\"}}",
        "{\"it\":{\"tile\":\"Ignored\"},\"en\":{\"tile\":\"Frame\"}}",
        "{\"it\":{\"tile\":\"Ignored\"},\"tile\":\"Frame\",\"en\":{\"#str_TILE\":\"Other\"}}",
        "{\"tile\":\"Frame\"}"
    };
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\published_text", top);
    mt_write(folder, "entities\\crate.decl", "{ inherit = \"snapmaps/props/crate\"; edit = { } }");
    /* Published releases contain the compiled row but not the author's template. */
    mt_write(folder, "decls\\snapeditorentitydef\\frame.decl",
             "{ edit = { entityDef = \"entities/crate\"; displayNameTag = \"#str_tile\"; } }");
    for (size_t i = 0; i < sizeof tables / sizeof tables[0]; i++) {
        char source[512];
        _snprintf_s(source, sizeof source, _TRUNCATE, "{\"name\":\"Text\",\"strings\":%s,"
                    "\"editor\":{\"tiles\":{\"frame\":{\"entity\":\"entities/crate\",\"title\":\"tile\","
                    "\"template\":\"editor/templates/frame.decl\"}}}}", tables[i]);
        mt_write(folder, "mod.json", source);
        CHECK(sh_mb_build_composition(folder, SALT, &g_game, &b));
        CHECK(b.extra && strstr(b.extra, "\"strings\":{\"" SALT "_tile\":\"Frame\"}"));
        sh_mb_free(&b);
    }
}

static void test_editor_source(const char *top)
{
    char folder[MAX_PATH * 2], old_hash[65] = "", *source, *cause = NULL, *physical;
    size_t len;
    sh_mb_bundle b, loaded;
    sh_unit u;
    const char *logical = "decls/snapeditorentitydef/frame.decl";
    const char *layout = "{\"tiles\":{\"frame\":{\"entity\":\"entities/crate\",\"title\":\"tile\","
        "\"template\":\"editor/templates/frame.decl\",\"tab\":\"shared/tools\"}}}";
    const char *native = "{ edit = { entityDef = \"entities/crate\"; displayNameTag = \"#str_tile\"; "
        " inputs = { num = 1; item[0] = \"action/utils/show\"; } } }\n";
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\editor", top);
    mt_write(folder, "mod.json", "{\"name\":\"Crates\"}");
    mt_write(folder, "entities\\crate.decl", "{ inherit = \"snapmaps/props/crate\"; edit = { } }");
    mt_write(folder, "editor\\templates\\frame.decl", native);
    mt_write(folder, "editor\\strings\\en.json", "{\"tile\":\"Frame\",\"tab\":\"Tools\",\"other\":\"Hidden\"}");
    mt_write(folder, "editor\\strings\\it.json", "{\"tile\":\"Cornice\",\"second\":\"Secondo\"}");
    mt_write(folder, "editor\\strings\\italian.json", "{\"tab\":\"Wrong\",\"third\":\"Terzo\",\"second\":\"Wrong\"}");
    mt_write(folder, "editor\\strings\\strids.json", "{\"fourth\":\"Quarto\",\"third\":\"Wrong\"}");
    mt_write(folder, "editor\\strings.json", "{\"#str_TAB\":\"Canonical\"}");
    mt_write(folder, "editor\\tiles.json", layout);
    mt_write(folder, "editor\\groups.json", "{\"tabs\":{\"shared/tools\":{\"title\":\"tab\"}},"
             "\"tiles\":{\"unknown/unknown\":{\"tab\":\"shared/tools\",\"order\":-4}}}");
    mt_write(folder, "editor\\native\\generated\\decls\\snapeditorentitydef\\unknown\\unknown.decl",
             "{ edit = { entityDef = \"entities/crate\"; } }");
    if (!build(folder, &b)) { sh_mb_free(&b); return; }
    CHECK(sh_mb_write(&b, folder, &cause));
    CHECK(b.extra && strstr(b.extra, SALT "_tile") && strstr(b.extra, "\"unknown/unknown\""));
    CHECK(b.extra && strstr(b.extra, "Canonical") && strstr(b.extra, "Secondo") && strstr(b.extra, "Terzo") &&
          strstr(b.extra, "Quarto") && !strstr(b.extra, "Wrong") && !strstr(b.extra, "Tools") &&
          !strstr(b.extra, "Cornice") && !strstr(b.extra, "\"en\":{"));
    physical = sh_mb_payload_path(folder, logical);
    source = physical ? (char *)sh_mb_read_file(physical, (size_t)-1, &len) : NULL;
    CHECK(physical && strstr(physical, ".build\\tile-") && source && !strcmp(source, native));
    free(source); free(physical);
    CHECK(sh_mb_load_folder(folder, &loaded) && loaded.validated && !strcmp(b.hash, loaded.hash));
    sh_mb_free(&loaded);
    CHECK(unit(&b, folder, "mods/" SALT "/frame", &u));
    if (u.manifest) {
        CHECK(kept(&b, &u, "native/generated/decls/snapeditorentitydef/unknown/unknown.decl") == 0);
        CHECK(kept(&b, &u, logical) == 1 && kept(&b, &u, "entities/crate.decl") == 1);
        CHECK(strstr(u.manifest, "Frame") && !strstr(u.manifest, "Cornice") && !strstr(u.manifest, "Hidden") &&
              !strstr(u.manifest, "shared/tools") && !strstr(u.manifest, "unknown/unknown") && !strstr(u.manifest, "editor/"));
        memcpy(old_hash, u.hash, sizeof old_hash);
    }
    sh_unit_free(&u); sh_mb_free(&b);
    mt_write(folder, "editor\\groups.json", "{\"tiles\":{\"unknown/unknown\":{\"tab\":\"snapmap-plus/custom\"}}}");
    mt_write(folder, "editor\\tiles.json", "{\"tiles\":{\"frame\":{\"entity\":\"entities/crate\",\"title\":\"tile\","
             "\"template\":\"editor/templates/frame.decl\",\"tab\":\"snapmap-plus/custom\",\"order\":21}}}");
    if (build(folder, &b)) {
        CHECK(unit(&b, folder, "mods/" SALT "/frame", &u));
        CHECK(*old_hash && !strcmp(u.hash, old_hash));
        sh_unit_free(&u);
    }
    sh_mb_free(&b);
    mt_write(folder, "editor\\duplicate.json", layout);
    CHECK(!sh_mb_build(folder, SALT, &g_game, &b) && sh_mb_first_cause(&b) && strstr(sh_mb_first_cause(&b), "frame"));
    sh_mb_free(&b);
    physical = sh_mb_payload_path(folder, logical);
    mt_delete(folder, "editor\\duplicate.json"); mt_delete(folder, "editor\\tiles.json");
    if (build(folder, &b)) {
        CHECK(sh_mb_write(&b, folder, &cause));
        CHECK(physical && (source = (char *)sh_mb_read_file(physical, (size_t)-1, &len)) == NULL);
    }
    free(physical);
    sh_mb_free(&b);
    mt_write(folder, "mod.json", "{\"name\":\"Mixed\",\"strings\":{\"en\":{\"other_key\":\"Inline\"}}}");
    CHECK(!sh_mb_build(folder, SALT, &g_game, &b) && strstr(sh_mb_first_cause(&b), "mod.json strings"));
    sh_mb_free(&b); free(cause);
}

static void test_closure(const char *top)
{
    char folder[MAX_PATH * 2], hex[SH_MB_HASH_HEX + 1];
    sh_mb_bundle b;
    sh_unit u, row;
    size_t n;
    const char *tail = ",\"spelled\":\"" SALT "\"}";

    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\closure", top);
    write_pack(folder);
    if (!build(folder, &b)) return;

    if (unit(&b, folder, "mods/" SALT "/crate", &u)) {
        CHECK(u.kind == SH_UNIT_ENTITY);
        CHECK(u.root && !strcmp(u.root, "entities/crate"));
        CHECK(kept(&b, &u, "entities/crate.decl") == 1);
        CHECK(kept(&b, &u, "meshes/models/crate.bmodel") == 1);
        CHECK(kept(&b, &u, "materials/crate_skin.decl") == 1);
        CHECK(kept(&b, &u, "images/crate_d.bimage") == 1);
        CHECK(kept(&b, &u, "decls/snapeditorentitydef/crate_row.decl") == 1);
        CHECK(kept(&b, &u, "entities/barrel.decl") == 0);
        CHECK(kept(&b, &u, "meshes/models/barrel.bmodel") == 0);
        CHECK(kept(&b, &u, "materials/barrel_skin.decl") == 0);
        CHECK(kept(&b, &u, "images/barrel_d.bimage") == 0);
        CHECK(kept(&b, &u, "decls/snapeditorentitydef/barrel_row.decl") == 0);
        CHECK(u.files == 5);
        CHECK(u.manifest && u.manifest_len == strlen(u.manifest));
        if (u.manifest) {
            n = u.manifest_len;
            CHECK(!strncmp(u.manifest, "{\"files\":[", 10));
            CHECK(strstr(u.manifest, "\"format\":2") != NULL);
            CHECK(strstr(u.manifest, "\"root\":{\"kind\":\"entity\",\"name\":\"entities/crate\"}") != NULL);
            /* the binaries spell the salt: it ends the manifest, and nowhere else is it written */
            CHECK(n > strlen(tail) && !strcmp(u.manifest + n - strlen(tail), tail));
            CHECK(count_of(u.manifest, SALT) == 1);
            CHECK(!strstr(u.manifest, "description") && !strstr(u.manifest, "Crates and barrels"));
            sh_mb_sha256_hex(u.manifest, u.manifest_len, hex);
            CHECK(!strcmp(hex, u.hash));
        }
        CHECK(!strcmp(u.spelled, SALT));
        CHECK(sh_unit_root_is_object(u.root) && !u.empty);
        sh_unit_free(&u);
    }

    /* A model placed directly in Object Mode publishes and plays with its baked material and image. */
    {
        const char *placements[] = { "mods/" SALT "/models/crate.bmodel", "mods/" SALT "/models/crate.lwo",
                                     "cooked/model/mods/" SALT "/models/crate.bmodel" };
        for (size_t i = 0; i < _countof(placements); ++i) {
            unsigned char *view = NULL;
            char *why = NULL;
            int made = unit(&b, folder, placements[i], &u);
            CHECK(made);
            if (made) {
                CHECK(u.kind == SH_UNIT_ASSET && !strcmp(u.root, "asset/meshes/models/crate"));
                CHECK(kept(&b, &u, "meshes/models/crate.bmodel") == 1 && kept(&b, &u, "materials/crate_skin.decl") == 1 &&
                      kept(&b, &u, "images/crate_d.bimage") == 1 && kept(&b, &u, "meshes/models/barrel.bmodel") == 0);
                CHECK(sh_unit_view(&b, folder, &placements[i], 1, &view, &why) && view &&
                      !memcmp(view, u.keep, b.file_count));
            }
            free(view);
            free(why);
            sh_unit_free(&u);
        }
    }

    /* the Toybox row is a root of its own: the same files, kind toybox */
    if (unit(&b, folder, "mods/" SALT "/crate_row", &row)) {
        CHECK(row.kind == SH_UNIT_TOYBOX);
        CHECK(kept(&b, &row, "decls/snapeditorentitydef/crate_row.decl") == 1);
        CHECK(kept(&b, &row, "entities/crate.decl") == 1);
        CHECK(kept(&b, &row, "images/crate_d.bimage") == 1);
        CHECK(kept(&b, &row, "entities/barrel.decl") == 0);
        CHECK(kept(&b, &row, "decls/snapeditorentitydef/barrel_row.decl") == 0);
        sh_unit_free(&row);
    }
    /* an author name asks for the same unit as the placed name */
    if (unit(&b, folder, "entities/crate", &u)) {
        CHECK(u.kind == SH_UNIT_ENTITY);
        sh_unit_free(&u);
    }
    {
        char *why = NULL;
        CHECK(!sh_unit_of(&b, folder, "mods/" SALT "/nothing", &(sh_unit_env){ game_where, NULL }, &u, &why) && why && u.absent_root);
        free(why);
    }
    sh_mb_free(&b);
}

/* A movie and its atlas are one thing: the unit of an object whose decl names swf/<stem>.swf keeps
 * generated/swf/<stem>.bswf and generated/swf/<stem>.bimage together, and no other movie's. */
static void test_movie_pair(const char *top)
{
    char folder[MAX_PATH];
    sh_mb_bundle b;
    sh_unit u;
    printf("-- a movie's atlas travels with the movie: both are in the unit of the object that names the movie\n");
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\movie-pair", top);
    write_modjson(folder);
    mt_write(folder, "entities\\sign.decl",
             "{\n\tinherit = \"snapmaps/props/crate\";\n\tedit = {\n\t\tguiFile = \"swf/mods/" SALT "/sign.swf\";\n\t}\n}\n");
    mt_write(folder, "entities\\plain.decl", "{\n\tinherit = \"snapmaps/props/crate\";\n}\n");
    put_binary(folder, "movies\\sign.bswf", NULL, 300, 5);
    put_binary(folder, "movies\\sign.bimage", NULL, 900, 6);
    put_binary(folder, "movies\\other.bswf", NULL, 310, 7);
    put_binary(folder, "movies\\other.bimage", NULL, 910, 8);
    if (!build(folder, &b)) return;
    if (unit(&b, folder, "mods/" SALT "/sign", &u)) {
        CHECK(kept(&b, &u, "entities/sign.decl") == 1);
        CHECK(kept(&b, &u, "movies/sign.bswf") == 1 && kept(&b, &u, "movies/sign.bimage") == 1);
        CHECK(kept(&b, &u, "movies/other.bswf") == 0 && kept(&b, &u, "movies/other.bimage") == 0);
        CHECK(u.files == 3);
        sh_unit_free(&u);
    }
    if (unit(&b, folder, "mods/" SALT "/plain", &u)) {
        CHECK(kept(&b, &u, "movies/sign.bswf") == 0 && kept(&b, &u, "movies/sign.bimage") == 0 && u.files == 1);
        sh_unit_free(&u);
    }
    sh_mb_free(&b);
}

static void test_identity(const char *top)
{
    char folder[MAX_PATH * 2], crate1[SH_MB_HASH_HEX + 1], barrel1[SH_MB_HASH_HEX + 1], map1[SH_MB_HASH_HEX + 1];
    sh_mb_bundle b, b2, b3;
    sh_unit u;

    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\identity", top);
    write_pack(folder);
    if (!build(folder, &b)) return;
    crate1[0] = barrel1[0] = map1[0] = 0;
    if (unit(&b, folder, "mods/" SALT "/crate", &u)) { strcpy_s(crate1, sizeof crate1, u.hash); sh_unit_free(&u); }
    if (unit(&b, folder, "mods/" SALT "/barrel", &u)) { strcpy_s(barrel1, sizeof barrel1, u.hash); sh_unit_free(&u); }
    /* The map root always makes a unit; this mod gives a map nothing but its objects, so the unit is empty. */
    if (unit(&b, folder, SH_UNIT_ROOT_MAP, &u)) {
        CHECK(u.kind == SH_UNIT_MAP && !strcmp(u.root, "map") && !sh_unit_root_is_object(u.root));
        CHECK(u.empty && u.files == 0 && u.pointers == 0 && u.manifest &&
              strstr(u.manifest, "\"root\":{\"kind\":\"map\",\"name\":\"map\"}"));
        strcpy_s(map1, sizeof map1, u.hash);
        sh_unit_free(&u);
    }
    CHECK(crate1[0] && barrel1[0] && map1[0] && strcmp(crate1, barrel1) && strcmp(crate1, map1));

    /* another object's file changes: the crate's unit does not, nor the map unit */
    put_binary(folder, "images\\barrel_d.bimage", NULL, 3500, 9);
    if (build(folder, &b2)) {
        if (unit(&b2, folder, "mods/" SALT "/crate", &u)) { CHECK(!strcmp(u.hash, crate1)); sh_unit_free(&u); }
        if (unit(&b2, folder, "mods/" SALT "/barrel", &u)) { CHECK(strcmp(u.hash, barrel1) != 0); sh_unit_free(&u); }
        if (unit(&b2, folder, SH_UNIT_ROOT_MAP, &u)) { CHECK(!strcmp(u.hash, map1)); sh_unit_free(&u); }

        /* an object is added: the crate's unit is still the same one */
        add_object(folder, "lever", 500, NULL);
        if (build(folder, &b3)) {
            if (unit(&b3, folder, "mods/" SALT "/crate", &u)) { CHECK(!strcmp(u.hash, crate1)); sh_unit_free(&u); }
            if (unit(&b3, folder, "mods/" SALT "/lever", &u)) {
                CHECK(strcmp(u.hash, crate1) != 0 && kept(&b3, &u, "images/lever_d.bimage") == 1);
                sh_unit_free(&u);
            }
            sh_mb_free(&b3);
        }
        /* the crate's own image changes: its unit does */
        put_binary(folder, "images\\crate_d.bimage", NULL, 250, 5);
        sh_mb_free(&b2);
        if (build(folder, &b2)) {
            if (unit(&b2, folder, "mods/" SALT "/crate", &u)) { CHECK(strcmp(u.hash, crate1) != 0); sh_unit_free(&u); }
            sh_mb_free(&b2);
        }
    }
    sh_mb_free(&b);
}

static void test_proof(const char *top)
{
    char folder[MAX_PATH * 2], *why = NULL;
    sh_mb_bundle b;
    sh_unit u;
    sh_unit_env env = make_env();

    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\proof", top);
    write_pack(folder);
    if (!build(folder, &b)) return;
    put_binary(folder, "images\\crate_d.bimage", NULL, 222, 11);   /* not rebuilt */
    CHECK(!sh_unit_of(&b, folder, "mods/" SALT "/crate", &env, &u, &why));
    CHECK(why && strstr(why, "changed since the mod was built"));
    if (why) fprintf(stderr, "  (proof said: %s)\n", why);
    free(why);
    if (unit(&b, folder, "mods/" SALT "/barrel", &u)) sh_unit_free(&u);
    sh_mb_free(&b);
}

/* 6: a native/ edited copy of the conductor list, its edits derived against the game's text from a fake
 * installed-content reader. A unit's copy of a changed DOOM decl keeps only the entries for what it carries,
 * so the conductor never names a demon the map was not given. */
#define CONDUCTOR "generated/decls/entitydef/ai/conductor/coop/snapmap_default.decl"
static const char g_conductor_stock[] =
    "{\n\tinherit = \"ai/base/conductor\";\n\tedit = {\n\t\taiTypeList = {\n\t\t\tnum = 1;\n"
    "\t\t\titem[0] = {\n\t\t\t\taiType = \"1\";\n\t\t\t\tentityDef = \"ai/demon/imp\";\n\t\t\t}\n\t\t}\n\t}\n}\n";
static int cs_identify(void *c, const char *source, char sha[SH_MB_HASH_HEX + 1], unsigned long long *size)
{
    (void)c;
    if (_stricmp(source, CONDUCTOR)) return SH_MB_STOCK_ABSENT;
    sh_mb_sha256_hex(g_conductor_stock, strlen(g_conductor_stock), sha);
    *size = strlen(g_conductor_stock);
    return SH_MB_STOCK_OK;
}
static int cs_read(void *c, const char *source, const char *sha, unsigned char **bytes, size_t *len)
{
    (void)c; (void)sha;
    if (_stricmp(source, CONDUCTOR)) return SH_MB_STOCK_ABSENT;
    *len = strlen(g_conductor_stock);
    *bytes = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, *len + 1);
    if (!*bytes) return SH_MB_STOCK_UNAVAILABLE;
    memcpy(*bytes, g_conductor_stock, *len);
    return SH_MB_STOCK_OK;
}
static const sh_mb_stock_ops g_conductor_ops = { NULL, NULL, cs_identify, NULL, cs_read };

/* 6b: a native/ copy of a DOOM material, unchanged (a surface: the mod serves DOOM's own bytes at DOOM's
 * name). One named only by a DOOM mesh the mod borrows is reached by no edge, so it travels in the map unit, as a
 * pointer, and in no object's. */
#define SURFACE_MAT "generated/decls/material/models/mapobjects/rock_kit.decl"
static const char g_surface_text[] = "{\ndiffusemap\t\"models/mapobjects/rock_kit\"\n}\n";
static int sf_identify(void *c, const char *source, char sha[SH_MB_HASH_HEX + 1], unsigned long long *size)
{
    (void)c;
    if (_stricmp(source, SURFACE_MAT)) return SH_MB_STOCK_ABSENT;
    sh_mb_sha256_hex(g_surface_text, strlen(g_surface_text), sha);
    *size = strlen(g_surface_text);
    return SH_MB_STOCK_OK;
}
static int sf_read(void *c, const char *source, const char *sha, unsigned char **bytes, size_t *len)
{
    (void)c; (void)sha;
    if (_stricmp(source, SURFACE_MAT)) return SH_MB_STOCK_ABSENT;
    *len = strlen(g_surface_text);
    *bytes = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, *len + 1);
    if (!*bytes) return SH_MB_STOCK_UNAVAILABLE;
    memcpy(*bytes, g_surface_text, *len);
    return SH_MB_STOCK_OK;
}
static const sh_mb_stock_ops g_surface_ops = { NULL, NULL, sf_identify, NULL, sf_read };

static void test_surface(const char *top)
{
    char folder[MAX_PATH * 2];
    sh_mb_bundle b;
    sh_unit u;
    size_t i;
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\surface", top);
    write_pack(folder);
    mt_write(folder, "native\\generated\\decls\\material\\models\\mapobjects\\rock_kit.decl", g_surface_text);
    sh_mb_set_stock_ops(&g_surface_ops);
    if (!build(folder, &b)) { sh_mb_set_stock_ops(NULL); return; }
    for (i = 0; i < b.file_count; i++)
        if (!_stricmp(b.files[i].path, "native/" SURFACE_MAT)) CHECK(b.files[i].cls == SH_MB_CLASS_SURFACE);
    if (unit(&b, folder, SH_UNIT_ROOT_SUPPORT, &u)) {
        CHECK(u.kind == SH_UNIT_SUPPORT && strstr(u.manifest, "\"root\":{\"kind\":\"support\",\"name\":\"support\"}"));
        CHECK(kept(&b, &u, "native/" SURFACE_MAT) == 1 && !u.empty && u.files == 0 && u.pointers == 2);   /* the material and the image it names */
        CHECK(u.manifest && strstr(u.manifest, "\"at\":\"native/" SURFACE_MAT "\""));
        CHECK(u.manifest && !strstr(u.manifest, "{\"path\":\"native/"));   /* a pointer, never carried */
        sh_unit_free(&u);
    }
    if (unit(&b, folder, "mods/" SALT "/crate", &u)) {
        CHECK(kept(&b, &u, "native/" SURFACE_MAT) == 0 && u.manifest && !strstr(u.manifest, "native/"));
        sh_unit_free(&u);
    }
    if (unit(&b, folder, "mods/" SALT "/barrel", &u)) {
        CHECK(kept(&b, &u, "native/" SURFACE_MAT) == 0);
        sh_unit_free(&u);
    }
    sh_mb_free(&b);
    sh_mb_set_stock_ops(NULL);
}

typedef struct src_ctx { const char *folder, *swap_path, *swap_file; } src_ctx;
static char *source_of(void *context, const char *path);

/* Both of DOOM's files above, for a mod that changes one and holds the other unchanged. */
static int both_identify(void *c, const char *source, char sha[SH_MB_HASH_HEX + 1], unsigned long long *size)
{
    int r = cs_identify(c, source, sha, size);
    return r == SH_MB_STOCK_OK ? r : sf_identify(c, source, sha, size);
}
static int both_read(void *c, const char *source, const char *sha, unsigned char **bytes, size_t *len)
{
    int r = cs_read(c, source, sha, bytes, len);
    return r == SH_MB_STOCK_OK ? r : sf_read(c, source, sha, bytes, len);
}
static const sh_mb_stock_ops g_both_ops = { NULL, NULL, both_identify, NULL, both_read };

#define CONDUCTOR_NATIVE "native\\generated\\decls\\entitydef\\ai\\conductor\\coop\\snapmap_default.decl"
/* The conductor's list with DOOM's entry and one for each of `defs` (NULL-terminated), typed from 524288 up. */
static void write_conductor(const char *folder, const char *const *defs)
{
    char text[2048];
    size_t at, n = 0, i;
    while (defs[n]) n++;
    at = (size_t)_snprintf_s(text, sizeof text, _TRUNCATE,
                             "{\n\tinherit = \"ai/base/conductor\";\n\tedit = {\n\t\taiTypeList = {\n\t\t\tnum = %zu;\n"
                             "\t\t\titem[0] = {\n\t\t\t\taiType = \"1\";\n\t\t\t\tentityDef = \"ai/demon/imp\";\n\t\t\t}\n", n + 1);
    for (i = 0; i < n; i++)
        at += (size_t)_snprintf_s(text + at, sizeof text - at, _TRUNCATE,
                                  "\t\t\titem[%zu] = {\n\t\t\t\taiType = \"SPAWN_AI_TYPE_BARON %zu\";\n\t\t\t\tentityDef = \"mods/"
                                  SALT "/%s\";\n\t\t\t}\n", i + 1, (size_t)524288 + i, defs[i]);
    _snprintf_s(text + at, sizeof text - at, _TRUNCATE, "\t\t}\n\t}\n}\n");
    mt_write(folder, CONDUCTOR_NATIVE, text);
}

/* An object's unit is its own closure: nothing the mod changes for the whole map moves its hash. Each change below
 * touches only what the map unit carries, so the crate's and the barrel's units stay the ones first made and the
 * map unit is another one each time. */
static void test_object_stability(const char *top)
{
    static const char *const one[] = { "lever", NULL }, *const two[] = { "lever", "valve", NULL };
    char folder[MAX_PATH * 2], crate[SH_MB_HASH_HEX + 1] = "", barrel[SH_MB_HASH_HEX + 1] = "", row[SH_MB_HASH_HEX + 1] = "";
    char asset[SH_MB_HASH_HEX + 1] = "", map[8][SH_MB_HASH_HEX + 1];
    sh_mb_bundle b;
    sh_unit u;
    size_t step, k;

    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\stability", top);
    write_pack(folder);
    add_object(folder, "lever", 500, NULL);
    add_object(folder, "valve", 600, NULL);
    sh_mb_set_stock_ops(&g_both_ops);
    memset(map, 0, sizeof map);
    for (step = 0; step < 8; step++) {
        switch (step) {
        case 0: break;                                    /* the mod as it stands */
        case 1: write_conductor(folder, one); break;      /* a DOOM decl the mod changes, naming another object */
        case 2: write_conductor(folder, two); break;      /* the change itself changes */
        case 3: mt_write(folder, "native\\generated\\decls\\material\\models\\mapobjects\\rock_kit.decl", g_surface_text); break;
        case 4: mt_write(folder, "decls\\snapaiscore\\house_rules.decl", "{ edit = { aiType = \"77\"; } }"); break;
        case 5: mt_write(folder, "scripts\\rules.lua", "api = 1\nlocal started = 0\n"); break;
        case 6: mt_write(folder, "scripts\\rules.lua", "api = 1\nlocal started = 1\n"); break;
        case 7:
            mt_write(folder, "mod.json",
                     "{\n  \"name\": \"Crates and barrels\",\n  \"requirements\": { \"cvars\": { \"g_infiniteAmmo\": \"1\" } },\n"
                     "  \"strings\": { \"en\": { \"crate_name\": \"Crate\", \"barrel_name\": \"Barrel\", \"lever_name\": \"Lever\" } }\n}\n");
            break;
        }
        if (!build(folder, &b)) break;
        if (unit(&b, folder, "mods/" SALT "/crate", &u)) {
            if (!step) strcpy_s(crate, sizeof crate, u.hash);
            CHECK(!strcmp(u.hash, crate));
            if (strcmp(u.hash, crate)) fprintf(stderr, "  step %zu moved the crate's unit\n", step);
            CHECK(kept(&b, &u, "entities/crate.decl") == 1 && u.files == 5 && u.pointers == 0);
            sh_unit_free(&u);
        }
        if (unit(&b, folder, "mods/" SALT "/barrel", &u)) {
            if (!step) strcpy_s(barrel, sizeof barrel, u.hash);
            CHECK(!strcmp(u.hash, barrel));
            sh_unit_free(&u);
        }
        if (unit(&b, folder, "mods/" SALT "/crate_row", &u)) {
            if (!step) strcpy_s(row, sizeof row, u.hash);
            CHECK(!strcmp(u.hash, row));
            sh_unit_free(&u);
        }
        if (unit(&b, folder, "mods/" SALT "/barrel_skin", &u)) {
            if (!step) strcpy_s(asset, sizeof asset, u.hash);
            CHECK(!strcmp(u.hash, asset));
            sh_unit_free(&u);
        }
        {
            /* the selected shared unit changes at every step */
            sh_unit s;
            if (unit(&b, folder, SH_UNIT_ROOT_SUPPORT, &s)) {
                if (unit(&b, folder, SH_UNIT_ROOT_MAP, &u)) {
                    _snprintf_s(map[step], sizeof map[step], _TRUNCATE, "%.32s%.32s", s.hash, u.hash);
                    CHECK((s.empty && u.empty) == (step == 0));
                    for (k = 0; k < step; k++) CHECK(strcmp(map[k], map[step]) != 0);
                    sh_unit_free(&u);
                }
                sh_unit_free(&s);
            }
        }
        sh_mb_free(&b);
    }
    CHECK(step == 8 && crate[0] && barrel[0] && row[0] && asset[0] && map[7][0]);
    sh_mb_set_stock_ops(NULL);
}

/* The map root: one unit per mod of what it gives every map that uses it, and nothing an object carries. */
static void test_map_root(const char *top)
{
    static const char *const defs[] = { "crate", "barrel", NULL };
    char folder[MAX_PATH * 2], hex[SH_MB_HASH_HEX + 1];
    sh_mb_bundle b;
    sh_unit u, again;

    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\maproot", top);
    write_pack(folder);
    mt_write(folder, "mod.json",
             "{\n  \"name\": \"Crates and barrels\",\n  \"description\": \"Props.\",\n"
             "  \"requirements\": { \"cvars\": { \"g_infiniteAmmo\": \"1\" } },\n"
             "  \"hud\": { \"materials/overlay\": { \"layer\": 1 }, \"entities/crate\": { \"layer\": 2 },\n"
             "           \"materials/crate_skin\": { \"layer\": 3 } }\n}\n");
    /* Beside the strings its texts write: a label an editor document names (night_title), a line nothing of the mod
     * shows, there for a map's own text (subtitle_line), and edits of the game's strings of three prefixes, each
     * key written one of the ways an author may write it. */
    mt_write(folder, "editor\\strings\\en.json", "{\"crate_name\":\"Crate\",\"barrel_name\":\"Barrel\",\"rules_name\":\"House rules\","
             "\"night_title\":\"Night\",\"#str_subtitle_line\":\"Hold the line\",\"#swf_guis_bfgmarq3\":\"Sign\","
             "\"dlc_weapon_boomerang\":\"Mine\",\"#str_snapentity_demon_baron\":\"Big\"}");
    mt_write(folder, "editor\\strings\\fr.json", "{\"#str_subtitle_line\":\"Tenez la ligne\",\"swf_guis_bfgmarq3\":\"Signe\"}");
    mt_write(folder, "editor\\settings.json", "{\"settings\":{\"night\":{\"scope\":\"map\",\"title\":\"night_title\",\"default\":true}}}");
    write_conductor(folder, defs);
    mt_write(folder, "native\\generated\\decls\\material\\models\\mapobjects\\rock_kit.decl", g_surface_text);
    mt_write(folder, "decls\\snapaiscore\\crate_score.decl", "{ edit = { aiType = \"524288\"; } }");      /* the crate's type */
    mt_write(folder, "decls\\snapaiscore\\house_rules.decl", "{ edit = { aiType = \"77\"; displayName = \"#str_rules_name\"; } }");
    mt_write(folder, "scripts\\rules.lua", "api = 1\nlocal lib = require(\"rules_lib\")\n");                /* names no def */
    mt_write(folder, "scripts\\lib\\rules_lib.lua", "return \"materials/rules_board\"\n");
    mt_write(folder, "scripts\\crate.lua", "api = 1\nowns(\"entities/crate\")\n");                          /* the crate's own */
    mt_write(folder, "scripts\\guess.lua", "api = 1\nlocal def = \"entities/barrel\"\n");                  /* spells, owns nothing */
    mt_write(folder, "materials\\rules_board.decl", "{\n}\n");
    mt_write(folder, "materials\\overlay.decl", "{\ndiffusemap\t\"mods/" SALT "/overlay_d.tga\"\n}\n");     /* named by hud alone */
    put_binary(folder, "images\\overlay_d.bimage", NULL, 90, 4);
    mt_write(folder, "materials\\orphan.decl", "{\n}\n");                                                    /* named by nothing */
    sh_mb_set_stock_ops(&g_both_ops);
    if (!build(folder, &b)) { sh_mb_set_stock_ops(NULL); return; }
    if (unit(&b, folder, SH_UNIT_ROOT_SUPPORT, &u)) {
        /* Support: what travels with whatever a map places of the mod. */
        CHECK(u.kind == SH_UNIT_SUPPORT && !strcmp(u.root, "support") && !u.empty);
        CHECK(strstr(u.manifest, "\"format\":2") && strstr(u.manifest, "\"root\":{\"kind\":\"support\",\"name\":\"support\"}"));
        sh_mb_sha256_hex(u.manifest, u.manifest_len, hex);
        CHECK(!strcmp(hex, u.hash));
        /* the DOOM decl it adds its own names to, and the DOOM file it holds unchanged */
        CHECK(kept(&b, &u, "native/" CONDUCTOR) == 1 && kept(&b, &u, "native/" SURFACE_MAT) == 1);
        CHECK(strstr(u.manifest, "\"at\":\"native/" SURFACE_MAT "\"") != NULL);
        /* the enumerated decl naming none of the mod's defs, and not the one the list ties to the crate */
        CHECK(kept(&b, &u, "decls/snapaiscore/house_rules.decl") == 1 && kept(&b, &u, "decls/snapaiscore/crate_score.decl") == 0);
        /* Unowned scripts carry their dependencies. The crate's owner stays with the crate. */
        CHECK(kept(&b, &u, "scripts/rules.lua") && kept(&b, &u, "scripts/guess.lua") && !kept(&b, &u, "scripts/crate.lua"));
        CHECK(kept(&b, &u, "scripts/lib/rules_lib.lua") && kept(&b, &u, "materials/rules_board.decl"));
        /* what mod.json's hud names that no object carries, with its own closure */
        CHECK(kept(&b, &u, "materials/overlay.decl") == 1 && kept(&b, &u, "images/overlay_d.bimage") == 1);
        /* The unowned script can spawn the barrel. Nothing needs the crate. */
        CHECK(!kept(&b, &u, "entities/crate.decl") && kept(&b, &u, "entities/barrel.decl") &&
              kept(&b, &u, "meshes/models/crate.bmodel") == 0 && kept(&b, &u, "materials/crate_skin.decl") == 0 &&
              kept(&b, &u, "images/crate_d.bimage") == 0 && kept(&b, &u, "decls/snapeditorentitydef/crate_row.decl") == 0 &&
              kept(&b, &u, "materials/orphan.decl") == 0);
        CHECK(strstr(u.manifest, "\"g_infiniteAmmo\":\"1\"") && strstr(u.manifest, "g_use"));
        CHECK(strstr(u.manifest, "\"mapSettingDefaults\":{\"night\":true}") != NULL);
        CHECK(strstr(u.manifest, "\"materials/overlay\":{\"layer\":1}") && !strstr(u.manifest, "\"layer\":2") &&
              !strstr(u.manifest, "\"layer\":3"));
        CHECK(strstr(u.manifest, "rules_name") && !strstr(u.manifest, "crate_name") && !strstr(u.manifest, "barrel_name"));
        /* and the strings nothing of the mod shows: the line a map's own text names and every edit of a game
         * string, once per key; an editor label stays with the author's folder */
        CHECK(strstr(u.manifest, "\"#str_subtitle_line\":\"Hold the line\"") && !strstr(u.manifest, "Tenez la ligne") &&
              strstr(u.manifest, "\"#swf_guis_bfgmarq3\":\"Sign\"") && !strstr(u.manifest, "Signe") &&
              strstr(u.manifest, "\"dlc_weapon_boomerang\":\"Mine\"") &&
              strstr(u.manifest, "\"#str_snapentity_demon_baron\":\"Big\"") && !strstr(u.manifest, "night_title"));
        if (!strstr(u.manifest, "subtitle_line")) fprintf(stderr, "  support manifest %s\n", u.manifest);
        CHECK(!strstr(u.manifest, "Props.") && !strstr(u.manifest, "Crates and barrels"));
        /* one per mod: asked again, it is the same unit */
        CHECK(unit(&b, folder, SH_UNIT_ROOT_SUPPORT, &again) && !strcmp(again.hash, u.hash));
        sh_unit_free(&again);
        sh_unit_free(&u);
    }
    if (unit(&b, folder, SH_UNIT_ROOT_MAP, &u)) {
        CHECK(u.kind == SH_UNIT_MAP && !strcmp(u.root, "map") && u.empty);
        CHECK(strstr(u.manifest, "\"root\":{\"kind\":\"map\",\"name\":\"map\"}") != NULL);
        CHECK(!strstr(u.manifest, "g_infiniteAmmo"));
        CHECK(!strstr(u.manifest, "mapSettingDefaults") && !strstr(u.manifest, "g_useResourceBlackList"));
        CHECK(!strstr(u.manifest, "subtitle_line") && !strstr(u.manifest, "bfgmarq3") && !strstr(u.manifest, "demon_baron"));
        sh_unit_free(&u);
    }
    if (unit(&b, folder, "mods/" SALT "/barrel", &u)) {
        CHECK(kept(&b, &u, "scripts/guess.lua") == 0);
        sh_unit_free(&u);
    }
    if (unit(&b, folder, "mods/" SALT "/crate", &u)) {
        /* The crate's unit: its own files, script, score and hud entries; nothing that is the mod's as a whole. */
        CHECK(kept(&b, &u, "entities/crate.decl") == 1 && kept(&b, &u, "scripts/crate.lua") == 1 &&
              kept(&b, &u, "decls/snapaiscore/crate_score.decl") == 1);
        CHECK(kept(&b, &u, "native/" CONDUCTOR) == 0 && kept(&b, &u, "native/" SURFACE_MAT) == 0 &&
              kept(&b, &u, "decls/snapaiscore/house_rules.decl") == 0 && kept(&b, &u, "scripts/rules.lua") == 0 &&
              kept(&b, &u, "materials/overlay.decl") == 0 && kept(&b, &u, "entities/barrel.decl") == 0);
        CHECK(strstr(u.manifest, "\"entities/crate\":{\"layer\":2}") && strstr(u.manifest, "\"materials/crate_skin\":{\"layer\":3}") &&
              !strstr(u.manifest, "\"layer\":1"));
        CHECK(!strstr(u.manifest, "requirements") && !strstr(u.manifest, "mapSettingDefaults") && !strstr(u.manifest, "native/"));
        CHECK(strstr(u.manifest, "crate_name") && !strstr(u.manifest, "subtitle_line") && !strstr(u.manifest, "bfgmarq3"));
        sh_unit_free(&u);
    }
    if (unit(&b, folder, "mods/" SALT "/barrel", &u)) {
        CHECK(kept(&b, &u, "scripts/crate.lua") == 0 && kept(&b, &u, "decls/snapaiscore/crate_score.decl") == 0 &&
              !strstr(u.manifest, "\"hud\"") && !strstr(u.manifest, "requirements"));
        sh_unit_free(&u);
    }
    sh_mb_free(&b);
    sh_mb_set_stock_ops(NULL);
}

/* An asset root: a file of the mod a map names that is no object (an entity's edit block naming one of the mod's
 * materials). Its unit is that file's own closure, named "asset/<path>"; it is never the whole mod. */
static void test_assets(const char *top)
{
    static const char *const defs[] = { "crate", NULL };
    char folder[MAX_PATH * 2], skin[SH_MB_HASH_HEX + 1] = "", *why = NULL;
    sh_mb_bundle b;
    sh_unit u;
    sh_unit_env env = make_env();

    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\assets", top);
    write_pack(folder);
    write_conductor(folder, defs);
    mt_write(folder, "native\\generated\\decls\\material\\models\\mapobjects\\rock_kit.decl", g_surface_text);
    mt_write(folder, "scripts\\rules.lua", "api = 1\n");
    sh_mb_set_stock_ops(&g_both_ops);
    if (!build(folder, &b)) { sh_mb_set_stock_ops(NULL); return; }
    /* a material, by the name a map spells */
    if (unit(&b, folder, "mods/" SALT "/crate_skin", &u)) {
        CHECK(u.kind == SH_UNIT_ASSET && !strcmp(u.root, "asset/materials/crate_skin") && !sh_unit_root_is_object(u.root));
        CHECK(strstr(u.manifest, "\"root\":{\"kind\":\"asset\",\"name\":\"asset/materials/crate_skin\"}") != NULL);
        CHECK(kept(&b, &u, "materials/crate_skin.decl") == 1 && kept(&b, &u, "images/crate_d.bimage") == 1 && u.files == 2);
        /* not the object that uses it, not another object, and nothing of the mod as a whole */
        CHECK(kept(&b, &u, "entities/crate.decl") == 0 && kept(&b, &u, "meshes/models/crate.bmodel") == 0 &&
              kept(&b, &u, "decls/snapeditorentitydef/crate_row.decl") == 0 && kept(&b, &u, "entities/barrel.decl") == 0 &&
              kept(&b, &u, "materials/barrel_skin.decl") == 0);
        CHECK(kept(&b, &u, "native/" CONDUCTOR) == 0 && kept(&b, &u, "native/" SURFACE_MAT) == 0 &&
              kept(&b, &u, "scripts/rules.lua") == 0 && u.pointers == 0 && !u.empty);
        strcpy_s(skin, sizeof skin, u.hash);
        sh_unit_free(&u);
    }
    /* the same unit by its root, as a pinned row names it, and by its author path */
    if (unit(&b, folder, "asset/materials/crate_skin", &u)) { CHECK(skin[0] && !strcmp(u.hash, skin)); sh_unit_free(&u); }
    if (unit(&b, folder, "materials/crate_skin", &u)) { CHECK(skin[0] && !strcmp(u.hash, skin)); sh_unit_free(&u); }
    if (unit(&b, folder, "materials/crate_skin.decl", &u)) { CHECK(skin[0] && !strcmp(u.hash, skin)); sh_unit_free(&u); }
    /* an image: the file alone */
    if (unit(&b, folder, "mods/" SALT "/crate_d", &u)) {
        CHECK(u.kind == SH_UNIT_ASSET && !strcmp(u.root, "asset/images/crate_d") && u.files == 1 &&
              kept(&b, &u, "images/crate_d.bimage") == 1 && kept(&b, &u, "materials/crate_skin.decl") == 0);
        sh_unit_free(&u);
    }
    /* a model: what its bytes spell comes with it */
    if (unit(&b, folder, "mods/" SALT "/models/crate.lwo", &u)) {
        CHECK(u.kind == SH_UNIT_ASSET && !strcmp(u.root, "asset/meshes/models/crate") && u.files == 3 &&
              kept(&b, &u, "meshes/models/crate.bmodel") == 1 && kept(&b, &u, "materials/crate_skin.decl") == 1 &&
              kept(&b, &u, "images/crate_d.bimage") == 1 && kept(&b, &u, "entities/crate.decl") == 0);
        sh_unit_free(&u);
    }
    /* an object's name is its object root, with or without the asset prefix's absence */
    if (unit(&b, folder, "mods/" SALT "/crate", &u)) { CHECK(u.kind == SH_UNIT_ENTITY && !strcmp(u.root, "entities/crate")); sh_unit_free(&u); }
    /* a name no file of the mod has makes no unit: there is nothing to fall back to */
    CHECK(!sh_unit_of(&b, folder, "mods/" SALT "/no_such_skin", &env, &u, &why) && why && u.absent_root);
    free(why);
    why = NULL;
    CHECK(!sh_unit_of(&b, folder, "asset/materials/no_such_skin", &env, &u, &why) && why && u.absent_root);
    free(why);
    why = NULL;
    CHECK(!sh_unit_of(&b, folder, "*", &env, &u, &why) && why && u.absent_root);
    free(why);
    sh_mb_free(&b);
    sh_mb_set_stock_ops(NULL);
}

static void test_registry_edits(const char *top)
{
    char folder[MAX_PATH * 2], dest[MAX_PATH * 2], *why = NULL;
    sh_mb_bundle b, out;
    sh_unit u, m;
    const char *manifests[2];
    size_t lens[2];
    src_ctx ctx;

    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\registry", top);
    _snprintf_s(dest, sizeof dest, _TRUNCATE, "%s\\registry_comp", top);
    write_pack(folder);
    mt_write(folder, "native\\generated\\decls\\entitydef\\ai\\conductor\\coop\\snapmap_default.decl",
             "{\n\tinherit = \"ai/base/conductor\";\n\tedit = {\n\t\taiTypeList = {\n\t\t\tnum = 3;\n"
             "\t\t\titem[0] = {\n\t\t\t\taiType = \"1\";\n\t\t\t\tentityDef = \"ai/demon/imp\";\n\t\t\t}\n"
             "\t\t\titem[1] = {\n\t\t\t\taiType = \"SPAWN_AI_TYPE_BARON 524288\";\n\t\t\t\tentityDef = \"mods/" SALT "/crate\";\n\t\t\t}\n"
             "\t\t\titem[2] = {\n\t\t\t\taiType = \"SPAWN_AI_TYPE_BARON 524289\";\n\t\t\t\tentityDef = \"mods/" SALT "/barrel\";\n\t\t\t}\n"
             "\t\t}\n\t}\n}\n");
    mt_write(folder, "decls\\snapaiscore\\crate_score.decl", "{ edit = { aiType = \"524288\"; } }");
    mt_write(folder, "decls\\snapaiencounter\\barrel_single.decl",
             "{ edit = { memberList = { num = 1; item[0] = { memberType = \"524289\"; } } } }");
    sh_mb_set_stock_ops(&g_conductor_ops);
    if (!build(folder, &b)) { sh_mb_set_stock_ops(NULL); return; }
    if (!b.edits) fprintf(stderr, "  pack edits: none (%s)\n", sh_mb_first_warning(&b) ? sh_mb_first_warning(&b) : "-");
    /* The pack carries both objects: both entries are its edits. */
    CHECK(b.edits && strstr(b.edits, "mods/" SALT "/crate") && strstr(b.edits, "mods/" SALT "/barrel"));
    if (unit(&b, folder, "mods/" SALT "/barrel_single", &u)) {
        CHECK(kept(&b, &u, "decls/snapaiencounter/barrel_single.decl") == 1);
        CHECK(kept(&b, &u, "entities/barrel.decl") == 1);
        CHECK(kept(&b, &u, "entities/crate.decl") == 0);
        CHECK(kept(&b, &u, "decls/snapaiscore/crate_score.decl") == 0);
        sh_unit_free(&u);
    }
    if (unit(&b, folder, "mods/" SALT "/crate_score", &u)) {
        CHECK(kept(&b, &u, "entities/crate.decl") == 0);
        sh_unit_free(&u);
    }
    if (unit(&b, folder, "mods/" SALT "/crate", &u) && unit(&b, folder, SH_UNIT_ROOT_SUPPORT, &m)) {
        /* The DOOM decl the mod adds its own names to is the support unit's; the crate keeps the decl the list ties
         * to its own type. */
        CHECK(kept(&b, &u, "native/" CONDUCTOR) == 0 && kept(&b, &m, "native/" CONDUCTOR) == 1);
        CHECK(kept(&b, &u, "decls/snapaiscore/crate_score.decl") == 1 && kept(&b, &m, "decls/snapaiscore/crate_score.decl") == 0);
        CHECK(kept(&b, &u, "decls/snapaiencounter/barrel_single.decl") == 0);
        CHECK(kept(&b, &m, "entities/crate.decl") == 0 && kept(&b, &m, "entities/barrel.decl") == 0 && !m.empty);
        /* A map that places the crate is given the crate's unit and the support unit: the list names the crate
         * alone. */
        manifests[0] = u.manifest;
        lens[0] = u.manifest_len;
        manifests[1] = m.manifest;
        lens[1] = m.manifest_len;
        ctx.folder = folder;
        ctx.swap_path = NULL;
        ctx.swap_file = NULL;
        memset(&out, 0, sizeof out);
        CHECK(sh_unit_compose(manifests, lens, 2, source_of, &ctx, SALT, "Composed", &g_game, dest, &out, &why));
        if (why) { fprintf(stderr, "compose: %s\n", why); free(why); why = NULL; }
        CHECK(out.edits && strstr(out.edits, "mods/" SALT "/crate") && !strstr(out.edits, "mods/" SALT "/barrel"));
        CHECK(out.edits && strstr(out.edits, "\"counts\":{\"set\":0,\"remove\":0,\"list\":1,"));
        if (out.edits && strstr(out.edits, "barrel")) fprintf(stderr, "  composed edits: %s\n", out.edits);
        sh_mb_free(&out);
        sh_unit_free(&u);
        sh_unit_free(&m);
    }
    if (unit(&b, folder, "mods/" SALT "/barrel", &u)) {
        CHECK(kept(&b, &u, "decls/snapaiscore/crate_score.decl") == 0);
        CHECK(kept(&b, &u, "decls/snapaiencounter/barrel_single.decl") == 1);
        sh_unit_free(&u);
    }
    sh_mb_free(&b);
    sh_mb_set_stock_ops(NULL);
}

static void test_af_contacts(const char *top)
{
    char folder[MAX_PATH * 2];
    sh_mb_bundle b;
    sh_unit u;
    const char *roots[] = {"crate", "crate_row", "barrel"};
    size_t i;
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\af_contacts", top);
    write_pack(folder);
    mt_write(folder, "entities\\crate.decl", "{ edit = { afProperties = { "
             "articulatedFigure = \"decls/articulatedfigure/rig\"; } } }");
    mt_write(folder, "decls\\articulatedfigure\\rig.decl", "{ body \"jaw\" { "
             "model custom( \"collision/rig/contact.lwo\", (0,0,0), (0,0,0) ) } }");
    put_binary(folder, "collision\\rig\\contact.bcm", NULL, 100, 1);
    put_binary(folder, "collision\\spare\\contact.bcm", NULL, 100, 2);
    if (!build(folder, &b)) return;
    for (i = 0; i < sizeof roots/sizeof *roots; i++) {
        char root[128];
        _snprintf_s(root, sizeof root, _TRUNCATE, "mods/" SALT "/%s", roots[i]);
        if (unit(&b, folder, root, &u)) {
            CHECK(kept(&b, &u, "decls/articulatedfigure/rig.decl") == (i < 2));
            CHECK(kept(&b, &u, "collision/rig/contact.bcm") == (i < 2));
            CHECK(kept(&b, &u, "collision/spare/contact.bcm") == 0);
            sh_unit_free(&u);
        }
    }
    sh_mb_free(&b);
}

static void test_boards(const char *top)
{
    char folder[MAX_PATH * 2];
    sh_mb_bundle b;
    sh_unit u;

    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\boards", top);
    write_modjson(folder);
    add_object(folder, "crate", 200,
               "landpagefile \"mods/" SALT "/board\"\nvirtualmapping { 0.25, 0.25, 0.0, 0.0 }\n");
    add_object(folder, "barrel", 300,
               "landpagefile \"mods/" SALT "/board\"\nvirtualmapping { 0.25, 0.25, 0.25, 0.25 }\n");
    add_object(folder, "lever", 400, "landpagefile \"mods/" SALT "/board\"\n");
    put_binary(folder, "virtual-textures\\board_sq1.mega2", NULL, 100, 1);
    put_binary(folder, "virtual-textures\\board_sq6.mega2", NULL, 100, 2);
    put_binary(folder, "virtual-textures\\board_sq11.mega2", NULL, 100, 3);
    if (!build(folder, &b)) return;
    if (unit(&b, folder, "mods/" SALT "/crate", &u)) {
        CHECK(kept(&b, &u, "virtual-textures/board_sq1.mega2") == 1);
        CHECK(kept(&b, &u, "virtual-textures/board_sq6.mega2") == 0);
        CHECK(kept(&b, &u, "virtual-textures/board_sq11.mega2") == 0);
        sh_unit_free(&u);
    }
    /* D-A29: an object drawing from square 6 alone keeps square 1 too, the only source of the family's coarsest
     * page when it has no _q members; no other square comes with it. */
    if (unit(&b, folder, "mods/" SALT "/barrel", &u)) {
        CHECK(kept(&b, &u, "virtual-textures/board_sq1.mega2") == 1);
        CHECK(kept(&b, &u, "virtual-textures/board_sq6.mega2") == 1);
        CHECK(kept(&b, &u, "virtual-textures/board_sq11.mega2") == 0);
        sh_unit_free(&u);
    }
    if (unit(&b, folder, "mods/" SALT "/lever", &u)) {
        CHECK(kept(&b, &u, "virtual-textures/board_sq1.mega2") == 1);
        CHECK(kept(&b, &u, "virtual-textures/board_sq6.mega2") == 1);
        CHECK(kept(&b, &u, "virtual-textures/board_sq11.mega2") == 1);
        sh_unit_free(&u);
    }
    sh_mb_free(&b);
}

static void test_scripts(const char *top)
{
    char folder[MAX_PATH * 2], script_hash[65] = "", map_hash[65] = "";
    sh_mb_bundle b;
    sh_unit u;

    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\scripts", top);
    write_pack(folder);
    mt_write(folder, "mod.json", "{\"name\":\"Crates and barrels\"}");
    mt_write(folder, "editor\\strings\\en.json", "{\"crate_name\":\"Crate\",\"barrel_name\":\"Barrel\"}");
    mt_write(folder, "editor\\settings.json", "{\"settings\":{"
             "\"night\":{\"scope\":\"map\",\"title\":\"night_title\",\"default\":true},"
             "\"personal\":{\"scope\":\"editor\",\"title\":\"mine\"}}}");
    mt_write(folder, "scripts\\crate.lua", "api = 1\nlocal crate_lib = require(\"crate_lib\")\nlocal spec = { attacks = \"crate_attacks\", graph = \"crate-graph\" }\nlocal attacks = require(spec.attacks)\nlocal graph = require(spec.graph)\n-- \"crate_notes\" is named only in this comment\nowns(\"entities/crate\")\n");
    mt_write(folder, "scripts\\lib\\crate_lib.lua", "local extra = \"materials/crate_extra\"\nreturn extra\n");
    /* a module the script requires by a name it passes on, with any character require takes (a name of
     * scripts\lib is [A-Za-z0-9_-]) */
    mt_write(folder, "scripts\\lib\\crate_attacks.lua", "return {}\n");
    mt_write(folder, "scripts\\lib\\crate-graph.lua", "return {}\n");
    mt_write(folder, "scripts\\lib\\crate_notes.lua", "return {}\n");
    mt_write(folder, "materials\\crate_extra.decl", "{\n}\n");
    if (!build(folder, &b)) return;
    /* The mod's map setting defaults are the support unit's, whatever scripts it has. */
    if (unit(&b, folder, SH_UNIT_ROOT_SUPPORT, &u)) {
        CHECK(strstr(u.manifest, "\"mapSettingDefaults\":{\"night\":true}") && !strstr(u.manifest, "personal") &&
              !strstr(u.manifest, "night_title") && !u.empty && u.files == 0);
        CHECK(kept(&b, &u, "scripts/crate.lua") == 0);   /* the script names the crate: it is the crate's */
        memcpy(map_hash, u.hash, sizeof map_hash);
        sh_unit_free(&u);
    }
    if (unit(&b, folder, "mods/" SALT "/crate", &u)) {
        CHECK(!strstr(u.manifest, "mapSettingDefaults") && !strstr(u.manifest, "personal") && !strstr(u.manifest, "night_title"));
        memcpy(script_hash, u.hash, sizeof script_hash);
        CHECK(kept(&b, &u, "scripts/crate.lua") == 1);
        CHECK(kept(&b, &u, "scripts/lib/crate_lib.lua") == 1);
        CHECK(kept(&b, &u, "materials/crate_extra.decl") == 1);
        CHECK(kept(&b, &u, "scripts/lib/crate_attacks.lua") == 1);
        CHECK(kept(&b, &u, "scripts/lib/crate-graph.lua") == 1);
        CHECK(kept(&b, &u, "scripts/lib/crate_notes.lua") == 0);   /* a comment loads nothing */
        sh_unit_free(&u);
    }
    if (unit(&b, folder, "mods/" SALT "/barrel", &u)) {
        CHECK(!strstr(u.manifest, "mapSettingDefaults"));
        CHECK(kept(&b, &u, "scripts/crate.lua") == 0);
        CHECK(kept(&b, &u, "scripts/lib/crate_lib.lua") == 0);
        CHECK(kept(&b, &u, "scripts/lib/crate_attacks.lua") == 0);
        CHECK(kept(&b, &u, "materials/crate_extra.decl") == 0);
        sh_unit_free(&u);
    }
    sh_mb_free(&b);
    mt_write(folder, "editor\\settings.json", "{\"settings\":{\"night\":{\"scope\":\"map\",\"title\":\"night_title\",\"default\":true},"
             "\"personal\":{\"scope\":\"editor\",\"title\":\"another_title\",\"default\":true}}}");
    if (build(folder, &b)) {
        CHECK(unit(&b, folder, "mods/" SALT "/crate", &u) && !strcmp(script_hash, u.hash));
        sh_unit_free(&u);
        CHECK(unit(&b, folder, SH_UNIT_ROOT_SUPPORT, &u) && !strcmp(map_hash, u.hash));
        sh_unit_free(&u);
    }
    sh_mb_free(&b);
    /* A default changes: the map unit is another one, and the crate's is the same. */
    mt_write(folder, "editor\\settings.json", "{\"settings\":{\"night\":{\"scope\":\"map\",\"title\":\"night_title\",\"default\":false}}}");
    if (build(folder, &b)) {
        CHECK(unit(&b, folder, "mods/" SALT "/crate", &u) && !strcmp(script_hash, u.hash));
        sh_unit_free(&u);
        CHECK(unit(&b, folder, SH_UNIT_ROOT_SUPPORT, &u) && strcmp(map_hash, u.hash));
        sh_unit_free(&u);
    }
    sh_mb_free(&b);
}

static void test_mod_share(const char *top)
{
    char folder[MAX_PATH * 2];
    sh_mb_bundle b;
    sh_unit u;

    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\share", top);
    write_pack(folder);
    if (!build(folder, &b)) return;
    if (unit(&b, folder, "mods/" SALT "/crate", &u)) {
        CHECK(strstr(u.manifest, "crate_name") != NULL);
        CHECK(!strstr(u.manifest, "barrel_name") && !strstr(u.manifest, "lever_name"));
        CHECK(!strstr(u.manifest, "description") && !strstr(u.manifest, "Crates and barrels") && !strstr(u.manifest, "\"name\":\"Crates"));
        sh_unit_free(&u);
    }
    sh_mb_free(&b);

    /* D-A16: an author's "version" (or any key nothing serves) is never part of a unit, so bumping it keeps the
     * unit's hash. */
    {
        char hash1[SH_MB_HASH_HEX + 1] = "", hash2[SH_MB_HASH_HEX + 1] = "";
        _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\share_version", top);
        write_pack(folder);
        mt_write(folder, "mod.json",
                 "{\n  \"name\": \"Crates and barrels\",\n  \"version\": \"1.0\",\n  \"notes\": {\"a\": 1},\n"
                 "  \"strings\": { \"en\": { \"crate_name\": \"Crate\", \"barrel_name\": \"Barrel\" } }\n}\n");
        if (build(folder, &b)) {
            if (unit(&b, folder, "mods/" SALT "/crate", &u)) {
                CHECK(!strstr(u.manifest, "version") && !strstr(u.manifest, "notes"));
                memcpy(hash1, u.hash, sizeof hash1);
                sh_unit_free(&u);
            }
            sh_mb_free(&b);
        }
        mt_write(folder, "mod.json",
                 "{\n  \"name\": \"Crates and barrels\",\n  \"version\": \"2.7\",\n  \"notes\": {\"b\": 2},\n"
                 "  \"strings\": { \"en\": { \"crate_name\": \"Crate\", \"barrel_name\": \"Barrel\" } }\n}\n");
        if (build(folder, &b)) {
            if (unit(&b, folder, "mods/" SALT "/crate", &u)) {
                memcpy(hash2, u.hash, sizeof hash2);
                sh_unit_free(&u);
            }
            sh_mb_free(&b);
        }
        CHECK(hash1[0] && !strcmp(hash1, hash2));
    }
}

static int keep_at(const sh_mb_bundle *b, const unsigned char *keep, const char *path)
{
    size_t i;
    for (i = 0; i < b->file_count; i++)
        if (!_stricmp(b->files[i].path, path)) return keep && keep[i] ? 1 : 0;
    fprintf(stderr, "no file %s in the build\n", path);
    failures++;
    return -1;
}

/* A closure reads a file once. What its bytes say is kept beside the build (.build\refs.cache), so a unit made
 * again, in this process or the next, reads nothing (a kept file another program holds shut still gives the same
 * unit) while a file that changed is still found out; a file of pixels is never read for names; and the view of a
 * set of roots is exactly the files their units and the map unit keep. */
static void test_refs_and_view(const char *top)
{
    char folder[MAX_PATH * 2], bare[MAX_PATH * 2], cache[MAX_PATH * 2], mesh[MAX_PATH * 2], hash[SH_MB_HASH_HEX + 1];
    sh_mb_bundle b, nb;
    sh_unit u, row, map;
    sh_unit_env env = make_env();
    unsigned char *keep = NULL;
    char *why = NULL, *cause = NULL;
    const char *roots[2];
    HANDLE held;
    size_t i;
    printf("-- refs and the view: a file is read once, a changed file is found out, the view is the union of the units\n");
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\refs", top);
    _snprintf_s(cache, sizeof cache, _TRUNCATE, "%s\\.build\\refs.cache", folder);
    _snprintf_s(mesh, sizeof mesh, _TRUNCATE, "%s\\meshes\\models\\crate.bmodel", folder);
    write_pack(folder);
    /* pixels spell no name: the crate's image holds the barrel's skin's name, and brings nothing */
    put_binary(folder, "images\\crate_d.bimage", "mods/" SALT "/barrel_skin", 200, 3);
    if (!build(folder, &b)) return;
    CHECK(sh_mb_write(&b, folder, &cause));
    free(cause);
    sh_unit_forget();
    CHECK(!mt_exists(cache));
    if (!unit(&b, folder, "mods/" SALT "/crate", &u)) { sh_mb_free(&b); return; }
    CHECK(kept(&b, &u, "images/crate_d.bimage") == 1 && kept(&b, &u, "materials/crate_skin.decl") == 1);
    CHECK(kept(&b, &u, "materials/barrel_skin.decl") == 0 && kept(&b, &u, "images/barrel_d.bimage") == 0);
    strcpy_s(hash, sizeof hash, u.hash);
    sh_unit_free(&u);
    CHECK(mt_exists(cache));

    /* again, with the mesh held shut: in this process, then with no graph in memory */
    held = CreateFileA(mesh, GENERIC_READ, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(held != INVALID_HANDLE_VALUE);
    CHECK(unit(&b, folder, "mods/" SALT "/crate", &u) && !strcmp(u.hash, hash));
    sh_unit_free(&u);
    sh_unit_forget();
    CHECK(unit(&b, folder, "mods/" SALT "/crate", &u) && !strcmp(u.hash, hash));
    sh_unit_free(&u);
    /* the view too */
    roots[0] = "mods/" SALT "/crate";
    roots[1] = "mods/" SALT "/nothing";   /* a name the mod does not have adds nothing */
    sh_unit_forget();
    CHECK(sh_unit_view(&b, folder, roots, 2, &keep, &why) && keep);
    free(why);
    if (keep && unit(&b, folder, "mods/" SALT "/crate", &u) && unit(&b, folder, SH_UNIT_ROOT_MAP, &map)) {
        size_t differ = 0;
        for (i = 0; i < b.file_count; i++) differ += (keep[i] != 0) != ((u.keep[i] | map.keep[i]) != 0);
        CHECK(differ == 0);
        CHECK(keep_at(&b, keep, "entities/crate.decl") == 1 && keep_at(&b, keep, "meshes/models/crate.bmodel") == 1);
        CHECK(keep_at(&b, keep, "entities/barrel.decl") == 0 && keep_at(&b, keep, "images/barrel_d.bimage") == 0);
        sh_unit_free(&u);
        sh_unit_free(&map);
    }
    free(keep);
    keep = NULL;
    /* with no cache the mesh has to be read, and cannot be */
    sh_unit_forget();
    CHECK(DeleteFileA(cache));
    CHECK(!sh_unit_of(&b, folder, "mods/" SALT "/crate", &env, &u, &why) && why && strstr(why, "could not be read"));
    free(why);
    why = NULL;
    CHECK(!sh_unit_view(&b, folder, roots, 1, &keep, &why) && !keep && why && strstr(why, "could not be read"));
    free(why);
    why = NULL;
    CloseHandle(held);

    /* a Refresh's warm leaves the cache whole: both objects' units and the view then read nothing */
    sh_unit_forget();
    sh_unit_warm(&b, folder);
    CHECK(mt_exists(cache));
    sh_unit_forget();
    held = CreateFileA(mesh, GENERIC_READ, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    roots[1] = "mods/" SALT "/barrel_row";
    CHECK(sh_unit_view(&b, folder, roots, 2, &keep, &why) && keep);
    free(why);
    why = NULL;
    if (keep && unit(&b, folder, "mods/" SALT "/crate", &u) && unit(&b, folder, "mods/" SALT "/barrel_row", &row) &&
        unit(&b, folder, SH_UNIT_ROOT_MAP, &map)) {
        size_t differ = 0;
        for (i = 0; i < b.file_count; i++) differ += (keep[i] != 0) != ((u.keep[i] | row.keep[i] | map.keep[i]) != 0);
        CHECK(differ == 0 && !strcmp(u.hash, hash));
        CHECK(keep_at(&b, keep, "entities/barrel.decl") == 1 && keep_at(&b, keep, "materials/barrel_skin.decl") == 1);
        sh_unit_free(&u);
        sh_unit_free(&row);
        sh_unit_free(&map);
    }
    free(keep);
    keep = NULL;
    CloseHandle(held);

    /* a kept file changed since the build, its size the same: a unit says so; the view is still the build's */
    Sleep(30);
    put_binary(folder, "meshes\\models\\crate.bmodel", "mods/" SALT "/crate_skin", 200, 2);
    CHECK(!sh_unit_of(&b, folder, "mods/" SALT "/crate", &env, &u, &why) && why && strstr(why, "changed since the mod was built"));
    free(why);
    why = NULL;
    CHECK(sh_unit_view(&b, folder, roots, 1, &keep, &why) && keep && keep_at(&b, keep, "meshes/models/crate.bmodel") == 1);
    free(why);
    free(keep);
    sh_mb_free(&b);

    /* a folder whose build was never saved keeps its refs in memory alone */
    _snprintf_s(bare, sizeof bare, _TRUNCATE, "%s\\refs_bare", top);
    write_pack(bare);
    if (build(bare, &nb)) {
        char dot[MAX_PATH * 2];
        _snprintf_s(dot, sizeof dot, _TRUNCATE, "%s\\.build", bare);
        CHECK(unit(&nb, bare, "mods/" SALT "/crate", &u));
        sh_unit_free(&u);
        CHECK(!mt_exists(dot));
        sh_mb_free(&nb);
    }
    sh_unit_forget();
}

static char *source_of(void *ctx, const char *path)
{
    const src_ctx *c = (const src_ctx *)ctx;
    char buf[MAX_PATH * 2], *p;
    if (c->swap_path && !_stricmp(path, c->swap_path)) _snprintf_s(buf, sizeof buf, _TRUNCATE, "%s", c->swap_file);
    else _snprintf_s(buf, sizeof buf, _TRUNCATE, "%s\\%s", c->folder, path);
    for (p = buf; *p; p++) if (*p == '/') *p = '\\';
    return _strdup(buf);
}

static void test_compose(const char *top)
{
    char folder[MAX_PATH * 2], dest[MAX_PATH * 2], bad[MAX_PATH * 2], other[MAX_PATH * 2], *why = NULL;
    sh_mb_bundle b, out, back;
    sh_unit u;
    const char *manifests[1];
    size_t lens[1], i;
    src_ctx ctx;

    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\comp_src", top);
    _snprintf_s(dest, sizeof dest, _TRUNCATE, "%s\\comp_dest", top);
    _snprintf_s(bad, sizeof bad, _TRUNCATE, "%s\\comp_bad", top);
    _snprintf_s(other, sizeof other, _TRUNCATE, "%s\\other.bin", top);
    write_pack(folder);
    if (!build(folder, &b)) return;
    if (!unit(&b, folder, "mods/" SALT "/crate", &u)) { sh_mb_free(&b); return; }
    manifests[0] = u.manifest;
    lens[0] = u.manifest_len;
    ctx.folder = folder;
    ctx.swap_path = NULL;
    ctx.swap_file = NULL;

    memset(&out, 0, sizeof out);
    CHECK(sh_unit_compose(manifests, lens, 1, source_of, &ctx, SALT, "Composed", &g_game, dest, &out, &why));
    if (why) { fprintf(stderr, "compose: %s\n", why); free(why); why = NULL; }
    CHECK(out.units_of_count == 1 && out.units_of && !strcmp(out.units_of[0], u.hash));
    CHECK(out.file_count == u.files);
    for (i = 0; i < b.file_count; i++)
        if (u.keep[i] && !b.files[i].stock && !b.files[i].absent) {
            size_t j;
            int have = 0;
            for (j = 0; j < out.file_count; j++) have |= !_stricmp(out.files[j].path, b.files[i].path);
            if (!have) { fprintf(stderr, "composed build lacks %s\n", b.files[i].path); failures++; }
        }
    memset(&back, 0, sizeof back);
    CHECK(sh_mb_load_folder(dest, &back));
    CHECK(back.units_of_count == 1 && back.units_of && !strcmp(back.units_of[0], u.hash));
    sh_mb_free(&back);
    sh_mb_free(&out);

    /* an existing folder is never written into */
    memset(&out, 0, sizeof out);
    CHECK(!sh_unit_compose(manifests, lens, 1, source_of, &ctx, SALT, "Composed", &g_game, dest, &out, &why) && why);
    free(why);
    why = NULL;
    CHECK(mt_has(dest, "mod.json"));

    /* a source that hands other bytes fails, with a reason, and leaves no folder */
    mt_write(top, "other.bin", "not the crate's image");
    ctx.swap_path = "images/crate_d.bimage";
    ctx.swap_file = other;
    memset(&out, 0, sizeof out);
    CHECK(!sh_unit_compose(manifests, lens, 1, source_of, &ctx, SALT, "Composed", &g_game, bad, &out, &why));
    CHECK(why && why[0]);
    free(why);
    CHECK(!mt_exists(bad));

    /* N32: two units carrying one path with other bytes compose; the first in object order keeps the path, with one
     * log line */
    {
        char clash[MAX_PATH * 2], *second, *at, have[SH_MB_HASH_HEX + 1], want[SH_MB_HASH_HEX + 1];
        const char *two[2];
        size_t two_lens[2], k;
        unsigned long long size = 0;
        int done = 0;
        _snprintf_s(clash, sizeof clash, _TRUNCATE, "%s\\comp_clash", top);
        ctx.swap_path = NULL;
        second = (char *)malloc(u.manifest_len + 1);
        CHECK(second != NULL);
        if (second) {
            memcpy(second, u.manifest, u.manifest_len);
            second[u.manifest_len] = 0;
            /* the image's SHA-256 in the second manifest becomes another file's */
            at = strstr(second, "\"path\":\"images/crate_d.bimage\",\"sha256\":\"");
            CHECK(at != NULL);
            if (at) {
                at += strlen("\"path\":\"images/crate_d.bimage\",\"sha256\":\"");
                memcpy(want, at, SH_MB_HASH_HEX);
                want[SH_MB_HASH_HEX] = 0;
                for (k = 0; k < SH_MB_HASH_HEX; k++) at[k] = 'f';
                two[0] = u.manifest; two[1] = second;
                two_lens[0] = u.manifest_len; two_lens[1] = u.manifest_len;
                memset(&out, 0, sizeof out);
                g_last_log[0] = 0;
                done = sh_unit_compose(two, two_lens, 2, source_of, &ctx, SALT, "Composed", &g_game, clash, &out, &why);
                if (why) { fprintf(stderr, "clash compose: %s\n", why); free(why); why = NULL; }
                CHECK(done);
                CHECK(strstr(g_last_log, "two objects of this mod carry images/crate_d.bimage with other bytes; the first "
                                         "object's file is kept") != NULL);
                {
                    char path[MAX_PATH * 2];
                    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\images\\crate_d.bimage", clash);
                    CHECK(sh_mb_sha256_file(path, &size, have) && !strcmp(have, want));
                }
                if (done) sh_mb_free(&out);
            }
            free(second);
        }
    }
    sh_unit_free(&u);
    sh_mb_free(&b);
}

static void test_store(const char *top)
{
    char folder[MAX_PATH * 2], root[MAX_PATH * 2], path[MAX_PATH * 2], *why = NULL;
    sh_mb_bundle b;
    sh_unit u;

    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\store_src", top);
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\content", top);
    write_pack(folder);
    if (!build(folder, &b)) return;
    if (unit(&b, folder, "mods/" SALT "/crate", &u)) {
        unsigned char *bytes;
        size_t len = 0;
        CHECK(sh_unit_store(&u, root, &why));
        free(why);
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\units\\%s.json", root, u.hash);
        bytes = sh_mb_read_file(path, (size_t)-1, &len);
        CHECK(bytes && len == u.manifest_len && !memcmp(bytes, u.manifest, len));
        free(bytes);
        why = NULL;
        CHECK(sh_unit_store(&u, root, &why));
        free(why);
        sh_unit_free(&u);
    }
    sh_mb_free(&b);
}

static int view_keeps(const sh_mb_bundle *b, const unsigned char *keep, const char *path)
{
    size_t i;
    for (i = 0; i < b->file_count; i++)
        if (!_stricmp(b->files[i].path, path)) return keep && keep[i] ? 1 : 0;
    fprintf(stderr, "no file %s in the build\n", path);
    failures++;
    return -1;
}

static void test_automatic_support(const char *top)
{
    char folder[MAX_PATH * 2], *why = NULL;
    const char *roots[] = { "mods/" SALT "/crate", "support" };
    sh_mb_bundle b;
    sh_unit u;
    unsigned char *keep = NULL;

    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\maprules", top);
    write_pack(folder);
    /* the conductor's DOOM entry changed: no addition of the mod's own names */
    mt_write(folder, CONDUCTOR_NATIVE,
             "{\n\tinherit = \"ai/base/conductor\";\n\tedit = {\n\t\taiTypeList = {\n\t\t\tnum = 1;\n"
             "\t\t\titem[0] = {\n\t\t\t\taiType = \"2\";\n\t\t\t\tentityDef = \"ai/demon/imp\";\n\t\t\t}\n\t\t}\n\t}\n}\n");
    mt_write(folder, "scripts\\barrel_ai.lua", "api = 1\nrequire(\"enemy\").bind(\"barrel\", {})\n");   /* an asset call */
    mt_write(folder, "scripts\\owner.lua", "api = 1\nowns(\"crate\")\n");                                    /* owns() */
    mt_write(folder, "scripts\\global.lua", "api = 1\nlocal t = \"crate\"\n");                               /* spells it only */
    sh_mb_set_stock_ops(&g_conductor_ops);
    if (!build(folder, &b)) { sh_mb_set_stock_ops(NULL); return; }
    CHECK(sh_mb_placeable(&b) && !b.scope_rule && b.scope_support > 0);
    CHECK(b.edits && strstr(b.edits, "\"rule\":\"support\"") && !strstr(b.edits, "\"rule\":1"));
    if (unit(&b, folder, SH_UNIT_ROOT_SUPPORT, &u)) {
        CHECK(kept(&b, &u, "native/" CONDUCTOR) == 1 && kept(&b, &u, "scripts/global.lua") == 1);
        /* global.lua reaches the crate it spells (it may spawn it), so the crate's own script comes along; the
         * barrel's does not */
        CHECK(kept(&b, &u, "scripts/barrel_ai.lua") == 0);
        sh_unit_free(&u);
    }
    if (unit(&b, folder, "mods/" SALT "/barrel", &u)) {
        CHECK(kept(&b, &u, "scripts/barrel_ai.lua") == 1 && kept(&b, &u, "scripts/owner.lua") == 0);
        sh_unit_free(&u);
    }
    if (unit(&b, folder, "mods/" SALT "/crate", &u)) {
        CHECK(kept(&b, &u, "scripts/owner.lua") == 1 && kept(&b, &u, "scripts/global.lua") == 0 && kept(&b, &u, "scripts/barrel_ai.lua") == 0);
        sh_unit_free(&u);
    }
    {
        int seen = 0;
        CHECK(sh_unit_unowned_scripts(&b, folder, NULL, NULL) == -1);
        CHECK(sh_unit_unowned_scripts(&b, folder, NULL, &seen) == -1);
    }
    CHECK(sh_unit_view(&b, folder, roots, 2, &keep, &why));
    if (keep) {
        CHECK(view_keeps(&b, keep, "native/" CONDUCTOR) && view_keeps(&b, keep, "scripts/global.lua"));
        CHECK(!view_keeps(&b, keep, "scripts/barrel_ai.lua"));
        free(keep);
        keep = NULL;
    }
    CHECK(sh_unit_view(&b, folder, NULL, 0, &keep, &why));
    if (keep) {
        for (size_t k = 0; k < b.file_count; k++) CHECK(!keep[k]);
        free(keep);
        keep = NULL;
    }
    CHECK(sh_unit_rules_off(&b, folder, 0, &keep, &why));
    if (keep) {
        for (size_t k = 0; k < b.file_count; k++) CHECK(!keep[k]);
        free(keep);
    }
    free(why);
    sh_mb_free(&b);
    sh_mb_set_stock_ops(NULL);
}

static void count_path(void *context, const char *path)
{
    if (!strcmp(path, "scripts/global.lua")) ++*(int *)context;
    else *(int *)context += 100;
}

static void test_unowned_scripts(const char *top)
{
    char folder[MAX_PATH * 2];
    sh_mb_bundle b;
    int seen = 0;
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\maprules", top);
    sh_mb_set_stock_ops(&g_conductor_ops);
    if (build(folder, &b)) {
        CHECK(sh_unit_unowned_scripts(&b, folder, count_path, &seen) == 1 && seen == 1);
        sh_mb_free(&b);
    }
    sh_mb_set_stock_ops(NULL);
}

/* T6: the Workshop's release unit of a mod is the same from the author's folder in mods\ and from the release folder
 * materialized from it (hard links to the cache, a real mod.json, .build\): one hash names one release anywhere. */
static void test_release(const char *top)
{
    char folder[MAX_PATH * 2], cache[MAX_PATH * 2], dest[MAX_PATH * 2], path[MAX_PATH * 2], *why = NULL, *text;
    sh_mb_bundle b, out;
    sh_unit u, again, obj;
    sh_unit_env env = make_env();
    src_ctx ctx;
    size_t i, len = 0, plain = 0;
    memset(&ctx, 0, sizeof ctx);
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\rel_author", top);
    _snprintf_s(cache, sizeof cache, _TRUNCATE, "%s\\rel_cache", top);
    _snprintf_s(dest, sizeof dest, _TRUNCATE, "%s\\rel_workshop\\" SALT "\\r-0123456789abcdef", top);
    add_object(folder, "crate", 200, NULL);
    add_object(folder, "barrel", 3000, NULL);
    mt_write(folder, "mod.json",
             "{\n  \"name\": \"Crates and barrels\",\n  \"description\": \"Props.\",\n  \"tags\": [\"Props\", \"Sound FX\", \"props\"],\n  \"author\": \"tester\",\n"
             "  \"renamed\": { \"entities/old_crate\": \"entities/crate\" },\n"
             "  \"snapmap-plus\": { \"format\": 2, \"salt\": \"" SALT "\" }\n}\n");
    mt_write(folder, "editor\\tiles.json", "{\"tiles\":{\"named_crate\":{\"entity\":\"entities/crate\","
             "\"title\":\"crate_name\",\"description\":\"crate_desc\"}}}");
    mt_write(folder, "editor\\strings.json", "{\"crate_name\":\"Crate\",\"crate_desc\":\"A supply crate.\"}");
    if (!build(folder, &b)) return;
    CHECK(sh_unit_release(&b, folder, &env, &u, &why));
    if (why) { fprintf(stderr, "release: %s\n", why); free(why); why = NULL; }
    if (!u.manifest) { sh_mb_free(&b); return; }
    CHECK(u.kind == SH_UNIT_RELEASE && !strcmp(u.root, SALT));
    CHECK(strstr(u.manifest, "\"root\":{\"kind\":\"release\",\"name\":\"" SALT "\"}") != NULL);
    /* the whole mod.json but the block: presentation keys and the author's renames travel */
    CHECK(strstr(u.manifest, "\"tags\":[\"props\",\"sound-fx\"]"));
    CHECK(strstr(u.manifest, "\"name\":\"Crates and barrels\"") && strstr(u.manifest, "\"description\":\"Props.\"") &&
          strstr(u.manifest, "\"renamed\":{\"entities/old_crate\":\"entities/crate\"}") && strstr(u.manifest, "\"author\":\"tester\""));
    CHECK(!strstr(u.manifest, "\"snapmap-plus\"") && !strstr(u.manifest, "\"salt\""));
    /* every file of the build: more than any one object's unit */
    for (i = 0; i < b.file_count; i++) if (!b.files[i].stock && !b.files[i].absent) plain++;
    CHECK(u.files == plain && u.files >= 10);
    CHECK(unit(&b, folder, "mods/" SALT "/crate", &obj) && obj.files < u.files);
    sh_unit_free(&obj);
    /* not a release: refused */
    memset(&out, 0, sizeof out);
    CHECK(unit(&b, folder, "mods/" SALT "/crate", &obj));
    CHECK(!sh_unit_materialize_release(obj.manifest, obj.manifest_len, source_of, &ctx, &g_game, dest, &out, &why) && why);
    free(why); why = NULL;
    sh_unit_free(&obj);

    /* the cache: every file by its own path, as content\files would hold it by hash */
    for (i = 0; i < b.file_count; i++) {
        unsigned char *bytes;
        char *from, *q;
        size_t n = 0;
        if (b.files[i].stock || b.files[i].absent) continue;
        from = sh_mb_payload_path(folder, b.files[i].path);
        bytes = from ? sh_mb_read_file(from, 1u << 26, &n) : NULL;
        free(from);
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\%s", cache, b.files[i].path);
        for (q = path; *q; q++) if (*q == '/') *q = '\\';
        mt_mkdirs_for(path);
        if (bytes) { FILE *f = NULL; if (!fopen_s(&f, path, "wb") && f) { fwrite(bytes, 1, n, f); fclose(f); } }
        free(bytes);
    }
    ctx.folder = cache;
    ctx.swap_path = NULL;
    ctx.swap_file = NULL;
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\rel_workshop\\" SALT, top);
    mt_mkdirs_for(dest);
    memset(&out, 0, sizeof out);
    CHECK(sh_unit_materialize_release(u.manifest, u.manifest_len, source_of, &ctx, &g_game, dest, &out, &why));
    if (why) { fprintf(stderr, "materialize: %s\n", why); free(why); why = NULL; }
    CHECK(!strcmp(out.id, SALT) && !out.errors);
    {
        sh_mb_bundle loaded;
        CHECK(sh_mb_load_folder(dest, &loaded) && loaded.validated && !strcmp(out.hash, loaded.hash));
        CHECK(loaded.extra && strstr(loaded.extra, "A supply crate.") && strstr(loaded.extra, "named_crate"));
        sh_mb_free(&loaded);
    }
    /* a real mod.json with the release's salt in the block; the carried files are read-only links */
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\mod.json", dest);
    text = (char *)sh_mb_read_file(path, 1u << 20, &len);
    CHECK(text && strstr(text, "\"salt\":\"" SALT "\"") && strstr(text, "\"name\":\"Crates and barrels\"") &&
          strstr(text, "\"renamed\""));
    free(text);
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\entities\\crate.decl", dest);
    CHECK((GetFileAttributesA(path) & FILE_ATTRIBUTE_READONLY) != 0);
    {
        BY_HANDLE_FILE_INFORMATION info;
        HANDLE h = CreateFileA(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
        CHECK(h != INVALID_HANDLE_VALUE && GetFileInformationByHandle(h, &info) && info.nNumberOfLinks == 2);
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\.build", dest);
    CHECK(GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES);
    /* T6: the release folder's own build gives the author's release unit */
    CHECK(sh_unit_release(&out, dest, &env, &again, &why));
    if (why) { fprintf(stderr, "release again: %s\n", why); free(why); why = NULL; }
    CHECK(again.manifest && !strcmp(again.hash, u.hash));
    if (again.manifest && strcmp(again.hash, u.hash))
        fprintf(stderr, "author:   %s\nworkshop: %s\n", u.manifest, again.manifest);
    sh_unit_free(&again);
    /* and its objects' units are the author's: a map placing one serves the same bytes from either folder */
    {
        sh_unit a1, a2;
        CHECK(unit(&b, folder, "mods/" SALT "/barrel", &a1) && unit(&out, dest, "mods/" SALT "/barrel", &a2) &&
              !strcmp(a1.hash, a2.hash));
        sh_unit_free(&a1);
        sh_unit_free(&a2);
    }
    /* a folder already there is never written into */
    {
        sh_mb_bundle twice;
        memset(&twice, 0, sizeof twice);
        CHECK(!sh_unit_materialize_release(u.manifest, u.manifest_len, source_of, &ctx, &g_game, dest, &twice, &why) && why);
        free(why); why = NULL;
    }
    /* failed uw_compose cleanup (uw_rmtree) must not strip FILE_ATTRIBUTE_READONLY from shared hardlinked source blobs */
    {
        char ro_src[MAX_PATH * 2], ro_dest[MAX_PATH * 2], *bad_m = NULL;
        sh_mb_bundle fail_out;
        DWORD attrs;
        _snprintf_s(ro_src, sizeof ro_src, _TRUNCATE, "%s\\images\\crate_d.bimage", folder);
        _snprintf_s(ro_dest, sizeof ro_dest, _TRUNCATE, "%s\\ro_fail_dest", top);
        SetFileAttributesA(ro_src, FILE_ATTRIBUTE_READONLY);
        /* Corrupt one expected SHA so uw_compose hardlinks files, fails verification, and calls uw_rmtree. */
        bad_m = (char *)malloc(u.manifest_len + 1);
        if (bad_m) {
            char *at;
            memcpy(bad_m, u.manifest, u.manifest_len + 1);
            at = strstr(bad_m, "\"path\":\"entities/crate.decl\",\"sha256\":\"");
            if (at) {
                at += strlen("\"path\":\"entities/crate.decl\",\"sha256\":\"");
                at[0] = at[0] == '0' ? '1' : '0';
                memset(&fail_out, 0, sizeof fail_out);
                CHECK(!sh_unit_materialize_release(bad_m, u.manifest_len, source_of, &ctx, &g_game, ro_dest, &fail_out, &why));
                free(why); why = NULL;
                CHECK(!mt_exists(ro_dest));
                attrs = GetFileAttributesA(ro_src);
                CHECK(attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY));
            }
            free(bad_m);
        }
        SetFileAttributesA(ro_src, FILE_ATTRIBUTE_NORMAL);
    }
    /* path validation rejects dot segments, double slashes, and trailing slashes */
    {
        static const char *const bad_paths[] = { "./entities/a.decl", "entities//a.decl", "entities/", "entities/./a.decl" };
        size_t bi;
        for (bi = 0; bi < sizeof bad_paths / sizeof bad_paths[0]; bi++) {
            char bad_doc[256], p_dest[MAX_PATH * 2];
            const char *ms[1];
            size_t ls[1];
            sh_mb_bundle bout;
            _snprintf_s(bad_doc, sizeof bad_doc, _TRUNCATE,
                        "{\"files\":[{\"path\":\"%s\",\"sha256\":\"%064d\"}],\"format\":2,\"mod\":{}}",
                        bad_paths[bi], 0);
            _snprintf_s(p_dest, sizeof p_dest, _TRUNCATE, "%s\\badpath_%zu", top, bi);
            ms[0] = bad_doc;
            ls[0] = strlen(bad_doc);
            memset(&bout, 0, sizeof bout);
            CHECK(!sh_unit_compose(ms, ls, 1, source_of, &ctx, SALT, "Bad", &g_game, p_dest, &bout, &why));
            CHECK(why && strstr(why, "no valid path"));
            free(why); why = NULL;
        }
    }
    sh_mb_free(&out);
    sh_unit_free(&u);
    sh_mb_free(&b);
}

static void put_be32_u(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v >> 24);
    p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);
    p[3] = (unsigned char)v;
}

static void put_le32_u(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16);
    p[3] = (unsigned char)(v >> 24);
}

static void write_bin_file(const char *folder, const char *rel, const unsigned char *data, size_t len)
{
    char path[MAX_PATH * 2];
    FILE *f = NULL;
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\%s", folder, rel);
    mt_mkdirs_for(path);
    if (!fopen_s(&f, path, "wb") && f) {
        fwrite(data, 1, len, f);
        fclose(f);
    }
}

static void write_test_bmodel(const char *folder, const char *rel, const char *mat)
{
    unsigned char buf[512];
    size_t ml = strlen(mat), at = 12;
    memset(buf, 0, sizeof buf);
    put_be32_u(buf + 0, 0x1a4c4d42u);
    put_be32_u(buf + 8, 0u);
    put_be32_u(buf + at, 1u); at += 4;
    put_le32_u(buf + at, (uint32_t)ml); at += 4;
    memcpy(buf + at, mat, ml); at += ml + 12;
    write_bin_file(folder, rel, buf, at);
}

static void write_test_bmd6model(const char *folder, const char *rel, const char *skl, const char *mat)
{
    unsigned char buf[1024];
    size_t sl = strlen(skl), ml = strlen(mat), at = 12;
    memset(buf, 0, sizeof buf);
    put_be32_u(buf + 0, 0x2b024d4du);
    put_le32_u(buf + at, (uint32_t)sl); at += 4;
    memcpy(buf + at, skl, sl); at += sl;
    at += 25 + 4 + 2 + 24 + 4 + 36 + 4;
    put_be32_u(buf + at, 1u); at += 4;
    put_le32_u(buf + at, (uint32_t)ml); at += 4;
    memcpy(buf + at, mat, ml); at += ml + 12;
    put_be32_u(buf + at, 0x2b024d4du); at += 4;
    write_bin_file(folder, rel, buf, at);
}

/* Remove `"hands_subwebs":[...]` (and its adjacent comma) from a canonical unit manifest JSON string. */
static char *strip_hands_subwebs_key(const char *manifest, size_t *out_len)
{
    const char *key = "\"hands_subwebs\":[";
    const char *at = strstr(manifest, key);
    const char *end;
    char *copy;
    size_t head, tail_off, total;
    if (!at) return NULL;
    end = strchr(at + strlen(key), ']');
    if (!end) return NULL;
    end++; /* one past ']' */
    head = (size_t)(at - manifest);
    tail_off = (size_t)(end - manifest);
    if (*end == ',') tail_off++;
    else if (head > 0 && manifest[head - 1] == ',') head--;
    total = head + (strlen(manifest) - tail_off);
    copy = (char *)malloc(total + 1);
    if (!copy) return NULL;
    memcpy(copy, manifest, head);
    memcpy(copy + head, manifest + tail_off, strlen(manifest) - tail_off + 1);
    if (out_len) *out_len = total;
    return copy;
}

static void add_waw_weapon(const char *folder, const char *wname)
{
    char rel[MAX_PATH], text[1024];
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "meshes\\%s\\view.md6.decl", wname);
    mt_write(folder, rel, "{\n}\n");
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "decls\\hands_subweb\\waw_%s.decl", wname);
    _snprintf_s(text, sizeof text, _TRUNCATE,
                "{\n\tmodelInfos {\n\t\t\"player/fp_hands.md6\" \"\"\n\t\t\"meshes/%s/view.md6\" \"w\"\n\t}\n"
                "\tsubWebs {\n\t\tsubWeb \"waw_%s\" {\n\t\t}\n\t}\n}\n", wname, wname);
    mt_write(folder, rel, text);
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "decls\\weapon\\weapon\\player\\%s.decl", wname);
    _snprintf_s(text, sizeof text, _TRUNCATE,
                "{\n\tinherit = \"weapon/player/shotgun\";\n\tedit = {\n\t\tsubweb_normal = \"waw_%s\";\n\t}\n}\n",
                wname);
    mt_write(folder, rel, text);
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "entities\\%s_pickup.decl", wname);
    _snprintf_s(text, sizeof text, _TRUNCATE,
                "{\n\tinherit = \"snapmaps/weapons/shotgun\";\n\tedit = {\n"
                "\t\tweaponDecl = \"decls/weapon/weapon/player/%s\";\n\t}\n}\n", wname);
    mt_write(folder, rel, text);
}

/* All carriers reference the same event sound. A shared dependency
 * must not pull in a different weapon's tags or models. */
static char *hud_source(void *ctx, const char *path)
{
    return sh_mb_payload_path(ctx, path);
}

static void test_hud_units(const char *top)
{
    char folder[MAX_PATH*2], dest[MAX_PATH*2], path[MAX_PATH*2], sys[MAX_PATH];
    snprintf(folder,sizeof folder,"%s\\hud",top);
    mt_write(folder,"mod.json","{\"name\":\"visor\",\"player_huds\":[{\"id\":\"visor\",\"name\":\"Visor\","
             "\"script\":\"scripts/huds/visor.lua\"},{\"id\":\"other\",\"name\":\"Other\",\"script\":\"scripts/other.lua\"}],"
             "\"crosshairs\":[{\"id\":\"mark\",\"name\":\"Aim\",\"material\":\"materials/hud/mark\",\"size\":48}],"
             "\"fonts\":[{\"id\":\"pixel\",\"file\":\"fonts/sheet.json\",\"name\":\"Pixel\"}]}");
    mt_write(folder,"scripts\\huds\\visor.lua","api=1\nlocal lib=require('display')\n");
    mt_write(folder,"scripts\\lib\\display.lua","return {font='test_face'}");
    mt_write(folder,"scripts\\other.lua","api=1\n");
    mt_write(folder,"materials\\hud\\mark.decl","{\nstageprogram guiblend\ntransmap images/mark.tga\n}");
    mt_write(folder,"images\\mark.bimage","picture");
    mt_write(folder,"fonts\\sheet.json","{\"texture\":\"fonts/sheet.tga\",\"atlas_width\":2,\"atlas_height\":1,"
             "\"line_height\":12,\"baseline\":9,\"glyphs\":{\"0\":{\"x\":0,\"y\":0,\"w\":1,\"h\":1,\"advance\":4},"
             "\"49\":{\"x\":1,\"y\":0,\"w\":1,\"h\":1,\"advance\":2}}}");
    snprintf(path,sizeof path,"%s\\fonts\\sheet.tga",folder);
    BYTE tga[] = {0,0,2,0,0,0,0,0,0,0,0,0,2,0,1,0,32,40, 0,0,255,64, 0,255,0,255};
    FILE *fp = NULL;
    CHECK(!fopen_s(&fp,path,"wb"));
    if (fp) { CHECK(fwrite(tga,1,sizeof tga,fp)==sizeof tga); fclose(fp); }
    GetWindowsDirectoryA(sys,sizeof sys);
    snprintf(path,sizeof path,"%s\\fonts\\test_face.ttf",folder);
    strcat_s(sys,sizeof sys,"\\Fonts\\arial.ttf");
    CHECK(CopyFileA(sys,path,FALSE));
    /* A CFF OpenType face is optional on an English-only Windows image. */
    GetWindowsDirectoryA(sys,sizeof sys);
    strcat_s(sys,sizeof sys,"\\Fonts\\SourceHanSansJP-Normal.otf");
    int has_otf = GetFileAttributesA(sys) != INVALID_FILE_ATTRIBUTES;
    if (has_otf) {
        snprintf(path,sizeof path,"%s\\fonts\\jp.otf",folder);
        CHECK(CopyFileA(sys,path,FALSE));
    }
    static const BYTE png[] = {
        137,80,78,71,13,10,26,10,0,0,0,13,73,72,68,82,0,0,
        0,2,0,0,0,1,8,6,0,0,0,244,34,127,138,0,0,0,
        17,73,68,65,84,120,156,99,248,207,192,224,192,240,159,225,63,0,
        13,61,3,62,214,111,187,98,0,0,0,0,73,69,78,68,174,66,
        96,130
    };
    snprintf(path,sizeof path,"%s\\fonts\\sheet.png",folder);
    CHECK(!fopen_s(&fp,path,"wb"));
    if (fp) { CHECK(fwrite(png,1,sizeof png,fp)==sizeof png); fclose(fp); }
    mt_write(folder,"fonts\\png_font.json","{\"texture\":\"fonts/sheet.png\",\"atlas_width\":2,\"atlas_height\":1,"
             "\"line_height\":12,\"glyphs\":{\"A\":{\"x\":0,\"y\":0,\"w\":1,\"h\":1,\"advance\":4}}}");
    sh_mb_bundle b = {0}, composed = {0};
    if (!build(folder,&b)) { sh_mb_free(&b); return; }
    CHECK(sh_mb_placeable(&b));
    char *error = NULL;
    CHECK(sh_mb_write(&b, folder, &error));
    free(error);
    snprintf(path,sizeof path,"%s\\mod.json",folder);
    sh_mb_bundle cached = {0};
    CHECK(sh_mb_load(path,&cached));
    CHECK(cached.extra && !strcmp(b.extra,cached.extra) && !strcmp(b.hash,cached.hash));
    sh_mb_free(&cached);
    mpj *extra = hud_extra(b.extra);
    if (has_otf) {
        sh_custom_font *jp = sh_font_load(hud_row(extra,HUD_FONT,"jp"),SALT);
        CHECK(jp && jp->count == 191 && sh_font_lookup(jp,65)->w > 0);
        sh_font_release(jp);
    }
    const mpj *face = hud_row(extra,HUD_FONT,"test_face");
    CHECK(mpj_str_is(mpj_get(face,"name"),"Test Face"));
    sh_custom_font *f = sh_font_load(face,SALT);
    CHECK(f && f->count == 191 && sh_font_lookup(f,255) && sh_font_lookup(f,65)->advance>0 && f->ascent>0);
    sh_font_release(f);
    f = sh_font_load(hud_row(extra,HUD_FONT,"pixel"),SALT);
    CHECK(f && f->count == 2 && sh_font_lookup(f,48)->advance == 4 && sh_font_lookup(f,49)->s1 == 0.5f);
    sh_font_release(f);
    mpj_free(extra);
    const char *sheets[] = { "images/__sh_fonts/test_face.bimage", "images/__sh_fonts/pixel.bimage",
                             "images/__sh_fonts/png_font.bimage" };
    for (int i = 0; i < 3; i++) {
        char *file = hud_source(folder,sheets[i]);
        size_t n = 0;
        BYTE *bytes = file ? sh_mb_read_file(file,SIZE_MAX,&n) : NULL;
        CHECK(bytes && n >= 70 && bytes[32] == 3 && bytes[4] == 7);
        if (bytes && n >= 70 && i) CHECK(bytes[62]==255 && bytes[64]==0 && bytes[65]==64 && n==70);
        if (bytes && !i) {
            int partial = 0;
            for (size_t j = 65; j < n; j+=4) partial |= bytes[j] > 0 && bytes[j] < 255;
            CHECK(n == 62+4*1024*1024 && partial && !bytes[65]);
        }
        free(bytes); free(file);
    }
    sh_unit u[4] = {0};
    const char *roots[] = {"mods/" SALT "/player_huds/visor","mods/" SALT "/crosshairs/mark","asset/fonts/pixel",SH_UNIT_ROOT_SUPPORT};
    const char *parts[4];
    size_t lengths[4];
    for (int i = 0; i < 4; i++) {
        CHECK(unit(&b,folder,roots[i],u+i));
        parts[i] = u[i].manifest; lengths[i] = u[i].manifest_len;
        if (!parts[i]) goto done;
        CHECK(!strstr(parts[i],"other.lua"));
    }
    CHECK(kept(&b,u,"scripts/huds/visor.lua") && kept(&b,u,"scripts/lib/display.lua") &&
          kept(&b,u,"images/__sh_fonts/test_face.bimage") && strstr(parts[0],"Test Face") && !strstr(parts[0],"Pixel"));
    CHECK(kept(&b,u+1,"materials/hud/mark.decl") && kept(&b,u+1,"images/mark.bimage") && !strstr(parts[1],"fonts"));
    CHECK(kept(&b,u+2,"materials/__sh_fonts/pixel.decl") && !strstr(parts[2],"visor.lua"));
    CHECK(!strstr(parts[3],"visor.lua") && !strstr(parts[3],"__sh_fonts"));
    char *why = NULL;
    snprintf(dest,sizeof dest,"%s\\hud-composed",top);
    CHECK(sh_unit_compose(parts,lengths,4,hud_source,folder,SALT,"visor",&g_game,dest,&composed,&why));
    if (why) { fprintf(stderr,"hud compose: %s\n",why); free(why); }
    CHECK(composed.extra && strstr(composed.extra,"test_face") && strstr(composed.extra,"pixel"));
    sh_mb_free(&composed);
    sh_unit_env env = make_env();
    sh_unit release = {0}, copy = {0};
    unsigned char *view = NULL;
    why = NULL;
    CHECK(sh_unit_view(&b, folder, roots, 1, &view, &why) && view);
    if (view) {
        CHECK(keep_at(&b,view,"scripts/huds/visor.lua")==1 && keep_at(&b,view,"scripts/other.lua")==0);
        CHECK(keep_at(&b,view,"images/__sh_fonts/test_face.bimage")==1 && keep_at(&b,view,"images/__sh_fonts/pixel.bimage")==0);
    }
    free(view);
    free(why); why = NULL;
    CHECK(sh_unit_release(&b,folder,&env,&release,&why));
    snprintf(dest,sizeof dest,"%s\\workshop\\" SALT "\\r-ff1234567890abcd",top);
    mt_mkdirs_for(dest);
    if (release.manifest) {
        CHECK(sh_unit_materialize_release(release.manifest,release.manifest_len,hud_source,folder,&g_game,dest,&composed,&why));
        if (why) { fprintf(stderr,"hud release: %s\n",why); free(why); why = NULL; }
        CHECK(unit(&composed,dest,roots[0],&copy) && !strcmp(copy.hash,u[0].hash));
        sh_unit_free(&copy);
        sh_mb_free(&composed);
    }
    sh_unit_free(&release);
    sh_mb_bundle again;
    if (build(folder,&again)) CHECK(!strcmp(b.hash,again.hash));
    sh_mb_free(&again);
    char *file = hud_source(folder,sheets[1]);
    snprintf(path,sizeof path,"%s\\fonts\\sheet.bimage",folder);
    CHECK(file && CopyFileA(file,path,FALSE));
    free(file);
    mt_write(folder,"fonts\\bim.json","{\"texture\":\"fonts/sheet.bimage\",\"atlas_width\":2,\"atlas_height\":1,"
             "\"line_height\":12,\"glyphs\":{\"65\":{\"x\":0,\"y\":0,\"w\":1,\"h\":1,\"advance\":4}}}");
    if (build(folder,&again)) {
        mpj *result = hud_extra(again.extra);
        CHECK(hud_row(result,HUD_FONT,"bim"));
        mpj_free(result);
    }
    sh_mb_free(&again);
    mt_write(folder,"fonts\\sheet.bimage","truncated");
    CHECK(!sh_mb_build(folder,SALT,&g_game,&again) && strstr(sh_mb_first_cause(&again),"bim.json"));
    sh_mb_free(&again);
    snprintf(path,sizeof path,"%s\\fonts\\bim.json",folder);
    CHECK(DeleteFileA(path));
done:
    for (int i = 0; i < 4; i++) sh_unit_free(u+i);
    sh_mb_free(&b);
    mt_write(folder,"fonts\\sheet.json","{\"texture\":\"../outside.png\"}");
    CHECK(!sh_mb_build(folder,SALT,&g_game,&b) && strstr(sh_mb_first_cause(&b),"sheet.json"));
    sh_mb_free(&b);
}

/* Both source forms must deliver identical per-selection units. Exercise
 * the Workshop materializer too, where only normalized rows are available. */
#include "../src/backend/sdk.h"

static void test_kit_ownership(const char *top)
{
    char folder[MAX_PATH * 2], *why = NULL;
    sh_mb_bundle b = {0}, load = {0};
    snprintf(folder, sizeof folder, "%s\\kit-ownership", top);
    write_modjson(folder);
    mt_write(folder, "entities\\rifle.decl", "{ type weapon, name Rifle, family rifle }");
    mt_write(folder, "entities\\pistol.decl", "{ type weapon, name Pistol, family pistol }");
    mt_write(folder, "entities\\guard.decl", "{ type prop, name Guard, model native(\"models/snapmaps/props/new/crate01.lwo\") }");
    mt_write(folder, "scripts\\gun.lua", "api=1\nlocal kit=require('weapon')\nkit.class({reload=true}):bind('rifle')\n");
    mt_write(folder, "scripts\\handgun.lua", "api=1\nlocal w=require('weapon')\nw.register('pistol', {})\n");
    mt_write(folder, "scripts\\pickup.lua", "api=1\nowns('entities/rifle_pickup')\non.tick('t',function() end)\n");
    mt_write(folder, "scripts\\manual.lua", "api=1\nowns('decls/weapon/rifle')\non.tick('t',function() end)\n");
    mt_write(folder, "scripts\\guard.lua", "api=1\nrequire('enemy').ground_class({}):bind('guard')\n");
    sh_mb_set_sdk_compiler(sh_sdk_build_compile);
    for (int pass = 0; pass < 2; ++pass) {
        if (pass) {
            mt_write(folder, "player\\skins\\s.decl", "{type player_skin, name Armor, first_person \"meshes/arms.md6\"}");
            mt_write(folder, "meshes\\arms.md6.decl", "{ init { inherit \"player/fp_hands.md6\" } }");
            mt_write(folder, "player\\huds\\visor.decl", "{type hud, name Visor, script \"scripts/huds/visor.lua\"}");
            mt_write(folder, "player\\crosshairs\\dot.decl", "{type crosshair, name Dot, script \"scripts/crosshairs/dot.lua\"}");
            mt_write(folder, "scripts\\huds\\visor.lua", "api=1\non.spawn('rifle',function() end)\n");
            mt_write(folder, "scripts\\huds\\helper.lua", "api=1\nowns('player_huds/visor')\n");
            mt_write(folder, "scripts\\crosshairs\\helper.lua", "api=1\nowns('crosshairs/dot')\n");
            mt_write(folder, "scripts\\crosshairs\\dot.lua", "api=1\non.tick('t',function() end)\n");
        }
        if (!build(folder, &b)) goto done;
        CHECK(sh_mb_placeable(&b));
        CHECK(sh_mb_write(&b, folder, &why));
        CHECK(sh_mb_load_folder(folder, &load) && sh_mb_placeable(&load));
        CHECK(sh_mb_script_owner(&load, "rifle", 'w') >= 0 &&
              sh_mb_script_owner(&load, "entities/rifle_pickup", 0) == sh_mb_script_owner(&load, "rifle", 'w'));
        CHECK(sh_mb_script_owner(&load, "decls/weapon/rifle.decl", 0) == sh_mb_script_owner(&load, "rifle", 'w'));
        if (pass) {
            CHECK(sh_mb_script_owner(&load, "player_huds/visor", 0) >= 0);
            CHECK(sh_mb_script_owner(&load, "crosshairs/dot", 0) >= 0);
            CHECK(sh_mb_script_owner(&load, "player_huds/missing", 0) < 0);
        }
        sh_unit pickup = {0};
        CHECK(unit(&load, folder, "entities/rifle_pickup", &pickup));
        CHECK(pickup.manifest && kept(&load, &pickup, "scripts/gun.lua") && !kept(&load, &pickup, "scripts/handgun.lua"));
        sh_unit_free(&pickup);
        const char *roots[] = { "entities/rifle", "entities/pistol", "entities/guard", SH_UNIT_ROOT_SUPPORT,
                                "asset/player_huds/visor", "asset/crosshairs/dot" };
        const char *scripts[] = { "scripts/gun.lua", "scripts/handgun.lua", "scripts/guard.lua",
                                  "scripts/huds/visor.lua", "scripts/crosshairs/dot.lua" };
        for (int i = 0; i < (pass ? 6 : 4); ++i) {
            sh_unit u = {0};
            CHECK(unit(&load, folder, roots[i], &u));
            if (u.manifest) {
                for (int j = 0; j < (pass ? 5 : 3); ++j) {
                    int want = (i == (j < 3 ? j : j + 1));
                    if (!!kept(&load, &u, scripts[j]) != want)
                        fprintf(stderr, "pass %d root %s expected %s = %d\n", pass, roots[i], scripts[j], want);
                    CHECK(!!kept(&load, &u, scripts[j]) == want);
                }
                CHECK(!!kept(&load, &u, "scripts/pickup.lua") == (i == 0));
                CHECK(!!kept(&load, &u, "scripts/manual.lua") == (i == 0));
                if (pass) {
                    CHECK(!!kept(&load, &u, "scripts/huds/helper.lua") == (i == 4));
                    CHECK(!!kept(&load, &u, "scripts/crosshairs/helper.lua") == (i == 5));
                }
            }
            sh_unit_free(&u);
        }
        sh_mb_free(&b);
        sh_mb_free(&load);
    }
    mt_write(folder, "scripts\\typo.lua", "api=1\nowns('entities/typo')\n");
    mt_write(folder, "scripts\\lib\\weapon.lua", "return {}\n");
    if (!build(folder, &b)) goto done;
    int found = 0;
    for (size_t i = 0; i < b.warning_list_count; ++i)
        if (strstr(b.warning_list[i], "typo.lua") && strstr(b.warning_list[i], "entities/typo")) found = 1;
    CHECK(found);
    sh_unit support = {0};
    CHECK(unit(&b, folder, SH_UNIT_ROOT_SUPPORT, &support));
    CHECK(support.manifest && kept(&b, &support, "scripts/gun.lua") && kept(&b, &support, "scripts/handgun.lua"));
    sh_unit_free(&support);
done:
    sh_mb_set_sdk_compiler(NULL);
    free(why);
    sh_mb_free(&load);
    sh_mb_free(&b);
}

static void test_sidecar_sources(const char *top)
{
    const char *source = "{\"name\":\"Rooms\",\"snapmap-plus\":{\"salt\":\"" SALT "\"}}";
    const char *recipe = "{\"source\":\"doom2016-stock\",\"recipe\":{\"map\":\"maps/game/test\"},"
        "\"resources\":[],\"files\":{\"map-modules/hall.decl\":{\"mode\":\"derived\",\"sha256\":\"fixture\"}}}";
    const char *settings = "{\"cvars\":{\"testSize\":4},\"commands\":{\"activate\":[\"echo start\"]}}";
    char folder[MAX_PATH * 2], cache[MAX_PATH * 2], old[1024], prior[65], hash[65], tree[65], *why = NULL;
    snprintf(folder, sizeof folder, "%s\\sidecars", top);
    snprintf(cache, sizeof cache, "%s\\.build", folder);
    snprintf(old, sizeof old, "{\"name\":\"Rooms\",\"snapmap-plus\":{\"format\":2,\"salt\":\"" SALT "\"},"
        "\"requirements\":%s,\"module_sources\":{\"format\":1,\"modules\":{\"hall\":%s}}}", settings, recipe);
    mt_write(folder, "mod.json", old);
    mt_write(folder, "map-modules\\hall.decl",
             "{\n type module\n title \"Hall\"\n source room\n size { 2048, 2048, 512 }\n portals four_way\n ambient true\n}\n");
    sh_mb_bundle b = {0}, loaded = {0};
    sh_unit_env env = make_env();
    sh_unit before = {0}, after = {0};
    if (!build(folder, &b)) goto done;
    strcpy_s(hash, sizeof hash, b.hash);
    CHECK(sh_unit_release(&b, folder, &env, &before, &why));
    sh_mb_free(&b);
    mt_write(folder, "mod.json", source);
    mt_write(folder, "gameplay\\requirements.json", settings);
    mt_write(folder, "map-modules\\hall.source.json", recipe);
    if (!build(folder, &b)) goto done;
    CHECK(!strcmp(hash, b.hash));
    CHECK(b.extra && strstr(b.extra, "module_sources") && b.requirements && strstr(b.requirements, "echo start"));
    for (size_t i = 0; i < b.file_count; ++i) CHECK(!strstr(b.files[i].path, ".json"));
    CHECK(sh_mb_write(&b, folder, &why));
    CHECK(sh_mb_load_folder(folder, &loaded) && !strcmp(loaded.hash, hash));
    CHECK(sh_unit_release(&loaded, folder, &env, &after, &why));
    CHECK(after.manifest && strstr(after.manifest, "module_sources") && !strcmp(before.hash, after.hash));
    CHECK(sh_mb_tree_hash(folder, prior));
    sh_mb_free(&b);
    sh_mb_free(&loaded);
    mt_remove_tree(cache);
    if (!build(folder, &b)) goto done;
    CHECK(!strcmp(b.hash, hash));
    sh_mb_free(&b);
    mt_write(folder, "gameplay\\requirements.json", "{\"cvars\":{\"testSize\":155}}");
    CHECK(sh_mb_tree_hash(folder, tree) && strcmp(prior, tree));
    mt_write(folder, "mod.json", old);
    CHECK(!sh_mb_build(folder, SALT, &g_game, &b));
    CHECK(strstr(sh_mb_first_cause(&b), "mod.json") && strstr(sh_mb_first_cause(&b), "map-modules/hall.source.json"));
    sh_mb_free(&b);
    mt_write(folder, "mod.json", "{\"name\":\"Rooms\",\"module_sources\":{\"format\":1.2,\"modules\":{}}}");
    CHECK(!sh_mb_build(folder, SALT, &g_game, &b) && strstr(sh_mb_first_cause(&b), "format 1"));
    sh_mb_free(&b);
    mt_write(folder, "mod.json", "{\"name\":\"Rooms\",\"requirements\":{\"cvars\":{\"TESTSIZE\":1}}}");
    CHECK(!sh_mb_build(folder, SALT, &g_game, &b));
    CHECK(strstr(sh_mb_first_cause(&b), "mod.json") && strstr(sh_mb_first_cause(&b), "gameplay/requirements.json"));
    sh_mb_free(&b);
    mt_write(folder, "mod.json", "{\"name\":\"Rooms\",\"requirements\":{\"commands\":{\"activate\":[\"echo ok\"]}}}");
    CHECK(build(folder, &b) && b.requirements && strstr(b.requirements, "echo ok") && strstr(b.requirements, "155"));
    sh_mb_free(&b);
    mt_write(folder, "gameplay\\carriers.json", "{\"companions\":{},\"scenes\":{},\"fonts\":[]}");
    CHECK(build(folder, &b) && b.extra && strstr(b.extra, "companions") && strstr(b.extra, "scenes"));
    sh_mb_free(&b);
    const char *invalid[] = { "[]", "{\"name\":\"Replace listing\"}", "{\"animation_events\":{}}",
                              "{\"hands_subwebs\":[null]}", "{\"attachment_tags\":[\"\"]}", "{\"companions\":[]}" };
    for (int i = 0; i < (int)_countof(invalid); ++i) {
        mt_write(folder, "gameplay\\carriers.json", invalid[i]);
        CHECK(!sh_mb_build(folder, SALT, &g_game, &b) && strstr(sh_mb_first_cause(&b), "gameplay/carriers.json"));
        sh_mb_free(&b);
    }
    mt_write(folder, "gameplay\\carriers.json", "{\"animation_events\":[]}");
    mt_write(folder, "mod.json", "{\"name\":\"Rooms\",\"animation_events\":[]}");
    CHECK(!sh_mb_build(folder, SALT, &g_game, &b));
    CHECK(strstr(sh_mb_first_cause(&b), "mod.json") && strstr(sh_mb_first_cause(&b), "gameplay/carriers.json"));
    sh_mb_free(&b);
    mt_write(folder, "mod.json", source);
    mt_write(folder, "map-modules\\hall.source.json", "{}");
    CHECK(sh_mb_tree_hash(folder, prior) && strcmp(prior, tree));
    CHECK(!sh_mb_build(folder, SALT, &g_game, &b) && strstr(sh_mb_first_cause(&b), "hall.source.json"));
done:
    free(why);
    sh_mb_free(&b);
    sh_mb_free(&loaded);
    sh_unit_free(&before);
    sh_unit_free(&after);
}

static void test_player_sources(const char *top)
{
    const char *roots[] = { "asset/player_skins/marine", "asset/player_huds/visor", "asset/crosshairs/ring" };
    const char *skin = "{type player_skin, name \"Marine\", first_person \"meshes/arms.md6\", fallback praetor}";
    const char *source = "{\"name\":\"Test\",\"snapmap-plus\":{\"format\":2,\"salt\":\"" SALT "\"}}";
    char folder[MAX_PATH * 2], dest[MAX_PATH * 2], *why = NULL;
    sh_unit_env env = make_env();
    sh_mb_bundle b = {0}, cached = {0};
    sh_unit legacy[3] = {0}, units[3] = {0}, release = {0};
    snprintf(folder, sizeof folder, "%s\\player-sources", top);
    snprintf(dest, sizeof dest, "%s\\player-release", top);
    src_ctx ctx = {0};
    ctx.folder = folder;
    mt_write(folder, "mod.json", "{\"name\":\"Test\",\"snapmap-plus\":{\"format\":2,\"salt\":\"" SALT "\"},"
        "\"player_skins\":[{\"id\":\"marine\",\"name\":\"Marine\",\"first_person\":\"meshes/arms.md6\",\"fallback\":\"praetor\"}],"
        "\"player_huds\":[{\"id\":\"visor\",\"name\":\"Visor\",\"script\":\"scripts/huds/visor.lua\"}],"
        "\"crosshairs\":[{\"id\":\"ring\",\"name\":\"Ring\",\"material\":\"materials/ring\",\"size\":48}]}");
    mt_write(folder, "meshes\\arms.md6.decl", "{ init { inherit \"player/fp_hands.md6\" } }");
    mt_write(folder, "scripts\\huds\\visor.lua", "api=1\n");
    mt_write(folder, "materials\\ring.decl", "{\nstageprogram guiblend\ntransmap images/ring.tga\n}");
    mt_write(folder, "images\\ring.bimage", "picture");
    if (!build(folder, &b)) goto done;
    CHECK(sh_unit_of_many(&b, folder, roots, 3, &env, legacy, &why));
    char hash[65];
    memcpy(hash, b.hash, sizeof hash);
    sh_mb_free(&b);
    mt_write(folder, "player\\skins\\marine.decl", skin);
    CHECK(!sh_mb_build(folder, SALT, &g_game, &b) && strstr(sh_mb_first_cause(&b), "already defines"));
    sh_mb_free(&b);
    mt_write(folder, "mod.json", source);
    const char *bad[] = {"{ type hud }", "{ type player_skin, name A, name B }", "{ type player_skin, typo ABC }"};
    for (int i = 0; i < (int)_countof(bad); ++i) {
        mt_write(folder, "player\\skins\\marine.decl", bad[i]);
        CHECK(!sh_mb_build(folder, SALT, &g_game, &b) && strstr(sh_mb_first_cause(&b), "marine.decl"));
        sh_mb_free(&b);
    }
    mt_write(folder, "player\\skins\\marine.decl", skin);
    mt_write(folder, "player\\huds\\visor.decl", "{type hud, name Visor, script \"scripts/huds/visor.lua\"}");
    mt_write(folder, "player\\crosshairs\\ring.decl", "{type crosshair, name Ring, material \"materials/ring\", size 48}");
    if (!build(folder, &b)) goto done;
    CHECK(!strcmp(hash, b.hash) && sh_mb_placeable(&b));
    CHECK(sh_mb_write(&b, folder, &why));
    CHECK(sh_mb_load_folder(folder, &cached) && !strcmp(hash, cached.hash));
    CHECK(sh_unit_of_many(&cached, folder, roots, 3, &env, units, &why));
    for (int i = 0; i < 3; ++i) {
        CHECK(units[i].manifest && legacy[i].manifest && !strcmp(units[i].hash, legacy[i].hash));
        sh_unit_free(&units[i]);
    }
    size_t n;
    char *effective = sh_mb_read_editor_source(folder, &n);
    CHECK(effective && strstr(effective, "player_skins") && strstr(effective, "player_huds"));
    free(effective);
    CHECK(sh_unit_release(&cached, folder, &env, &release, &why));
    sh_mb_free(&cached);
    if (!release.manifest) goto done;
    CHECK(sh_unit_materialize_release(release.manifest, release.manifest_len, source_of, &ctx, &g_game, dest, &cached, &why));
    CHECK(sh_unit_of_many(&cached, dest, roots, 3, &env, units, &why));
    for (int i = 0; i < 3; ++i) CHECK(units[i].manifest && !strcmp(units[i].hash, legacy[i].hash));
    mt_write(folder, "player\\skins\\marine.decl", "{ type player_skin, name New, first_person \"meshes/arms.md6\" }");
    sh_mb_free(&cached);
    CHECK(!sh_mb_load_folder(folder, &cached));
done:
    if (why) { fprintf(stderr, "player catalogs: %s\n", why); free(why); }
    sh_mb_free(&cached);
    sh_mb_free(&b);
    sh_unit_free(&release);
    for (int i = 0; i < 3; ++i) { sh_unit_free(&legacy[i]); sh_unit_free(&units[i]); }
}

static void test_player_skins(const char *top)
{
    char folder[MAX_PATH * 2], dest[MAX_PATH * 2], ws[MAX_PATH * 2], desc[4096], list[1024] = "";
    char tags[1024] = "", script[2048] = "api = 1\n";
    sh_mb_bundle b, built = {0};
    sh_unit units[4] = {0}, copy[2] = {0}, release = {0};
    const char *roots[] = { "mods/" SALT "/player_skins/doom3_marine", "entities/w01_pickup",
                            SH_UNIT_ROOT_SUPPORT, "asset/player_skins/doom3_marine" };
    sh_unit_env env = make_env();
    char *why = NULL;
    src_ctx ctx = {0};
    snprintf(folder, sizeof folder, "%s\\skins", top);
    snprintf(ws, sizeof ws, "%s\\workshop\\" SALT "\\r-1234567890abcdef", top);
    ctx.folder = folder;
    for (int i = 0; i < 12; i++) {
        char weapon[16], buf[256], path[128];
        snprintf(weapon, sizeof weapon, "w%02d", i);
        add_waw_weapon(folder, weapon);
        snprintf(buf, sizeof buf, "%s\"decls/hands_subweb/waw_%s.decl\"", i ? "," : "", weapon);
        strcat_s(list, sizeof list, buf);
        snprintf(buf, sizeof buf, "%s\"meshes/%s/tags.md6\"", i ? "," : "", weapon);
        strcat_s(tags, sizeof tags, buf);
        snprintf(path, sizeof path, "meshes\\%s\\tags.md6.decl", weapon);
        snprintf(buf, sizeof buf, "{ init { inherit \"player/fp_hands.md6\" } props { prop \"meshes/%s/view.md6\" { } } "
            "events { anim \"md6/shared.md6anim\" { event \"ae_sound\" { args { \"decls/sound/common\" } } } } }", weapon);
        mt_write(folder, path, buf);
        snprintf(path, sizeof path, "decls\\sound\\%s\\shot.decl", weapon);
        mt_write(folder, path, "{ }\n");
        snprintf(path, sizeof path, "meshes\\%s\\view.md6.decl", weapon);
        snprintf(buf, sizeof buf, "{ events { anim \"md6/stock.md6anim\" { event \"ae_sound\" { frame 0 "
            "args { \"decls/sound/%s/shot\" } } } } }", weapon);
        mt_write(folder, path, buf);
        snprintf(buf, sizeof buf, "owns(\"decls/weapon/weapon/player/%s\")\n", weapon);
        strcat_s(script, sizeof script, buf);
    }
    mt_write(folder, "decls\\sound\\common.decl", "{ }\n");
    mt_write(folder, "scripts\\weapon.lua", script);
    mt_write(folder, "meshes\\skin\\arms.md6.decl", "{ init { inherit \"player/fp_hands.md6\" } }");
    mt_write(folder, "meshes\\skin\\suit.md6.decl", "{ init { inherit \"player/mp/tp_body_mp.md6\" } }");
    mt_write(folder, "entities\\skin\\body.decl", "{ inherit = \"player_tp_body_mp\"; edit = { renderModelInfo = { model = \"meshes/skin/suit.md6\"; } } }");
    const char *bad[] = { "{}", "[{}]", "[{\"id\":\"Mixed\",\"name\":\"A\",\"first_person\":\"meshes/skin/arms.md6\"}]",
        "[{\"id\":\"s\",\"name\":\"A\"}]", "[{\"id\":\"s\",\"name\":\"A\",\"first_person\":\"entities/skin/body\"}]",
        "[{\"id\":\"s\",\"name\":\"A\",\"third_person\":\"entities/missing\"}]",
        "[{\"id\":\"s\",\"name\":\"A\",\"third_person\":\"entities/skin/body\",\"fallback\":\"invalid\"}]" };
    for (int i = 0; i < (int)_countof(bad); i++) {
        snprintf(desc, sizeof desc, "{\"name\":\"pack\",\"player_skins\":%s}", bad[i]);
        mt_write(folder, "mod.json", desc);
        CHECK(!sh_mb_build(folder, SALT, &g_game, &b) && strstr(sh_mb_first_cause(&b), "player_skins"));
        sh_mb_free(&b);
    }
    snprintf(desc, sizeof desc, "{\"name\":\"pack\",\"hands_subwebs\":[%s],\"attachment_tags\":[%s],"
             "\"animation_events\":[%s],\"player_skins\":[{\"id\":\"doom3_marine\",\"name\":\"DOOM 3 Marine\","
             "\"first_person\":\"meshes/skin/arms.md6\",\"third_person\":\"entities/skin/body\"},"
             "{\"id\":\"second\",\"name\":\"Other\",\"third_person\":\"meshes/skin/suit.md6\",\"fallback\":\"praetor\"}]}", list, tags, tags);
    mt_write(folder, "mod.json", desc);
    if (!build(folder, &b)) return;
    CHECK(sh_mb_placeable(&b));
    CHECK(sh_unit_of_many(&b, folder, roots, 4, &env, units, &why));
    if (why) { fprintf(stderr, "skins: %s\n", why); free(why); why = NULL; }
    const char *skin = units[0].manifest, *gun = units[1].manifest;
    CHECK(skin && gun && !strcmp(units[0].hash, units[3].hash));
    CHECK(skin && strstr(skin, "doom3_marine") && strstr(skin, "arms.md6") && strstr(skin, "suit.md6") &&
          strstr(skin, "skin/body") && !strstr(skin, "second") && !strstr(skin, "weapon") && !strstr(skin, "sound") && !strstr(skin, "w01"));
    CHECK(gun && strstr(gun, "weapon.lua") && strstr(gun, "w01/view") && strstr(gun, "w01/tags") && strstr(gun, "w01/shot") && strstr(gun, "sound/common") &&
          strstr(gun, "animation_events") && strstr(gun, "attachment_tags") && !strstr(gun, "w02") && !strstr(gun, "skin"));
    CHECK(units[2].empty);
    if (skin && gun) {
        const char *parts[] = { skin, gun };
        size_t lens[] = { units[0].manifest_len, units[1].manifest_len };
        for (int n = 1; n <= 2; n++) {
            snprintf(dest, sizeof dest, "%s\\cache\\content\\served\\%s", top, units[n-1].hash);
            mt_mkdirs_for(dest);
            CHECK(sh_unit_compose(parts, lens, n, source_of, &ctx, SALT, "pack", &g_game, dest, &built, &why));
            if (why) { fprintf(stderr, "skins compose: %s\n", why); free(why); why = NULL; }
            CHECK(built.extra && strstr(built.extra, "doom3_marine") && !!strstr(built.extra, "attachment_tags") == (n == 2));
            sh_mb_free(&built);
        }
        CHECK(sh_unit_release(&b, folder, &env, &release, &why));
        mt_mkdirs_for(ws);
        CHECK(sh_unit_materialize_release(release.manifest, release.manifest_len, source_of, &ctx, &g_game, ws, &built, &why));
        CHECK(sh_unit_of_many(&built, ws, roots, 2, &env, copy, &why));
        for (int i = 0; i < 2; i++) {
            CHECK(!strcmp(copy[i].hash, units[i].hash));
            sh_unit_free(&copy[i]);
        }
        sh_mb_free(&built);

        /* Move the registrations intact for a precompiled mixed pack. The
         * author files affect the tree, never the release or selected units. */
        mt_write(folder, "mod.json", "{\"name\":\"pack\",\"snapmap-plus\":{\"salt\":\"" SALT "\"}}");
        mt_write(folder, "player\\skins\\doom3_marine.decl",
                 "{ type player_skin, name \"DOOM 3 Marine\", first_person \"meshes/skin/arms.md6\", third_person \"entities/skin/body\" }");
        mt_write(folder, "player\\skins\\second.decl",
                 "{ type player_skin, name \"Other\", third_person \"meshes/skin/suit.md6\", fallback praetor }");
        snprintf(desc, sizeof desc, "{\"hands_subwebs\":[%s],\"attachment_tags\":[%s],\"animation_events\":[%s]}", list, tags, tags);
        mt_write(folder, "gameplay\\carriers.json", desc);
        CHECK(build(folder, &built));
        CHECK(!strcmp(b.hash, built.hash) && strcmp(b.tree, built.tree));
        CHECK(b.registries && built.registries && !strcmp(b.registries, built.registries));
        CHECK(sh_mb_write(&built, folder, &why));
        sh_mb_free(&built);
        CHECK(sh_mb_load_folder(folder, &built) && !strcmp(b.hash, built.hash));
        /* The cache reload canonicalizes JSON member order. */
        mpj *registry = b.registries ? mpj_parse_decoded(b.registries, strlen(b.registries), 128) : NULL;
        char *canonical = registry ? mpj_dump_canonical(registry, NULL, NULL, 0) : NULL;
        CHECK(canonical && built.registries && !strcmp(canonical, built.registries));
        free(canonical);
        mpj_free(registry);
        CHECK(sh_unit_of_many(&built, folder, roots, 2, &env, copy, &why));
        for (int i = 0; i < 2; ++i) {
            CHECK(!strcmp(copy[i].hash, units[i].hash));
            sh_unit_free(&copy[i]);
        }
        sh_unit migrated = {0};
        CHECK(sh_unit_release(&built, folder, &env, &migrated, &why));
        CHECK(migrated.manifest && !strstr(migrated.manifest, "carriers.json") && !strcmp(release.hash, migrated.hash));
        sh_unit_free(&migrated);
        sh_mb_free(&built);
        sh_unit_free(&release);
    }
    for (int i = 0; i < 4; i++) sh_unit_free(&units[i]);
    free(why);
    sh_mb_free(&b);
}

/* Bug 2 tests:
 * 1) Non-release units carrying decls/hands_subweb/*.decl emit only their kept entries in unit.mod.hands_subwebs;
 *    units carrying none omit hands_subwebs; composing preserves registries.handsSubwebs and weapon needs.
 * 2) Materialized Workshop release derives identical per-weapon unit hashes via sh_unit_of_many.
 * 3) Zero-republish recovery: composing legacy unit manifests whose mod object omitted hands_subwebs automatically
 *    recovers carried decls/hands_subweb/*.decl into mod.json and registries.handsSubwebs. */
static void test_hands_subwebs_and_recovery(const char *top)
{
    char folder[MAX_PATH * 2], comp1[MAX_PATH * 2], comp2[MAX_PATH * 2], ws_dest[MAX_PATH * 2], mj_path[MAX_PATH * 2];
    sh_mb_bundle b, out1, out2, ws_bundle;
    sh_unit batch[3], rel, ws_batch[2];
    sh_unit_env env = make_env();
    const char *roots[3] = { "entities/ppsh41_pickup", "entities/bazooka_pickup", SH_UNIT_ROOT_SUPPORT };
    const char *ws_roots[2] = { "entities/ppsh41_pickup", "entities/bazooka_pickup" };
    const char *manifests[2];
    size_t lens[2], mj_len = 0, leg0_len = 0, leg1_len = 0;
    char *why = NULL, *leg0 = NULL, *leg1 = NULL, *mj_text = NULL;
    src_ctx ctx;

    memset(batch, 0, sizeof batch);
    memset(ws_batch, 0, sizeof ws_batch);
    memset(&rel, 0, sizeof rel);
    memset(&ctx, 0, sizeof ctx);
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\waw_hs_src", top);
    _snprintf_s(comp1, sizeof comp1, _TRUNCATE, "%s\\waw_hs_comp_new", top);
    _snprintf_s(comp2, sizeof comp2, _TRUNCATE, "%s\\waw_hs_comp_legacy", top);
    _snprintf_s(ws_dest, sizeof ws_dest, _TRUNCATE, "%s\\waw_hs_ws\\" SALT "\\r-0123456789abcdef", top);

    add_object(folder, "crate", 128, NULL);
    add_waw_weapon(folder, "ppsh41");
    add_waw_weapon(folder, "bazooka");
    mt_write(folder, "mod.json",
             "{\n  \"name\": \"World at War Weapons\",\n"
             "  \"hands_subwebs\": [\n"
             "    \"decls/hands_subweb/waw_ppsh41.decl\",\n"
             "    \"decls/hands_subweb/waw_bazooka.decl\"\n"
             "  ],\n"
             "  \"strings\": { \"en\": { \"crate_name\": \"Crate\" } }\n}\n");

    if (!build(folder, &b)) return;
    CHECK(b.registries && strstr(b.registries, "\"handsSubwebs\""));

    CHECK(sh_unit_of_many(&b, folder, roots, 3, &env, batch, &why));
    if (why) { fprintf(stderr, "waw sh_unit_of_many: %s\n", why); free(why); why = NULL; }

    /* Each weapon unit carries ONLY its own hands_subwebs entry; support omits hands_subwebs. */
    CHECK(batch[0].manifest && strstr(batch[0].manifest, "\"hands_subwebs\":[\"decls/hands_subweb/waw_ppsh41.decl\"]"));
    CHECK(batch[0].manifest && !strstr(batch[0].manifest, "waw_bazooka.decl"));
    CHECK(batch[1].manifest && strstr(batch[1].manifest, "\"hands_subwebs\":[\"decls/hands_subweb/waw_bazooka.decl\"]"));
    CHECK(batch[1].manifest && !strstr(batch[1].manifest, "waw_ppsh41.decl"));
    CHECK(batch[2].manifest && !strstr(batch[2].manifest, "hands_subwebs"));

    /* Composing the rule-25 weapon units preserves hands_subwebs and registries.handsSubwebs. */
    ctx.folder = folder;
    manifests[0] = batch[0].manifest; lens[0] = batch[0].manifest_len;
    manifests[1] = batch[1].manifest; lens[1] = batch[1].manifest_len;
    memset(&out1, 0, sizeof out1);
    CHECK(sh_unit_compose(manifests, lens, 2, source_of, &ctx, SALT, "WaW Composed", &g_game, comp1, &out1, &why));
    if (why) { fprintf(stderr, "waw compose new: %s\n", why); free(why); why = NULL; }
    CHECK(out1.errors == 0 && out1.registries &&
          strstr(out1.registries, "\"handsSubwebs\":") &&
          strstr(out1.registries, "mods/" SALT "/hands_subweb/waw_ppsh41.decl") &&
          strstr(out1.registries, "mods/" SALT "/hands_subweb/waw_bazooka.decl"));
    sh_mb_free(&out1);

    /* Zero-republish recovery: strip mod.hands_subwebs from both manifests to simulate pre-rule-25 published units. */
    leg0 = batch[0].manifest ? strip_hands_subwebs_key(batch[0].manifest, &leg0_len) : NULL;
    leg1 = batch[1].manifest ? strip_hands_subwebs_key(batch[1].manifest, &leg1_len) : NULL;
    CHECK(leg0 && leg1 && !strstr(leg0, "hands_subwebs") && !strstr(leg1, "hands_subwebs"));
    if (leg0 && leg1) {
        manifests[0] = leg0; lens[0] = leg0_len;
        manifests[1] = leg1; lens[1] = leg1_len;
        memset(&out2, 0, sizeof out2);
        CHECK(sh_unit_compose(manifests, lens, 2, source_of, &ctx, SALT, "WaW Legacy", &g_game, comp2, &out2, &why));
        if (why) { fprintf(stderr, "waw compose legacy: %s\n", why); free(why); why = NULL; }
        CHECK(out2.errors == 0 && out2.registries &&
              strstr(out2.registries, "\"handsSubwebs\":") &&
              strstr(out2.registries, "mods/" SALT "/hands_subweb/waw_bazooka.decl") &&
              strstr(out2.registries, "mods/" SALT "/hands_subweb/waw_ppsh41.decl"));
        _snprintf_s(mj_path, sizeof mj_path, _TRUNCATE, "%s\\mod.json", comp2);
        mj_text = (char *)sh_mb_read_file(mj_path, 1u << 20, &mj_len);
        CHECK(mj_text && strstr(mj_text, "\"hands_subwebs\":[\"decls/hands_subweb/waw_bazooka.decl\",\"decls/hands_subweb/waw_ppsh41.decl\"]"));
        free(mj_text);
        sh_mb_free(&out2);
    }
    free(leg0);
    free(leg1);

    /* Workshop materialized release derives identical unit hashes via sh_unit_of_many (Tier 0B invariant). */
    CHECK(sh_unit_release(&b, folder, &env, &rel, &why));
    free(why); why = NULL;
    if (rel.manifest) {
        mt_mkdirs_for(ws_dest);
        memset(&ws_bundle, 0, sizeof ws_bundle);
        CHECK(sh_unit_materialize_release(rel.manifest, rel.manifest_len, source_of, &ctx, &g_game, ws_dest, &ws_bundle, &why));
        if (why) { fprintf(stderr, "waw ws materialize: %s\n", why); free(why); why = NULL; }
        CHECK(sh_unit_of_many(&ws_bundle, ws_dest, ws_roots, 2, &env, ws_batch, &why));
        if (why) { fprintf(stderr, "waw ws unit_of_many: %s\n", why); free(why); why = NULL; }
        CHECK(!strcmp(ws_batch[0].hash, batch[0].hash) && !strcmp(ws_batch[1].hash, batch[1].hash));
        sh_unit_free(&ws_batch[0]);
        sh_unit_free(&ws_batch[1]);
        sh_mb_free(&ws_bundle);
    }
    sh_unit_free(&rel);
    sh_unit_free(&batch[0]);
    sh_unit_free(&batch[1]);
    sh_unit_free(&batch[2]);
    sh_mb_free(&b);
}

/* Batch sh_unit_of_many parity with sh_unit_of (manifests, hashes, absent_root handling, count==0, error cleanup)
 * AND unit closure parity on a (my copy) respelled .bmodel + .bmd6model mod. */
static void test_unit_of_many_and_respelled(const char *top)
{
    char folder[MAX_PATH * 2], copy_dir[MAX_PATH * 2], *why = NULL;
    sh_mb_bundle b, cb;
    sh_unit_env env = make_env();
    const char *roots[7] = {
        "mods/" SALT "/crate",
        "mods/" SALT "/missing_entity",
        SH_UNIT_ROOT_SUPPORT,
        SH_UNIT_ROOT_MAP,
        "mods/" SALT "/barrel_row",
        "rule/no-such-rule",
        "asset/materials/crate_skin"
    };
    sh_unit many[7], single;
    size_t i, k;

    memset(many, 0, sizeof many);
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\many_src", top);
    write_pack(folder);
    if (!build(folder, &b)) return;

    /* count == 0 succeeds immediately */
    CHECK(sh_unit_of_many(&b, folder, NULL, 0, &env, NULL, &why) && !why);

    /* Mixed batch of present + absent roots matches individual sh_unit_of calls byte-for-byte. */
    CHECK(sh_unit_of_many(&b, folder, roots, 7, &env, many, &why) && !why);
    if (why) { fprintf(stderr, "many: %s\n", why); free(why); why = NULL; }
    for (i = 0; i < 7; i++) {
        int got = sh_unit_of(&b, folder, roots[i], &env, &single, &why);
        free(why); why = NULL;
        if (!got) {
            CHECK(single.absent_root && many[i].absent_root && !many[i].manifest);
        } else {
            CHECK(!many[i].absent_root && many[i].kind == single.kind && many[i].empty == single.empty);
            CHECK(many[i].root && single.root && !strcmp(many[i].root, single.root));
            CHECK(!strcmp(many[i].hash, single.hash) && many[i].manifest_len == single.manifest_len);
            CHECK(many[i].manifest && !memcmp(many[i].manifest, single.manifest, single.manifest_len));
            CHECK(many[i].files == single.files && many[i].pointers == single.pointers && many[i].bytes == single.bytes);
            CHECK(!strcmp(many[i].spelled, single.spelled));
            for (k = 0; k < b.file_count; k++) CHECK(many[i].keep[k] == single.keep[k]);
        }
        sh_unit_free(&single);
        sh_unit_free(&many[i]);
    }

    /* Modifying a kept file of a later root fails the batch cleanly and zeroes all outputs. */
    Sleep(30);
    put_binary(folder, "images\\barrel_d.bimage", NULL, 3000, 99);
    CHECK(!sh_unit_of_many(&b, folder, roots, 7, &env, many, &why));
    CHECK(why && strstr(why, "changed since the mod was built"));
    free(why); why = NULL;
    for (i = 0; i < 7; i++) CHECK(!many[i].manifest && !many[i].root && !many[i].keep && !many[i].absent_root);
    sh_mb_free(&b);

    /* Respelled (my copy) mod with cooked .bmodel + .bmd6model slices cleanly with all respelled dependencies kept. */
    _snprintf_s(copy_dir, sizeof copy_dir, _TRUNCATE, "%s\\many_respelled", top);
    mt_write(copy_dir, "mod.json", "{\"name\": \"WaW Copy\"}");
    write_test_bmodel(copy_dir, "meshes\\bazooka\\pickup.bmodel",
                      "mods/waw2016p/surfaces/pickup/mc_mtl_usa_bazooka");
    write_test_bmd6model(copy_dir, "meshes\\bazooka\\view.bmd6model",
                         "md6/mods/waw2016p/bazooka/view.md6skl",
                         "mods/waw2016p/surfaces/gun/mtl_usa_bazooka_view");
    put_binary(copy_dir, "meshes\\bazooka\\view.bmd6skl", NULL, 64, 1);
    put_binary(copy_dir, "animations\\bazooka\\view.md6skl\\_default.bmd6anim", NULL, 64, 2);
    mt_write(copy_dir, "meshes\\bazooka\\view.md6.decl",
             "{\n\tinit {\n\t\tmesh \"meshes/bazooka/view.md6mesh\"\n\t}\n}\n");
    mt_write(copy_dir, "materials\\surfaces\\pickup\\mc_mtl_usa_bazooka.decl", "{\n}\n");
    mt_write(copy_dir, "materials\\surfaces\\gun\\mtl_usa_bazooka_view.decl", "{\n}\n");
    mt_write(copy_dir, "entities\\bazooka.decl",
             "{\n\tedit = {\n\t\trenderModelInfo = {\n\t\t\tmodel = \"meshes/bazooka/pickup.lwo\";\n\t\t}\n"
             "\t\tdef = \"meshes/bazooka/view.md6\";\n\t}\n}\n");
    memset(&cb, 0, sizeof cb);
    CHECK(sh_mb_build(copy_dir, "copyslt1", &g_game, &cb) && !cb.errors);
    if (!cb.errors) {
        const char *croots[1] = { "entities/bazooka" };
        sh_unit cu = {0};
        CHECK(sh_unit_of_many(&cb, copy_dir, croots, 1, &env, &cu, &why) && !why);
        if (why) { fprintf(stderr, "respelled unit_of_many: %s\n", why); free(why); why = NULL; }
        CHECK(!strcmp(cu.spelled, "waw2016p"));
        CHECK(kept(&cb, &cu, "materials/surfaces/pickup/mc_mtl_usa_bazooka.decl") == 1);
        CHECK(kept(&cb, &cu, "materials/surfaces/gun/mtl_usa_bazooka_view.decl") == 1);
        CHECK(kept(&cb, &cu, "meshes/bazooka/view.bmd6skl") == 1);
        CHECK(kept(&cb, &cu, "animations/bazooka/view.md6skl/_default.bmd6anim") == 1);
        sh_unit_free(&cu);
    }
    sh_mb_free(&cb);
}

static void test_modules(const char *top)
{
    const char *keys[]={"arena","arena/annex","a-b","a_b"};
    char folder[MAX_PATH*2],path[512],text[1024],names[4][128];
    sh_mb_bundle b,load;
    snprintf(folder,sizeof folder,"%s\\module_pack",top);
    write_modjson(folder);
    for(int i=0;i<4;i++){
        snprintf(names[i],128,"maps/modules/mods/" SALT "/%s.decl",keys[i]);
        snprintf(path,sizeof path,"map-modules/%s.decl",keys[i]);
        snprintf(text,sizeof text,"{\n type module\n title \"Hall %d\"\n source room\n finish \"materials/wall%d\"\n environment \"environments/env%d\"\n size { 2048, 2048, 512 }\n portals %s\n ambient true\n}\n",i,i,i,i?"four_way":"none");
        for(char *p=path;*p;p++)if(*p=='/')*p='\\';
        mt_write(folder,path,text);
        snprintf(path,sizeof path,"environments\\env%d.decl",i);
        snprintf(text,sizeof text,"{\n inherit { default }\n renderParms { fogScale 0.001 }\n}\n");
        mt_write(folder,path,text);
        snprintf(path,sizeof path,"materials\\wall%d.decl",i);
        snprintf(text,sizeof text,"{\ndiffusemap \"mods/" SALT "/wall%d_d.tga\"\n}\n",i);
        mt_write(folder,path,text);
        snprintf(path,sizeof path,"images\\wall%d_d.bimage",i);
        put_binary(folder,path,NULL,220+i,3);
        snprintf(path,sizeof path,"scripts\\room%d.lua",i);
        if (i == 0) snprintf(text,sizeof text,"api = 1\nlocal w=require('world')\nw.register_module('%s',{})\n",keys[i]);
        else snprintf(text,sizeof text,"api = 1\nowns(\"map-modules/%s\")\non.tick(function() end)\n",keys[i]);
        mt_write(folder,path,text);
        snprintf(path,sizeof path,"map-modules/%s/mover_%d.bcm",keys[i],i);
        for(char *p=path;*p;p++)if(*p=='/')*p='\\';
        put_binary(folder,path,NULL,140+i,7);
    }
    if(!build(folder,&b))return;
    char *cause=NULL;
    CHECK(sh_mb_write(&b,folder,&cause));free(cause);cause=NULL;
    CHECK(sh_mb_load_folder(folder,&load));sh_mb_free(&load);
    sh_unit_env env=make_env();
    sh_unit single={0};
    CHECK(sh_unit_of(&b,folder,names[0],&env,&single,&cause));
    if(cause){fprintf(stderr,"room unit: %s\n",cause); free(cause);cause=NULL;}
    if(single.manifest){
        sh_mb_bundle rebuilt={0};
        char dest[MAX_PATH*2];
        snprintf(dest,sizeof dest,"%s\\one_room",top);
        const char *part=single.manifest;size_t length=strlen(part);
        CHECK(sh_unit_compose(&part,&length,1,hud_source,folder,SALT,"Hall",&g_game,dest,&rebuilt,&cause));
        if(cause){fprintf(stderr,"room compose: %s\n",cause); free(cause);cause=NULL;}
        CHECK(rebuilt.file_count>0 && rebuilt.file_count<b.file_count);
        sh_mb_free(&rebuilt);
    }
    sh_unit_free(&single);
    for(int mask=0;mask<16;mask++){
        const char *roots[5];size_t nr=0;char *why=NULL;unsigned char *keep=NULL;
        for(int j=0;j<4;j++)if(mask&(1<<j))roots[nr++]=names[j];
        if(mask==1)roots[nr++]=names[0];
        CHECK(sh_unit_view(&b,folder,roots,nr,&keep,&why)&&keep);
        if(why)fprintf(stderr,"module view: %s\n",why);
        for(int j=0;keep&&j<4;j++){
            int expected=(mask>>j)&1;
            snprintf(path,sizeof path,"map-modules/%s.decl",keys[j]);CHECK(keep_at(&b,keep,path)==expected);
            snprintf(path,sizeof path,"map-modules/%s/_combo/world.bcm",keys[j]);CHECK(keep_at(&b,keep,path)==expected);
            snprintf(path,sizeof path,"map-modules/%s/mover_%d.bcm",keys[j],j);CHECK(keep_at(&b,keep,path)==expected);
            snprintf(path,sizeof path,"decls/snapmoduleinfo/%s.decl",keys[j]);CHECK(keep_at(&b,keep,path)==expected);
            snprintf(path,sizeof path,"materials/wall%d.decl",j);CHECK(keep_at(&b,keep,path)==expected);
            snprintf(path,sizeof path,"environments/env%d.decl",j);CHECK(keep_at(&b,keep,path)==expected);
            snprintf(path,sizeof path,"images/wall%d_d.bimage",j);CHECK(keep_at(&b,keep,path)==expected);
            snprintf(path,sizeof path,"map-modules/palettes/mega_blessed/%s.bmodel",keys[j]);CHECK(keep_at(&b,keep,path)==expected);
            snprintf(path,sizeof path,"scripts/room%d.lua",j);CHECK(keep_at(&b,keep,path)==expected);
        }
        free(keep);free(why);
    }
    sh_mb_free(&b);
}
#include "modunit_weapon.inc"
#include "enemy_placement_test.inc"

int main(void)
{
    char top[MAX_PATH];
    if (!mt_temp_dir("modunit", top, sizeof top)) { fprintf(stderr, "no temp folder\n"); return 1; }
    sh_mb_set_script_check(script_ok);
    test_enemy_placement(top);
    test_modules(top);
    test_keys();
    test_published_labels(top);
    test_editor_source(top);
    test_monitor_inheritance(top);
    test_closure(top);
    test_movie_pair(top);
    test_identity(top);
    test_proof(top);
    test_registry_edits(top);
    test_surface(top);
    test_object_stability(top);
    test_map_root(top);
    test_automatic_support(top);
    test_unowned_scripts(top);
    test_assets(top);
    test_boards(top);
    test_af_contacts(top);
    test_scripts(top);
    test_mod_share(top);
    test_compose(top);
    test_release(top);
    test_store(top);
    test_refs_and_view(top);
    test_kit_ownership(top);
    test_sidecar_sources(top);
    test_player_sources(top);
    test_player_skins(top);
    test_hud_units(top);
    test_hands_subwebs_and_recovery(top);
    sh_mb_set_sdk_compiler(sh_sdk_build_compile);
    test_weapon_rigs(top);
    sh_mb_set_sdk_compiler(NULL);
    test_weapon_references(top);
    test_unit_of_many_and_respelled(top);
    mt_remove_tree(top);
    if (failures) {
        fprintf(stderr, "modunit_test: %d check(s) failed\n", failures);
        return 1;
    }
    printf("modunit_test: all checks passed\n");
    return 0;
}
