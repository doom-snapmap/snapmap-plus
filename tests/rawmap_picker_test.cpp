// rawmap_picker_test -- the file types the File menu's rawmap dialogs offer: Load Rawmap lists .json and .zip,
// Save Rawmap As puts .zip first (proposing rawmap.zip) when the open map uses a mod, and the mod count is read from status.
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "../src/ui/webview/rawmap_picker.h"

static int g_failed, g_checks;
#define CHECK(expr) do {                                                         \
    g_checks++;                                                                  \
    if (!(expr)) {                                                               \
        fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
        g_failed++;                                                              \
    }                                                                            \
} while (0)

static bool offers(const sh_rawmap_picker::choice &c, const wchar_t *pattern)
{
    for (unsigned i = 0; i < c.count; ++i)
        if (!wcscmp(c.types[i].pattern, pattern)) return true;
    return false;
}

int main()
{
    using namespace sh_rawmap_picker;

    choice load = for_dialog(false, 0);
    CHECK(load.count == 4 && !wcscmp(load.types[0].pattern, L"*.json;*.zip"));
    CHECK(offers(load, L"*.zip") && offers(load, L"*.json") && offers(load, L"*.*"));
    CHECK(load.file_name == nullptr);
    /* The open map's mods do not change what can be loaded. */
    choice load_mods = for_dialog(false, 3);
    CHECK(load_mods.count == load.count && !wcscmp(load_mods.types[0].pattern, load.types[0].pattern));

    choice plain = for_dialog(true, 0);
    CHECK(!wcscmp(plain.types[0].pattern, L"*.json") && offers(plain, L"*.zip"));
    CHECK(!wcscmp(plain.extension, L"json") && !wcscmp(plain.file_name, L"rawmap.json"));

    choice modded = for_dialog(true, 2);
    CHECK(!wcscmp(modded.types[0].pattern, L"*.zip") && offers(modded, L"*.json"));
    CHECK(!wcscmp(modded.extension, L"zip") && !wcscmp(modded.file_name, L"rawmap.zip"));
    CHECK(wcsstr(modded.types[0].label, L"with its mods") != nullptr);
    CHECK(wcsstr(modded.types[1].label, L"without its mods") != nullptr);

    /* A prefab's export is always a ZIP; import also takes the .json of an extracted one. */
    choice pexport = for_prefab_dialog(true);
    CHECK(!wcscmp(pexport.types[0].pattern, L"*.zip") && !wcscmp(pexport.types[0].label, L"Prefab export (*.zip)"));
    CHECK(!wcscmp(pexport.extension, L"zip") && pexport.file_name == nullptr);   /* the caller proposes "<name>.zip" */
    choice pimport = for_prefab_dialog(false);
    CHECK(!wcscmp(pimport.types[0].pattern, L"*.zip;*.json") && !wcscmp(pimport.types[0].label, L"Prefab exports (*.zip, *.json)"));
    CHECK(offers(pimport, L"*.*") && pimport.file_name == nullptr);

    CHECK(map_mods_from_status("{\"load\":\"a\",\"mapMods\":2}") == 2);
    CHECK(map_mods_from_status("{\"load\":\"a\",\"mapMods\":0}") == 0);
    CHECK(map_mods_from_status("{\"load\":\"a\"}") == 0);     /* an older backend */
    CHECK(map_mods_from_status(nullptr) == 0);

    /* Each dialog keeps its own folder; the prefab ones start in Downloads, the rawmap ones in the rawmaps folder. */
    CHECK(!strcmp(folder_config_key(KIND_PREFAB_EXPORT), "dialogs.prefab_export"));
    CHECK(!strcmp(folder_config_key(KIND_PREFAB_IMPORT), "dialogs.prefab_import"));
    CHECK(!strcmp(folder_config_key(KIND_RAWMAP_SAVE), "dialogs.rawmap_save"));
    CHECK(!strcmp(folder_config_key(KIND_RAWMAP_LOAD), "dialogs.rawmap_load"));
    CHECK(!strcmp(folder_config_key(KIND_ASSET_EXPORT), "dialogs.asset_export"));
    CHECK(default_folder(KIND_ASSET_EXPORT) == FOLDER_DOWNLOADS);

    /* The Assets tab's Export: the written file's type first, then All files; unknown extensions offer All files. */
    choice glb = for_asset_export(L"glb");
    CHECK(glb.count == 2 && !wcscmp(glb.types[0].pattern, L"*.glb") && !wcscmp(glb.types[1].pattern, L"*.*"));
    CHECK(!wcscmp(glb.extension, L"glb"));
    choice wem = for_asset_export(L"WEM");
    CHECK(wem.count == 2 && !wcscmp(wem.types[0].label, L"Wwise media (*.wem)"));
    choice odd = for_asset_export(L"tga$x");
    CHECK(odd.count == 1 && !wcscmp(odd.types[0].pattern, L"*.*") && !wcscmp(odd.extension, L"tga$x"));
    CHECK(extension_of(L"imp.glb") == L"glb" && extension_of(L"box.lwo.glb") == L"glb");
    CHECK(extension_of(L"textures\\a.b\\name") == L"" && extension_of(L"name.") == L"" && extension_of(L"name") == L"");
    CHECK(rawmaps_folder(L"C:\\profile") == L"C:\\profile\\rawmaps");
    CHECK(rawmaps_folder(L"").empty());
    CHECK(folder_config_key(9) == nullptr);
    CHECK(default_folder(KIND_PREFAB_EXPORT) == FOLDER_DOWNLOADS && default_folder(KIND_PREFAB_IMPORT) == FOLDER_DOWNLOADS);
    CHECK(default_folder(KIND_RAWMAP_SAVE) == FOLDER_RAWMAPS && default_folder(KIND_RAWMAP_LOAD) == FOLDER_RAWMAPS);

    CHECK(folder_of(L"C:\\Users\\a\\Downloads\\stairs.zip") == L"C:\\Users\\a\\Downloads");
    CHECK(folder_of(L"D:\\stairs.zip") == L"D:\\");
    CHECK(folder_of(L"stairs.zip") == L"");

    /* The kept folder round-trips through config.json as a JSON string, non-ASCII included. */
    const std::wstring folder_plain = L"C:\\Users\\a\\Downloads";
    CHECK(folder_to_config(folder_plain) == "\"C:\\\\Users\\\\a\\\\Downloads\"");
    std::wstring back;
    CHECK(folder_from_config(folder_to_config(folder_plain).c_str(), back) && back == folder_plain);
    const std::wstring accented = L"C:\\Users\\Jos\u00e9\\T\u00e9l\u00e9chargements \"x\"";
    CHECK(folder_from_config(folder_to_config(accented).c_str(), back) && back == accented);
    CHECK(folder_from_config("\"C:\\\\Users\\\\Jos\xc3\xa9\"", back) && back == L"C:\\Users\\Jos\u00e9");   /* UTF-8 as stored */
    CHECK(folder_from_config("  \"D:\\/x\"", back) && back == L"D:/x");
    CHECK(!folder_from_config("\"\"", back) && back.empty());     /* the default: nothing kept yet */
    CHECK(!folder_from_config("null", back));
    CHECK(!folder_from_config("\"unterminated", back));
    CHECK(!folder_from_config("\"bad \\q\"", back));
    CHECK(!folder_from_config(nullptr, back));

    /* Install's one dialog: a picked mod.json installs its folder, a ZIP is itself. */
    CHECK(wcscmp(kModInstall.pattern, L"*.zip;mod.json") == 0);
    CHECK(install_target(L"C:\\Users\\a\\Downloads\\bare-hands\\mod.json") == L"C:\\Users\\a\\Downloads\\bare-hands");
    CHECK(install_target(L"C:\\Users\\a\\Downloads\\bare-hands\\MOD.JSON") == L"C:\\Users\\a\\Downloads\\bare-hands");
    CHECK(install_target(L"D:\\mod.json") == L"D:\\");
    CHECK(install_target(L"C:\\Users\\a\\Downloads\\pack.zip") == L"C:\\Users\\a\\Downloads\\pack.zip");
    CHECK(install_target(L"C:\\Users\\a\\x\\notmod.json") == L"C:\\Users\\a\\x\\notmod.json");

    printf("rawmap_picker_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
