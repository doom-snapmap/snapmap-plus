// prefab_host_test -- the WebView host's Prefabs tab decisions (prefab_host.h): Create's precheck, a prefab's
// kind from its file's top-level ~type, live usage posted only when changed, names Windows can hold, and a move
// between folders that keeps a prefab an earlier release saved together with its details file.
#include <direct.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <set>
#include <string>

#include "../src/ui/webview/prefab_host.h"

static int g_failed, g_checks;
#define CHECK(expr) do {                                                         \
    g_checks++;                                                                  \
    if (!(expr)) {                                                               \
        fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
        g_failed++;                                                              \
    }                                                                            \
} while (0)

static std::string type_of(const std::string &text) { return sh_prefab_host::top_type_of_tail(text.data(), text.size()); }

/* A stand-in file system for move_with_sidecar: a set of paths, a move that fails like MoveFileW does (missing
 * source, taken destination), and one path whose move can be made to fail. */
struct fake_fs {
    std::set<std::string> files;
    std::string refuse;   /* a move of this source fails */
    int moves = 0;
    bool exists(const std::string &p) const { return files.count(p) != 0; }
    bool move(const std::string &a, const std::string &b)
    {
        moves++;
        if (a == refuse || !files.count(a) || files.count(b)) return false;
        files.erase(a);
        files.insert(b);
        return true;
    }
    int run(const std::string &from, const std::string &to)
    {
        return sh_prefab_host::move_with_sidecar(from, to,
            [this](const std::string &p) { return exists(p); },
            [this](const std::string &a, const std::string &b) { return move(a, b); });
    }
};

static bool on_disk(const std::string &p)
{
    FILE *f = fopen(p.c_str(), "rb");
    if (f) fclose(f);
    return f != nullptr;
}
static void write_file(const std::string &p)
{
    FILE *f = fopen(p.c_str(), "wb");
    if (f) { fputs("{}", f); fclose(f); }
}

int main()
{
    using namespace sh_prefab_host;

    const int sel[] = { 61, 68, 69 };
    CHECK(create_precheck(sel, 0, 61, true) == CREATE_EMPTY);
    CHECK(create_precheck(sel, 0, -1, false) == CREATE_EMPTY);
    CHECK(create_precheck(sel, 3, -1, true) == CREATE_NO_HOVER);
    CHECK(create_precheck(sel, 3, 70, true) == CREATE_HOVER_UNSELECTED);   /* the hovered entity is not selected */
    CHECK(create_precheck(sel, 3, 68, true) == CREATE_GO);
    CHECK(create_precheck(sel, 3, -1, false) == CREATE_GO);                /* no hover read: the copy check decides */

    /* An object prefab as the engine writes it: nested "~type"s first, the top-level one second to last. */
    const std::string object =
        "{\"cameraYaw\":0,\"entities\":[{\"entityDef\":{\"~type\":\"idSnapEntity\"}}],\"grabDistance\":128,"
        "\"~type\":\"idSnapEntityPrefab\",\"~version\":0}";
    CHECK(type_of(object) == "idSnapEntityPrefab");
    CHECK(!strcmp(kind_of_type(type_of(object)), "objects"));

    /* A module prefab without a block is a module prefab. */
    const std::string module_bare = "{\"instances\":[{\"moduleName\":\"a\"}],\"version\":111,\"~type\":\"idSnapMap\",\"~version\":111}";
    CHECK(type_of(module_bare) == "idSnapMap");
    CHECK(!strcmp(kind_of_type(type_of(module_bare)), "modules"));

    /* With the block after the engine's members: the block is left out, whatever it says. */
    const std::string module_block = module_bare.substr(0, module_bare.size() - 1) +
        ",\n\"snapmap-plus\":{\"format\":3,\"description\":\"\",\"tags\":[],\"mods\":[],\"summary\":{\"kind\":\"modules\",\"~type\":\"x\"}}}";
    CHECK(type_of(module_block) == "idSnapMap");
    const std::string object_block = object.substr(0, object.size() - 1) +
        ",\n\"snapmap-plus\":{\"format\":3,\"description\":\"\",\"tags\":[],\"mods\":[],\"summary\":{\"kind\":\"modules\"}}}";
    CHECK(!strcmp(kind_of_type(type_of(object_block)), "objects"));         /* the file's type wins over a block's kind */

    /* Only a tail was read: the last "~type" before the block is still the top-level one. */
    std::string tail = module_block.substr(module_block.find("\"version\""));
    CHECK(type_of(tail) == "idSnapMap");
    CHECK(type_of("") == "" && type_of("{\"a\":1}") == "");
    CHECK(!strcmp(kind_of_type("idSnapSomething"), ""));

    usage_gate gate;
    CHECK(gate.changed("{\"usage\":[1]}", ",\"held\":null"));                 /* the first value is always posted */
    CHECK(!gate.changed("{\"usage\":[1]}", ",\"held\":null"));                /* nothing changed: nothing posted */
    CHECK(gate.changed("{\"usage\":[2]}", ",\"held\":null"));                 /* the map changed */
    CHECK(gate.changed("{\"usage\":[2]}", ",\"held\":{\"name\":\"Stairs\"}"));  /* picked up */
    CHECK(!gate.changed("{\"usage\":[2]}", ",\"held\":{\"name\":\"Stairs\"}"));
    CHECK(gate.changed("{\"usage\":[2]}", ",\"held\":null"));                 /* Space or Esc */

    CHECK(valid_name("AirLock Door"));
    CHECK(valid_name("J\xc3\xb6rg's crates"));                         /* UTF-8 is fine */
    CHECK(valid_name("con2") && valid_name("CONSOLE") && valid_name("v1.2"));
    CHECK(!valid_name("") && !valid_name(std::string(201, 'a')));
    for (const char *bad : { "a<b", "a>b", "a:b", "a\"b", "a/b", "a\\b", "a|b", "a?b", "a*b", "a\tb" })
        CHECK(!valid_name(bad));
    CHECK(!valid_name("..") && !valid_name("a..b") && !valid_name("ends.") && !valid_name("ends "));
    for (const char *dev : { "CON", "con", "Prn", "AUX", "nul", "COM1", "com9", "LPT0", "lpt3", "CON.json", "nul .txt" })
        CHECK(!valid_name(dev));

    /* The details file older releases kept beside a prefab. */
    CHECK(sidecar_path("prefabs/Doors/door.json") == "prefabs/Doors/door.meta.json");
    CHECK(sidecar_path("a.b.json") == "a.b.meta.json");
    CHECK(sidecar_path("door.txt") == "" && sidecar_path(".json") == "" && sidecar_path("") == "");

    /* A prefab with its details in its own file: one file moves, into a folder and back to the root. */
    {
        fake_fs fs;
        fs.files = { "p/door.json" };
        CHECK(fs.run("p/door.json", "p/Doors/door.json") == MOVE_OK);
        CHECK(fs.exists("p/Doors/door.json") && !fs.exists("p/door.json") && fs.moves == 1);
        CHECK(fs.run("p/Doors/door.json", "p/door.json") == MOVE_OK && fs.exists("p/door.json") && fs.files.size() == 1);
    }
    /* A prefab an earlier release saved: the details file goes with it, into a folder, between folders, back. */
    {
        fake_fs fs;
        fs.files = { "p/old.json", "p/old.meta.json", "p/other.json" };
        CHECK(fs.run("p/old.json", "p/A/old.json") == MOVE_OK);
        CHECK(fs.exists("p/A/old.json") && fs.exists("p/A/old.meta.json") && !fs.exists("p/old.json") && !fs.exists("p/old.meta.json"));
        CHECK(fs.run("p/A/old.json", "p/B/old.json") == MOVE_OK && fs.exists("p/B/old.json") && fs.exists("p/B/old.meta.json"));
        CHECK(fs.run("p/B/old.json", "p/old.json") == MOVE_OK && fs.exists("p/old.json") && fs.exists("p/old.meta.json"));
        CHECK(fs.exists("p/other.json") && fs.files.size() == 3);   /* nothing else was touched */
    }
    /* The destination holds a prefab of that name: nothing moves. */
    {
        fake_fs fs;
        fs.files = { "p/old.json", "p/old.meta.json", "p/A/old.json" };
        CHECK(fs.run("p/old.json", "p/A/old.json") == MOVE_FAILED);
        CHECK(fs.exists("p/old.json") && fs.exists("p/old.meta.json") && fs.exists("p/A/old.json") && fs.files.size() == 3);
    }
    /* The destination holds another prefab's details file of that name: refused before anything moves, so the
     * prefab never takes details that are not its own. */
    {
        fake_fs fs;
        fs.files = { "p/old.json", "p/A/old.meta.json" };
        CHECK(fs.run("p/old.json", "p/A/old.json") == MOVE_SIDECAR_TAKEN);
        CHECK(fs.exists("p/old.json") && fs.exists("p/A/old.meta.json") && fs.moves == 0);
    }
    /* The details file cannot move (another program holds it): the prefab goes back, both stay together. */
    {
        fake_fs fs;
        fs.files = { "p/old.json", "p/old.meta.json" };
        fs.refuse = "p/old.meta.json";
        CHECK(fs.run("p/old.json", "p/A/old.json") == MOVE_FAILED);
        CHECK(fs.exists("p/old.json") && fs.exists("p/old.meta.json") && !fs.exists("p/A/old.json") && fs.files.size() == 2);
    }
    /* The prefab is missing or is not a prefab file: nothing moves. */
    {
        fake_fs fs;
        fs.files = { "p/gone.meta.json", "p/notes.txt" };
        CHECK(fs.run("p/gone.json", "p/A/gone.json") == MOVE_FAILED && fs.exists("p/gone.meta.json"));
        CHECK(fs.run("p/notes.txt", "p/A/notes.txt") == MOVE_FAILED && fs.exists("p/notes.txt"));
    }
    /* The same rule over real files. */
    {
        const char *tmp = getenv("TEMP");
        const std::string base = std::string(tmp && *tmp ? tmp : ".") + "/snapmap-prefab-host-test";
        const std::string sub = base + "/Doors";
        _mkdir(base.c_str());
        _mkdir(sub.c_str());
        for (const std::string &left : { base + "/old.json", base + "/old.meta.json", sub + "/old.json", sub + "/old.meta.json" })
            remove(left.c_str());
        write_file(base + "/old.json");
        write_file(base + "/old.meta.json");
        auto exists = [](const std::string &p) { return on_disk(p); };
        auto move = [](const std::string &a, const std::string &b) { return rename(a.c_str(), b.c_str()) == 0; };
        CHECK(move_with_sidecar(base + "/old.json", sub + "/old.json", exists, move) == MOVE_OK);
        CHECK(on_disk(sub + "/old.json") && on_disk(sub + "/old.meta.json") && !on_disk(base + "/old.json") && !on_disk(base + "/old.meta.json"));
        write_file(base + "/old.json");   /* a prefab of that name is now at the root */
        CHECK(move_with_sidecar(sub + "/old.json", base + "/old.json", exists, move) == MOVE_FAILED);
        CHECK(on_disk(sub + "/old.json") && on_disk(sub + "/old.meta.json"));
        remove((base + "/old.json").c_str());
        CHECK(move_with_sidecar(sub + "/old.json", base + "/old.json", exists, move) == MOVE_OK);
        CHECK(on_disk(base + "/old.json") && on_disk(base + "/old.meta.json") && !on_disk(sub + "/old.json") && !on_disk(sub + "/old.meta.json"));
        remove((base + "/old.json").c_str());
        remove((base + "/old.meta.json").c_str());
        _rmdir(sub.c_str());
        _rmdir(base.c_str());
    }
    /* A folder or prefab name that would leave prefabs/ never reaches a path: the move refuses it first. */
    for (const char *escape : { "..", "..\\..", "../x", "a/b", "a\\b", "C:x", "sub\\..\\.." })
        CHECK(!valid_name(escape));

    if (g_failed) { fprintf(stderr, "prefab_host_test: %d of %d checks failed\n", g_failed, g_checks); return 1; }
    printf("prefab_host_test: %d checks passed\n", g_checks);
    return 0;
}
