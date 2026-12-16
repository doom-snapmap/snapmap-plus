#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "config.h"
#include "config_json.h"

static int read_string(const char *key, char *out, int capacity)
{
    char *value = sh_config_get_text(key);
    size_t n = value ? strlen(value) : 0;
    if (!value || capacity <= 0 || n >= (size_t)capacity) { free(value); return -1; }
    memcpy(out, value, n + 1);
    free(value);
    return (int)n;
}

static int g_failed;
static unsigned long g_root_serial;

#define CHECK(expr) do {                                                        \
    if (!(expr)) {                                                              \
        fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
        g_failed++;                                                             \
    }                                                                           \
} while (0)

void backend_log(const char *line)
{
    (void)line;
}

static int make_temp_root(wchar_t *out, size_t capacity)
{
    wchar_t base[MAX_PATH];
    DWORD n = GetTempPathW((DWORD)(sizeof(base) / sizeof(base[0])), base);
    unsigned long pid = GetCurrentProcessId();
    unsigned long tick = GetTickCount() + ++g_root_serial;
    if (!n || n >= sizeof(base) / sizeof(base[0])) return 0;
    if (_snwprintf_s(out, capacity, _TRUNCATE, L"%sSnapmapPlusConfig-%lu-%lu",
                     base, pid, tick) < 0)
        return 0;
    return CreateDirectoryW(out, NULL) || GetLastError() == ERROR_ALREADY_EXISTS;
}

static int write_file(const wchar_t *path, const char *bytes, size_t length)
{
    FILE *file = NULL;
    if (_wfopen_s(&file, path, L"wb") != 0 || !file) return 0;
    if (length && fwrite(bytes, 1, length, file) != length) {
        fclose(file);
        return 0;
    }
    return fclose(file) == 0;
}

static int make_config_dir(const wchar_t *root, wchar_t *dir, wchar_t *path)
{
    _snwprintf_s(dir, MAX_PATH, _TRUNCATE, L"%s\\snapmap-plus", root);
    _snwprintf_s(path, MAX_PATH, _TRUNCATE, L"%s\\config.json", dir);
    return CreateDirectoryW(dir, NULL) || GetLastError() == ERROR_ALREADY_EXISTS;
}

static int file_exists(const wchar_t *path)
{
    DWORD attrs = GetFileAttributesW(path);
    return attrs != INVALID_FILE_ATTRIBUTES &&
           !(attrs & FILE_ATTRIBUTE_DIRECTORY);
}

static unsigned int count_files_with_prefix(const wchar_t *dir,
                                            const wchar_t *prefix)
{
    WIN32_FIND_DATAW found;
    HANDLE search;
    wchar_t pattern[MAX_PATH];
    size_t prefix_length = wcslen(prefix);
    unsigned int count = 0;
    _snwprintf_s(pattern, MAX_PATH, _TRUNCATE, L"%s\\*", dir);
    search = FindFirstFileW(pattern, &found);
    if (search == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!(found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
            wcsncmp(found.cFileName, prefix, prefix_length) == 0)
            count++;
    } while (FindNextFileW(search, &found));
    FindClose(search);
    return count;
}

static int read_file(const wchar_t *path, char **out, size_t *out_length)
{
    FILE *file = NULL;
    long length;
    char *bytes;
    if (_wfopen_s(&file, path, L"rb") != 0 || !file) return 0;
    if (fseek(file, 0, SEEK_END) != 0) { fclose(file); return 0; }
    length = ftell(file);
    if (length < 0 || fseek(file, 0, SEEK_SET) != 0) { fclose(file); return 0; }
    bytes = (char *)malloc((size_t)length + 1);
    if (!bytes) { fclose(file); return 0; }
    if (length && fread(bytes, 1, (size_t)length, file) != (size_t)length) {
        free(bytes);
        fclose(file);
        return 0;
    }
    fclose(file);
    bytes[length] = 0;
    *out = bytes;
    if (out_length) *out_length = (size_t)length;
    return 1;
}

static void cleanup_temp_root(const wchar_t *root)
{
    WIN32_FIND_DATAW found;
    HANDLE search;
    wchar_t config[MAX_PATH], dir[MAX_PATH], pattern[MAX_PATH];
    _snwprintf_s(dir, MAX_PATH, _TRUNCATE, L"%s\\snapmap-plus", root);
    _snwprintf_s(pattern, MAX_PATH, _TRUNCATE, L"%s\\*", dir);
    search = FindFirstFileW(pattern, &found);
    if (search != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(found.cFileName, L".") != 0 &&
                wcscmp(found.cFileName, L"..") != 0 &&
                !(found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                _snwprintf_s(config, MAX_PATH, _TRUNCATE,
                             L"%s\\%s", dir, found.cFileName);
                DeleteFileW(config);
            }
        } while (FindNextFileW(search, &found));
        FindClose(search);
    }
    RemoveDirectoryW(dir);
    RemoveDirectoryW(root);
}

static void test_first_run_creates_defaults_and_getter_contract(void)
{
    wchar_t root[MAX_PATH], path[MAX_PATH];
    char *disk = NULL;
    char value[32];
    char short_buffer[4] = { 'X', 'X', 'X', 0 };
    size_t disk_length = 0;
    unsigned int flags = 99;
    int enabled = 0;
    int needed;
    const char *expected =
        "{\n"
        "  \"schema_version\": 1,\n"
        "  \"settings\": {\n"
        "    \"theme\": \"light\",\n"
        "    \"entities.show_hidden\": false,\n"
        "    \"entities.selection_mode\": \"off\",\n"
        "    \"navmesh.enabled\": true,\n"
        "    \"navmesh.preview\": true,\n"
        "    \"navmesh.embed_in_saved_maps\": true,\n"
        "    \"prefabs.open_folders\": [],\n"
        "    \"timelines.open_folders\": [],\n"
        "    \"mods.collapsed_groups\": [],\n"
        "    \"mods.store\": \"https://api.snapmapplus.com\",\n"
        "    \"mods.scripted_maps\": true,\n"
        "    \"dialogs.prefab_export\": \"\",\n"
        "    \"dialogs.prefab_import\": \"\",\n"
        "    \"dialogs.rawmap_save\": \"\",\n"
        "    \"dialogs.rawmap_load\": \"\",\n"
        "    \"dialogs.asset_export\": \"\"\n"
        "  }\n"
        "}\n";

    CHECK(make_temp_root(root, MAX_PATH));
    sh_config_test_reset();
    sh_config_test_set_local_appdata(root);

    CHECK(sh_config_init() == 1);
    _snwprintf_s(path, MAX_PATH, _TRUNCATE,
                 L"%s\\snapmap-plus\\config.json", root);
    CHECK(read_file(path, &disk, &disk_length));
    CHECK(disk_length == strlen(expected));
    CHECK(disk && strcmp(disk, expected) == 0);

    needed = sh_config_get_json("theme", NULL, 0, &flags);
    CHECK(needed == 7);
    CHECK(flags == 0);
    CHECK(sh_config_get_json("theme", short_buffer,
                             (int)sizeof(short_buffer), NULL) == 7);
    CHECK(short_buffer[0] == 'X');
    CHECK(sh_config_get_json("theme", value, (int)sizeof(value), NULL) == 7);
    CHECK(strcmp(value, "\"light\"") == 0);
    CHECK(read_string("theme", value, (int)sizeof(value)) == 5);
    CHECK(strcmp(value, "light") == 0);
    CHECK(sh_config_get_json("entities.show_hidden", value,
                             (int)sizeof(value), NULL) == 5);
    CHECK(strcmp(value, "false") == 0);
    CHECK(sh_config_get_json("entities.selection_mode", value,
                             (int)sizeof(value), NULL) == 5);
    CHECK(strcmp(value, "\"off\"") == 0);
    CHECK(sh_config_get_bool("navmesh.enabled", &enabled, &flags) == 1);
    CHECK(enabled == 1);
    CHECK(flags == 0);
    CHECK(sh_config_get_bool("theme", &enabled, NULL) == 0);
    CHECK(sh_config_get_bool("missing", &enabled, NULL) == 0);
    CHECK(sh_config_get_json("missing", value, (int)sizeof(value), NULL) < 0);

    free(disk);
    sh_config_test_reset();
    cleanup_temp_root(root);
}

static void test_loads_existing_theme_without_rewriting(void)
{
    wchar_t root[MAX_PATH], dir[MAX_PATH], path[MAX_PATH];
    char value[16];
    char *disk = NULL;
    size_t disk_length = 0;
    const char existing[] =
        "{\"schema_version\":1,\"future_root\":{\"enabled\":true},"
        "\"settings\":{\"future_array\":[1,null],\"theme\":\"dark\","
        "\"entities.show_hidden\":false,"
        "\"entities.selection_mode\":\"off\","
        "\"navmesh.enabled\":true,\"navmesh.preview\":true,\"navmesh.embed_in_saved_maps\":true,\"prefabs.open_folders\":[],\"timelines.open_folders\":[],\"mods.collapsed_groups\":[],\"mods.store\":\"https://api.snapmapplus.com\",\"mods.scripted_maps\":true,\"dialogs.prefab_export\":\"\",\"dialogs.prefab_import\":\"\",\"dialogs.rawmap_save\":\"\",\"dialogs.rawmap_load\":\"\",\"dialogs.asset_export\":\"\"}}";

    CHECK(make_temp_root(root, MAX_PATH));
    CHECK(make_config_dir(root, dir, path));
    CHECK(write_file(path, existing, sizeof(existing) - 1));
    sh_config_test_reset();
    sh_config_test_set_local_appdata(root);

    CHECK(sh_config_init() == 1);
    CHECK(read_string("theme", value, (int)sizeof(value)) == 4);
    CHECK(strcmp(value, "dark") == 0);
    CHECK(read_file(path, &disk, &disk_length));
    CHECK(disk_length == sizeof(existing) - 1);
    CHECK(disk && memcmp(disk, existing, sizeof(existing) - 1) == 0);

    free(disk);
    sh_config_test_reset();
    cleanup_temp_root(root);
}

static void test_sets_valid_theme_and_preserves_unknown_values(void)
{
    wchar_t root[MAX_PATH], dir[MAX_PATH], path[MAX_PATH];
    char value[16];
    char *disk = NULL;
    const char existing[] =
        "{"
        "\"schema_version\":1,"
        "\"future_root\":null,"
        "\"settings\":{"
        "\"future_bool\":true,"
        "\"future_number\":1.25e2,"
        "\"future_string\":\"kept\","
        "\"future_array\":[1,false],"
        "\"future_object\":{\"nested\":\"yes\"},"
        "\"future_null\":null,"
        "\"theme\":\"light\","
        "\"entities.show_hidden\":false,"
        "\"entities.selection_mode\":\"off\","
        "\"navmesh.enabled\":true,\"navmesh.preview\":true,\"navmesh.embed_in_saved_maps\":true,\"prefabs.open_folders\":[],\"timelines.open_folders\":[],\"mods.collapsed_groups\":[],\"mods.store\":\"https://api.snapmapplus.com\",\"mods.scripted_maps\":true,\"dialogs.prefab_export\":\"\",\"dialogs.prefab_import\":\"\",\"dialogs.rawmap_save\":\"\",\"dialogs.rawmap_load\":\"\",\"dialogs.asset_export\":\"\""
        "}"
        "}";

    CHECK(make_temp_root(root, MAX_PATH));
    CHECK(make_config_dir(root, dir, path));
    CHECK(write_file(path, existing, sizeof(existing) - 1));
    sh_config_test_reset();
    sh_config_test_set_local_appdata(root);
    CHECK(sh_config_init() == 1);

    CHECK(sh_config_set_json("theme", "\"dark\"") == SH_CONFIG_SET_PERSISTED);
    CHECK(read_string("theme", value, (int)sizeof(value)) == 4);
    CHECK(strcmp(value, "dark") == 0);
    CHECK(sh_config_set_json("missing", "\"dark\"") == SH_CONFIG_SET_REJECTED);
    CHECK(sh_config_set_json("theme", "true") == SH_CONFIG_SET_REJECTED);
    CHECK(sh_config_set_json("theme", "\"system\"") == SH_CONFIG_SET_REJECTED);
    CHECK(sh_config_set_json("theme", "\"dark\" trailing") == SH_CONFIG_SET_REJECTED);

    CHECK(read_file(path, &disk, NULL));
    CHECK(disk && strstr(disk, "\"theme\": \"dark\"") != NULL);
    CHECK(disk && strstr(disk, "\"future_root\": null") != NULL);
    CHECK(disk && strstr(disk, "\"future_bool\": true") != NULL);
    CHECK(disk && strstr(disk, "\"future_number\": 1.25e2") != NULL);
    CHECK(disk && strstr(disk, "\"future_string\": \"kept\"") != NULL);
    CHECK(disk && strstr(disk, "\"future_array\": [1,false]") != NULL);
    CHECK(disk && strstr(disk, "\"future_object\": {\"nested\":\"yes\"}") != NULL);
    CHECK(disk && strstr(disk, "\"future_null\": null") != NULL);
    if (disk) {
        const char *theme_position = strstr(disk, "\"theme\": \"dark\"");
        const char *hidden_position = strstr(
            disk, "\"entities.show_hidden\": false");
        const char *mode_position = strstr(
            disk, "\"entities.selection_mode\": \"off\"");
        const char *enabled_position = strstr(
            disk, "\"navmesh.enabled\": true");
        const char *future_position = strstr(disk, "\"future_bool\": true");
        CHECK(theme_position != NULL);
        CHECK(hidden_position != NULL);
        CHECK(mode_position != NULL);
        CHECK(enabled_position != NULL);
        CHECK(future_position != NULL);
        if (theme_position && hidden_position && mode_position &&
            enabled_position && future_position)
            CHECK(theme_position < hidden_position &&
                  hidden_position < mode_position &&
                  mode_position < enabled_position &&
                  enabled_position < future_position);
    }

    free(disk);
    sh_config_test_reset();
    cleanup_temp_root(root);
}

static void test_repairs_missing_and_invalid_registered_values(void)
{
    static const char *documents[] = {
        "{\"schema_version\":1,\"future\":true}",
        "{\"schema_version\":1,\"settings\":{\"future\":42}}",
        "{\"schema_version\":1,\"settings\":{\"theme\":\"system\",\"future\":42}}",
        "{\"schema_version\":1,\"settings\":{\"theme\":false,\"future\":42}}",
        "{\"schema_version\":1,\"settings\":{\"theme\":\"light\","
        "\"entities.show_hidden\":\"yes\","
        "\"entities.selection_mode\":\"off\","
        "\"navmesh.enabled\":true,\"navmesh.preview\":true,\"navmesh.embed_in_saved_maps\":true,\"prefabs.open_folders\":[],\"timelines.open_folders\":[],\"mods.collapsed_groups\":[],\"mods.store\":\"https://api.snapmapplus.com\",\"mods.scripted_maps\":true,\"dialogs.prefab_export\":\"\",\"dialogs.prefab_import\":\"\",\"dialogs.rawmap_save\":\"\",\"dialogs.rawmap_load\":\"\",\"dialogs.asset_export\":\"\",\"future\":42}}",
        "{\"schema_version\":1,\"settings\":{\"theme\":\"light\","
        "\"entities.show_hidden\":false,"
        "\"entities.selection_mode\":\"both\","
        "\"navmesh.enabled\":true,\"navmesh.preview\":true,\"navmesh.embed_in_saved_maps\":true,\"prefabs.open_folders\":[],\"timelines.open_folders\":[],\"mods.collapsed_groups\":[],\"mods.store\":\"https://api.snapmapplus.com\",\"mods.scripted_maps\":true,\"dialogs.prefab_export\":\"\",\"dialogs.prefab_import\":\"\",\"dialogs.rawmap_save\":\"\",\"dialogs.rawmap_load\":\"\",\"dialogs.asset_export\":\"\",\"future\":42}}",
        "{\"schema_version\":1,\"settings\":{\"theme\":\"light\","
        "\"entities.show_hidden\":false,"
        "\"entities.selection_mode\":\"off\",\"future\":42}}",
        "{\"schema_version\":1,\"settings\":{\"theme\":\"light\","
        "\"entities.show_hidden\":false,"
        "\"entities.selection_mode\":\"off\","
        "\"navmesh.enabled\":\"yes\",\"navmesh.preview\":true,\"navmesh.embed_in_saved_maps\":true,\"prefabs.open_folders\":[],\"timelines.open_folders\":[],\"mods.collapsed_groups\":[],\"mods.store\":\"https://api.snapmapplus.com\",\"mods.scripted_maps\":true,\"dialogs.prefab_export\":\"\",\"dialogs.prefab_import\":\"\",\"dialogs.rawmap_save\":\"\",\"dialogs.rawmap_load\":\"\",\"dialogs.asset_export\":\"\",\"future\":42}}"
    };
    size_t i;
    int enabled = -1;

    for (i = 0; i < sizeof(documents) / sizeof(documents[0]); i++) {
        wchar_t root[MAX_PATH], dir[MAX_PATH], path[MAX_PATH];
        char value[32];
        char *disk = NULL;
        unsigned int flags = 0;

        CHECK(make_temp_root(root, MAX_PATH));
        CHECK(make_config_dir(root, dir, path));
        CHECK(write_file(path, documents[i], strlen(documents[i])));
        sh_config_test_reset();
        sh_config_test_set_local_appdata(root);

        CHECK(sh_config_init() == 1);
        CHECK(read_string("theme", value, (int)sizeof(value)) == 5);
        CHECK(strcmp(value, "light") == 0);
        CHECK(sh_config_get_json("theme", NULL, 0, &flags) == 7);
        CHECK(sh_config_get_json("entities.show_hidden", value,
                                 (int)sizeof(value), NULL) == 5);
        CHECK(strcmp(value, "false") == 0);
        CHECK(sh_config_get_json("entities.selection_mode", value,
                                 (int)sizeof(value), NULL) == 5);
        CHECK(strcmp(value, "\"off\"") == 0);
        CHECK(sh_config_get_bool("navmesh.enabled", &enabled, NULL) == 1);
        CHECK(enabled == 1);
        CHECK((flags & SH_CONFIG_STATUS_REPAIRED) != 0);
        CHECK(read_file(path, &disk, NULL));
        CHECK(disk && strstr(disk, "\"theme\": \"light\"") != NULL);
        CHECK(disk && strstr(disk, "\"entities.show_hidden\": false") != NULL);
        CHECK(disk && strstr(disk,
              "\"entities.selection_mode\": \"off\"") != NULL);
        CHECK(disk && strstr(disk,
              "\"navmesh.enabled\": true") != NULL);
        if (strstr(documents[i], "\"future\":true"))
            CHECK(disk && strstr(disk, "\"future\": true") != NULL);
        if (strstr(documents[i], "\"future\":42"))
            CHECK(disk && strstr(disk, "\"future\": 42") != NULL);

        free(disk);
        sh_config_test_reset();
        cleanup_temp_root(root);
    }
}

static void test_entity_settings_validation_and_persistence(void)
{
    wchar_t root[MAX_PATH], dir[MAX_PATH], path[MAX_PATH];
    char value[32];
    char *disk = NULL;
    const char existing[] =
        "{\"schema_version\":1,\"settings\":{"
        "\"theme\":\"light\","
        "\"entities.show_hidden\":false,"
        "\"entities.selection_mode\":\"off\","
        "\"navmesh.enabled\":true,\"navmesh.preview\":true,\"navmesh.embed_in_saved_maps\":true,\"prefabs.open_folders\":[],\"timelines.open_folders\":[],\"mods.collapsed_groups\":[],\"mods.store\":\"https://api.snapmapplus.com\",\"mods.scripted_maps\":true,\"dialogs.prefab_export\":\"\",\"dialogs.prefab_import\":\"\",\"dialogs.rawmap_save\":\"\",\"dialogs.rawmap_load\":\"\",\"dialogs.asset_export\":\"\","
        "\"future\":42}}";

    CHECK(make_temp_root(root, MAX_PATH));
    CHECK(make_config_dir(root, dir, path));
    CHECK(write_file(path, existing, sizeof(existing) - 1));
    sh_config_test_reset();
    sh_config_test_set_local_appdata(root);
    CHECK(sh_config_init() == 1);

    CHECK(sh_config_set_json("entities.show_hidden", " \r\n true \t") ==
          SH_CONFIG_SET_PERSISTED);
    CHECK(sh_config_get_json("entities.show_hidden", value,
                             (int)sizeof(value), NULL) == 4);
    CHECK(strcmp(value, "true") == 0);
    CHECK(sh_config_set_json("entities.selection_mode",
                             "\"select_in_3d\"") ==
          SH_CONFIG_SET_PERSISTED);
    CHECK(sh_config_get_json("entities.selection_mode", value,
                             (int)sizeof(value), NULL) == 14);
    CHECK(strcmp(value, "\"select_in_3d\"") == 0);

    CHECK(sh_config_set_json("entities.show_hidden", "\"true\"") ==
          SH_CONFIG_SET_REJECTED);
    CHECK(sh_config_set_json("entities.show_hidden", "1") ==
          SH_CONFIG_SET_REJECTED);
    CHECK(sh_config_set_json("entities.selection_mode", "\"both\"") ==
          SH_CONFIG_SET_REJECTED);
    CHECK(sh_config_set_json("entities.selection_mode", "true") ==
          SH_CONFIG_SET_REJECTED);

    CHECK(read_file(path, &disk, NULL));
    CHECK(disk && strstr(disk, "\"entities.show_hidden\": true") != NULL);
    CHECK(disk && strstr(disk,
          "\"entities.selection_mode\": \"select_in_3d\"") != NULL);
    CHECK(disk && strstr(disk,
          "\"navmesh.enabled\": true") != NULL);
    CHECK(disk && strstr(disk, "\"future\": 42") != NULL);
    if (disk) {
        const char *theme = strstr(disk, "\"theme\": \"light\"");
        const char *hidden = strstr(disk, "\"entities.show_hidden\": true");
        const char *mode = strstr(
            disk, "\"entities.selection_mode\": \"select_in_3d\"");
        const char *enabled = strstr(
            disk, "\"navmesh.enabled\": true");
        const char *future = strstr(disk, "\"future\": 42");
        CHECK(theme && hidden && mode && enabled && future);
        if (theme && hidden && mode && enabled && future)
            CHECK(theme < hidden && hidden < mode && mode < enabled &&
                  enabled < future);
    }

    free(disk);
    sh_config_test_reset();
    cleanup_temp_root(root);
}

static void test_user_overrides_setting_validation_and_persistence(void)
{
    wchar_t root[MAX_PATH], dir[MAX_PATH], path[MAX_PATH];
    char value[16];
    char *disk = NULL;
    int enabled = -1;
    const char existing[] =
        "{\"schema_version\":1,\"settings\":{"
        "\"theme\":\"light\","
        "\"entities.show_hidden\":false,"
        "\"entities.selection_mode\":\"off\","
        "\"navmesh.enabled\":true,\"navmesh.preview\":true,\"navmesh.embed_in_saved_maps\":true,\"prefabs.open_folders\":[],\"timelines.open_folders\":[],\"mods.collapsed_groups\":[],\"mods.store\":\"https://api.snapmapplus.com\",\"mods.scripted_maps\":true,\"dialogs.prefab_export\":\"\",\"dialogs.prefab_import\":\"\",\"dialogs.rawmap_save\":\"\",\"dialogs.rawmap_load\":\"\",\"dialogs.asset_export\":\"\","
        "\"future\":42}}";

    CHECK(make_temp_root(root, MAX_PATH));
    CHECK(make_config_dir(root, dir, path));
    CHECK(write_file(path, existing, sizeof(existing) - 1));
    sh_config_test_reset();
    sh_config_test_set_local_appdata(root);
    CHECK(sh_config_init() == 1);

    CHECK(sh_config_set_json("navmesh.enabled", " \r\n false \t") ==
          SH_CONFIG_SET_PERSISTED);
    CHECK(sh_config_get_bool("navmesh.enabled", &enabled, NULL) == 1);
    CHECK(enabled == 0);
    CHECK(sh_config_set_json("navmesh.enabled", "\"false\"") ==
          SH_CONFIG_SET_REJECTED);
    CHECK(sh_config_set_json("navmesh.enabled", "0") ==
          SH_CONFIG_SET_REJECTED);
    CHECK(sh_config_set_json("navmesh.enabled", "1") ==
          SH_CONFIG_SET_REJECTED);
    CHECK(read_file(path, &disk, NULL));
    CHECK(disk && strstr(disk, "\"navmesh.enabled\": false") != NULL);
    CHECK(disk && strstr(disk, "\"future\": 42") != NULL);
    free(disk);

    sh_config_test_reset();
    sh_config_test_set_local_appdata(root);
    CHECK(sh_config_init() == 1);
    CHECK(sh_config_get_json("navmesh.enabled", value,
                             (int)sizeof(value), NULL) == 5);
    CHECK(strcmp(value, "false") == 0);
    CHECK(sh_config_get_bool("navmesh.enabled", &enabled, NULL) == 1);
    CHECK(enabled == 0);

    sh_config_test_reset();
    cleanup_temp_root(root);
}

/* The mod store address is kept and read whole, at any length. */
static void test_long_store_address(void)
{
    wchar_t root[MAX_PATH], dir[MAX_PATH], path[MAX_PATH];
    char *json = (char *)malloc(6100), *url = (char *)malloc(6100), *got;
    CHECK(json && url);
    strcpy(url, "https://store.test/");
    memset(url + strlen(url), 'a', 6000);
    url[19 + 6000] = 0;
    sprintf_s(json, 6100, "\"%s\"", url);
    CHECK(make_temp_root(root, MAX_PATH));
    CHECK(make_config_dir(root, dir, path));
    sh_config_test_reset();
    sh_config_test_set_local_appdata(root);
    CHECK(sh_config_init() == 1);
    CHECK(sh_config_set_json("mods.store", json) == SH_CONFIG_SET_PERSISTED);
    got = sh_config_get_text("mods.store");
    CHECK(got && strcmp(got, url) == 0);
    free(got);
    CHECK(sh_config_set_json("mods.store", "\"http://example.com/\"") == SH_CONFIG_SET_REJECTED);
    sh_config_test_reset();
    sh_config_test_set_local_appdata(root);
    CHECK(sh_config_init() == 1);
    got = sh_config_get_text("mods.store");
    CHECK(got && strcmp(got, url) == 0);
    free(got);
    sh_config_test_reset();
    cleanup_temp_root(root);
    free(json);
    free(url);
}

static void test_setter_rereads_external_edits_and_recreates_deleted_file(void)
{
    wchar_t root[MAX_PATH], dir[MAX_PATH], path[MAX_PATH];
    char *disk = NULL;
    const char initial[] =
        "{\"schema_version\":1,\"settings\":{\"theme\":\"light\","
        "\"entities.show_hidden\":false,"
        "\"entities.selection_mode\":\"off\","
        "\"navmesh.enabled\":true,\"navmesh.preview\":true,\"navmesh.embed_in_saved_maps\":true,\"prefabs.open_folders\":[],\"timelines.open_folders\":[],\"mods.collapsed_groups\":[],\"mods.store\":\"https://api.snapmapplus.com\",\"mods.scripted_maps\":true,\"dialogs.prefab_export\":\"\",\"dialogs.prefab_import\":\"\",\"dialogs.rawmap_save\":\"\",\"dialogs.rawmap_load\":\"\",\"dialogs.asset_export\":\"\"},\"sentinel\":1}";
    const char external[] =
        "{\"schema_version\":1,\"settings\":{\"theme\":\"light\","
        "\"entities.show_hidden\":false,"
        "\"entities.selection_mode\":\"off\","
        "\"navmesh.enabled\":true,\"navmesh.preview\":true,\"navmesh.embed_in_saved_maps\":true,\"prefabs.open_folders\":[],\"timelines.open_folders\":[],\"mods.collapsed_groups\":[],\"mods.store\":\"https://api.snapmapplus.com\",\"mods.scripted_maps\":true,\"dialogs.prefab_export\":\"\",\"dialogs.prefab_import\":\"\",\"dialogs.rawmap_save\":\"\",\"dialogs.rawmap_load\":\"\",\"dialogs.asset_export\":\"\",\"external\":true},"
        "\"sentinel\":2}";
    const char *defaults =
        "{\n"
        "  \"schema_version\": 1,\n"
        "  \"settings\": {\n"
        "    \"theme\": \"light\",\n"
        "    \"entities.show_hidden\": false,\n"
        "    \"entities.selection_mode\": \"off\",\n"
        "    \"navmesh.enabled\": true,\n"
        "    \"navmesh.preview\": true,\n"
        "    \"navmesh.embed_in_saved_maps\": true,\n"
        "    \"prefabs.open_folders\": [],\n"
        "    \"timelines.open_folders\": [],\n"
        "    \"mods.collapsed_groups\": [],\n"
        "    \"mods.store\": \"https://api.snapmapplus.com\",\n"
        "    \"mods.scripted_maps\": true,\n"
        "    \"dialogs.prefab_export\": \"\",\n"
        "    \"dialogs.prefab_import\": \"\",\n"
        "    \"dialogs.rawmap_save\": \"\",\n"
        "    \"dialogs.rawmap_load\": \"\",\n"
        "    \"dialogs.asset_export\": \"\"\n"
        "  }\n"
        "}\n";

    CHECK(make_temp_root(root, MAX_PATH));
    CHECK(make_config_dir(root, dir, path));
    CHECK(write_file(path, initial, sizeof(initial) - 1));
    sh_config_test_reset();
    sh_config_test_set_local_appdata(root);
    CHECK(sh_config_init() == 1);

    CHECK(write_file(path, external, sizeof(external) - 1));
    CHECK(sh_config_set_json("theme", "\"dark\"") == SH_CONFIG_SET_PERSISTED);
    CHECK(read_file(path, &disk, NULL));
    CHECK(disk && strstr(disk, "\"sentinel\": 2") != NULL);
    CHECK(disk && strstr(disk, "\"external\": true") != NULL);
    free(disk);
    disk = NULL;

    CHECK(DeleteFileW(path));
    sh_config_test_reset();
    sh_config_test_set_local_appdata(root);
    CHECK(sh_config_init() == 1);
    CHECK(read_file(path, &disk, NULL));
    CHECK(disk && strcmp(disk, defaults) == 0);
    free(disk);
    disk = NULL;

    CHECK(DeleteFileW(path));
    CHECK(sh_config_set_json("entities.selection_mode", "\"follow\"") ==
          SH_CONFIG_SET_PERSISTED);
    CHECK(read_file(path, &disk, NULL));
    CHECK(disk && strstr(disk, "\"theme\": \"light\"") != NULL);
    CHECK(disk && strstr(disk, "\"entities.show_hidden\": false") != NULL);
    CHECK(disk && strstr(disk,
          "\"entities.selection_mode\": \"follow\"") != NULL);
    CHECK(disk && strstr(disk,
          "\"navmesh.enabled\": true") != NULL);

    free(disk);
    sh_config_test_reset();
    cleanup_temp_root(root);
}

static void test_accepts_bom_and_canonicalizes_registered_strings(void)
{
    wchar_t root[MAX_PATH], dir[MAX_PATH], path[MAX_PATH];
    char value[16];
    char *disk = NULL;
    unsigned int flags = 0;
    const char bom_document[] =
        "\xEF\xBB\xBF{\"schema_version\":1,\"settings\":{\"theme\":\"dark\","
        "\"entities.show_hidden\":false,"
        "\"entities.selection_mode\":\"off\","
        "\"navmesh.enabled\":true,\"navmesh.preview\":true,\"navmesh.embed_in_saved_maps\":true,\"prefabs.open_folders\":[],\"timelines.open_folders\":[],\"mods.collapsed_groups\":[],\"mods.store\":\"https://api.snapmapplus.com\",\"mods.scripted_maps\":true,\"dialogs.prefab_export\":\"\",\"dialogs.prefab_import\":\"\",\"dialogs.rawmap_save\":\"\",\"dialogs.rawmap_load\":\"\",\"dialogs.asset_export\":\"\"}}";
    const char escaped_document[] =
        "{\"schema_version\":1,\"settings\":{\"theme\":\"d\\u0061rk\","
        "\"entities.show_hidden\":false,"
        "\"entities.selection_mode\":\"off\","
        "\"navmesh.enabled\":true,\"navmesh.preview\":true,\"navmesh.embed_in_saved_maps\":true,\"prefabs.open_folders\":[],\"timelines.open_folders\":[],\"mods.collapsed_groups\":[],\"mods.store\":\"https://api.snapmapplus.com\",\"mods.scripted_maps\":true,\"dialogs.prefab_export\":\"\",\"dialogs.prefab_import\":\"\",\"dialogs.rawmap_save\":\"\",\"dialogs.rawmap_load\":\"\",\"dialogs.asset_export\":\"\"}}";

    CHECK(make_temp_root(root, MAX_PATH));
    CHECK(make_config_dir(root, dir, path));
    CHECK(write_file(path, bom_document, sizeof(bom_document) - 1));
    sh_config_test_reset();
    sh_config_test_set_local_appdata(root);
    CHECK(sh_config_init() == 1);
    CHECK(read_string("theme", value, (int)sizeof(value)) == 4);
    CHECK(strcmp(value, "dark") == 0);
    CHECK(read_file(path, &disk, NULL));
    CHECK(disk && memcmp(disk, bom_document, sizeof(bom_document) - 1) == 0);
    free(disk);
    disk = NULL;

    CHECK(write_file(path, escaped_document, sizeof(escaped_document) - 1));
    sh_config_test_reset();
    sh_config_test_set_local_appdata(root);
    CHECK(sh_config_init() == 1);
    CHECK(sh_config_get_json("theme", value, (int)sizeof(value), &flags) == 6);
    CHECK(strcmp(value, "\"dark\"") == 0);
    CHECK((flags & SH_CONFIG_STATUS_REPAIRED) != 0);
    CHECK(read_file(path, &disk, NULL));
    CHECK(disk && strstr(disk, "\"theme\": \"dark\"") != NULL);
    free(disk);
    disk = NULL;

    CHECK(sh_config_set_json("theme", "\"l\\u0069ght\"") ==
          SH_CONFIG_SET_PERSISTED);
    CHECK(sh_config_get_json("theme", value, (int)sizeof(value), NULL) == 7);
    CHECK(strcmp(value, "\"light\"") == 0);
    CHECK(read_file(path, &disk, NULL));
    CHECK(disk && strstr(disk, "\"theme\": \"light\"") != NULL);

    free(disk);
    sh_config_test_reset();
    cleanup_temp_root(root);
}

static void test_corrupt_file_is_backed_up_and_replaced(void)
{
    wchar_t root[MAX_PATH], dir[MAX_PATH], path[MAX_PATH], backup[MAX_PATH];
    char value[16];
    char *disk = NULL;
    char *saved = NULL;
    unsigned int flags = 0;
    const char corrupt[] =
        "{\"schema_version\":1,\"settings\":{\"theme\":\"dark\",\"same\":1,"
        "\"same\":2}}";

    CHECK(make_temp_root(root, MAX_PATH));
    CHECK(make_config_dir(root, dir, path));
    CHECK(write_file(path, corrupt, sizeof(corrupt) - 1));
    sh_config_test_reset();
    sh_config_test_set_local_appdata(root);
    sh_config_test_set_timestamp(L"20260722-143012");

    CHECK(sh_config_init() == 1);
    CHECK(sh_config_get_json("theme", value, (int)sizeof(value), &flags) == 7);
    CHECK(strcmp(value, "\"light\"") == 0);
    CHECK((flags & SH_CONFIG_STATUS_RECOVERED_CORRUPT) != 0);
    CHECK((flags & SH_CONFIG_STATUS_VOLATILE) == 0);
    CHECK(read_file(path, &disk, NULL));
    CHECK(disk && strstr(disk, "\"theme\": \"light\"") != NULL);
    _snwprintf_s(backup, MAX_PATH, _TRUNCATE,
                 L"%s\\config.20260722-143012.corrupt.json", dir);
    CHECK(read_file(backup, &saved, NULL));
    CHECK(saved && strcmp(saved, corrupt) == 0);

    free(disk);
    free(saved);
    sh_config_test_reset();
    cleanup_temp_root(root);
}

static void test_newer_schema_is_never_modified(void)
{
    static const char *documents[] = {
        "{\"schema_version\":2,\"settings\":{\"theme\":\"dark\"},\"future\":true}",
        "{\"schema_version\":999999999999999999999999999999999999,"
        "\"settings\":{\"theme\":\"dark\"},\"future\":true}"
    };
    size_t i;

    for (i = 0; i < sizeof(documents) / sizeof(documents[0]); i++) {
        wchar_t root[MAX_PATH], dir[MAX_PATH], path[MAX_PATH];
        char value[16];
        char *disk = NULL;
        unsigned int flags = 0;

        CHECK(make_temp_root(root, MAX_PATH));
        CHECK(make_config_dir(root, dir, path));
        CHECK(write_file(path, documents[i], strlen(documents[i])));
        sh_config_test_reset();
        sh_config_test_set_local_appdata(root);

        CHECK(sh_config_init() == 1);
        CHECK(sh_config_get_json("theme", value, (int)sizeof(value), &flags) == 7);
        CHECK(strcmp(value, "\"light\"") == 0);
        CHECK((flags & SH_CONFIG_STATUS_UNSUPPORTED_SCHEMA) != 0);
        CHECK((flags & SH_CONFIG_STATUS_VOLATILE) == 0);
        CHECK(sh_config_set_json("theme", "\"dark\"") ==
              SH_CONFIG_SET_VOLATILE);
        CHECK(sh_config_get_json("theme", value, (int)sizeof(value), &flags) == 6);
        CHECK(strcmp(value, "\"dark\"") == 0);
        CHECK((flags & SH_CONFIG_STATUS_UNSUPPORTED_SCHEMA) != 0);
        CHECK((flags & SH_CONFIG_STATUS_VOLATILE) != 0);
        CHECK(read_file(path, &disk, NULL));
        CHECK(disk && strlen(documents[i]) == strlen(disk));
        CHECK(disk && memcmp(disk, documents[i], strlen(documents[i])) == 0);

        free(disk);
        sh_config_test_reset();
        cleanup_temp_root(root);
    }
}

static void test_first_write_failures_use_volatile_defaults_and_clean_temp(void)
{
    static const sh_config_test_fault faults[] = {
        SH_CONFIG_TEST_FAIL_CREATE_TEMP,
        SH_CONFIG_TEST_FAIL_WRITE,
        SH_CONFIG_TEST_FAIL_FLUSH,
        SH_CONFIG_TEST_FAIL_REPLACE
    };
    size_t i;

    for (i = 0; i < sizeof(faults) / sizeof(faults[0]); i++) {
        wchar_t root[MAX_PATH], dir[MAX_PATH], path[MAX_PATH];
        char value[16];
        unsigned int flags = 0;

        CHECK(make_temp_root(root, MAX_PATH));
        _snwprintf_s(dir, MAX_PATH, _TRUNCATE, L"%s\\snapmap-plus", root);
        _snwprintf_s(path, MAX_PATH, _TRUNCATE, L"%s\\config.json", dir);
        sh_config_test_reset();
        sh_config_test_set_local_appdata(root);
        sh_config_test_fail_next(faults[i]);

        CHECK(sh_config_init() == 0);
        CHECK(sh_config_get_json("theme", value, (int)sizeof(value), &flags) == 7);
        CHECK(strcmp(value, "\"light\"") == 0);
        CHECK((flags & SH_CONFIG_STATUS_VOLATILE) != 0);
        CHECK(!file_exists(path));
        CHECK(count_files_with_prefix(dir, L"config.json.tmp.") == 0);

        sh_config_test_reset();
        cleanup_temp_root(root);
    }
}

static void test_mutation_failures_keep_old_file_and_session_value(void)
{
    static const sh_config_test_fault faults[] = {
        SH_CONFIG_TEST_FAIL_CREATE_TEMP,
        SH_CONFIG_TEST_FAIL_WRITE,
        SH_CONFIG_TEST_FAIL_FLUSH,
        SH_CONFIG_TEST_FAIL_REPLACE
    };
    const char original[] =
        "{\"schema_version\":1,\"settings\":{\"theme\":\"light\","
        "\"entities.show_hidden\":false,"
        "\"entities.selection_mode\":\"off\","
        "\"navmesh.enabled\":true,\"navmesh.preview\":true,\"navmesh.embed_in_saved_maps\":true,\"prefabs.open_folders\":[],\"timelines.open_folders\":[],\"mods.collapsed_groups\":[],\"mods.store\":\"https://api.snapmapplus.com\",\"mods.scripted_maps\":true,\"dialogs.prefab_export\":\"\",\"dialogs.prefab_import\":\"\",\"dialogs.rawmap_save\":\"\",\"dialogs.rawmap_load\":\"\",\"dialogs.asset_export\":\"\"},\"keep\":true}";
    size_t i;

    for (i = 0; i < sizeof(faults) / sizeof(faults[0]); i++) {
        wchar_t root[MAX_PATH], dir[MAX_PATH], path[MAX_PATH];
        char value[16];
        char *disk = NULL;
        unsigned int flags = 0;

        CHECK(make_temp_root(root, MAX_PATH));
        CHECK(make_config_dir(root, dir, path));
        CHECK(write_file(path, original, sizeof(original) - 1));
        sh_config_test_reset();
        sh_config_test_set_local_appdata(root);
        CHECK(sh_config_init() == 1);
        sh_config_test_fail_next(faults[i]);

        CHECK(sh_config_set_json("theme", "\"dark\"") ==
              SH_CONFIG_SET_VOLATILE);
        CHECK(sh_config_get_json("theme", value, (int)sizeof(value), &flags) == 6);
        CHECK(strcmp(value, "\"dark\"") == 0);
        CHECK((flags & SH_CONFIG_STATUS_VOLATILE) != 0);
        CHECK(read_file(path, &disk, NULL));
        CHECK(disk && memcmp(disk, original, sizeof(original) - 1) == 0);
        CHECK(disk && strlen(disk) == sizeof(original) - 1);
        CHECK(count_files_with_prefix(dir, L"config.json.tmp.") == 0);

        free(disk);
        sh_config_test_reset();
        cleanup_temp_root(root);
    }
}

static void test_partial_existing_replace_keeps_old_file(void)
{
    const char original[] =
        "{\"schema_version\":1,\"settings\":{\"theme\":\"light\","
        "\"entities.show_hidden\":false,"
        "\"entities.selection_mode\":\"off\","
        "\"navmesh.enabled\":true,\"navmesh.preview\":true,\"navmesh.embed_in_saved_maps\":true,\"prefabs.open_folders\":[],\"timelines.open_folders\":[],\"mods.collapsed_groups\":[],\"mods.store\":\"https://api.snapmapplus.com\",\"mods.scripted_maps\":true,\"dialogs.prefab_export\":\"\",\"dialogs.prefab_import\":\"\",\"dialogs.rawmap_save\":\"\",\"dialogs.rawmap_load\":\"\",\"dialogs.asset_export\":\"\"},\"keep\":true}";
    wchar_t root[MAX_PATH], dir[MAX_PATH], path[MAX_PATH];
    char value[16];
    char *disk = NULL;
    unsigned int flags = 0;

    CHECK(make_temp_root(root, MAX_PATH));
    CHECK(make_config_dir(root, dir, path));
    CHECK(write_file(path, original, sizeof(original) - 1));
    sh_config_test_reset();
    sh_config_test_set_local_appdata(root);
    CHECK(sh_config_init() == 1);
    sh_config_test_fail_next(SH_CONFIG_TEST_FAIL_REPLACE_KEEP_NAMES);

    CHECK(sh_config_set_json("theme", "\"dark\"") ==
          SH_CONFIG_SET_VOLATILE);
    CHECK(sh_config_get_json("theme", value, (int)sizeof(value), &flags) == 6);
    CHECK(strcmp(value, "\"dark\"") == 0);
    CHECK((flags & SH_CONFIG_STATUS_VOLATILE) != 0);
    CHECK(read_file(path, &disk, NULL));
    CHECK(disk && memcmp(disk, original, sizeof(original) - 1) == 0);
    CHECK(disk && strlen(disk) == sizeof(original) - 1);
    CHECK(count_files_with_prefix(dir, L"config.json.tmp.") == 0);
    CHECK(count_files_with_prefix(dir, L"config.json.rollback.") == 0);

    free(disk);
    sh_config_test_reset();
    cleanup_temp_root(root);
}

static void test_partial_existing_replace_restores_moved_old_file(void)
{
    const char original[] =
        "{\"schema_version\":1,\"settings\":{\"theme\":\"light\","
        "\"entities.show_hidden\":false,"
        "\"entities.selection_mode\":\"off\","
        "\"navmesh.enabled\":true,\"navmesh.preview\":true,\"navmesh.embed_in_saved_maps\":true,\"prefabs.open_folders\":[],\"timelines.open_folders\":[],\"mods.collapsed_groups\":[],\"mods.store\":\"https://api.snapmapplus.com\",\"mods.scripted_maps\":true,\"dialogs.prefab_export\":\"\",\"dialogs.prefab_import\":\"\",\"dialogs.rawmap_save\":\"\",\"dialogs.rawmap_load\":\"\",\"dialogs.asset_export\":\"\"},\"keep\":true}";
    wchar_t root[MAX_PATH], dir[MAX_PATH], path[MAX_PATH];
    char value[16];
    char *disk = NULL;
    unsigned int flags = 0;

    CHECK(make_temp_root(root, MAX_PATH));
    CHECK(make_config_dir(root, dir, path));
    CHECK(write_file(path, original, sizeof(original) - 1));
    sh_config_test_reset();
    sh_config_test_set_local_appdata(root);
    CHECK(sh_config_init() == 1);
    sh_config_test_fail_next(SH_CONFIG_TEST_FAIL_REPLACE_MOVED_OLD);

    CHECK(sh_config_set_json("theme", "\"dark\"") ==
          SH_CONFIG_SET_VOLATILE);
    CHECK(sh_config_get_json("theme", value, (int)sizeof(value), &flags) == 6);
    CHECK(strcmp(value, "\"dark\"") == 0);
    CHECK((flags & SH_CONFIG_STATUS_VOLATILE) != 0);
    CHECK(read_file(path, &disk, NULL));
    CHECK(disk && memcmp(disk, original, sizeof(original) - 1) == 0);
    CHECK(disk && strlen(disk) == sizeof(original) - 1);
    CHECK(count_files_with_prefix(dir, L"config.json.tmp.") == 0);
    CHECK(count_files_with_prefix(dir, L"config.json.rollback.") == 0);

    free(disk);
    sh_config_test_reset();
    cleanup_temp_root(root);
}

static void test_partial_startup_repair_restores_moved_old_file(void)
{
    const char original[] =
        "{\"schema_version\":1,\"settings\":{\"future\":42},\"keep\":true}";
    wchar_t root[MAX_PATH], dir[MAX_PATH], path[MAX_PATH];
    char value[16];
    char *disk = NULL;
    unsigned int flags = 0;

    CHECK(make_temp_root(root, MAX_PATH));
    CHECK(make_config_dir(root, dir, path));
    CHECK(write_file(path, original, sizeof(original) - 1));
    sh_config_test_reset();
    sh_config_test_set_local_appdata(root);
    sh_config_test_fail_next(SH_CONFIG_TEST_FAIL_REPLACE_MOVED_OLD);

    CHECK(sh_config_init() == 0);
    CHECK(sh_config_get_json("theme", value, (int)sizeof(value), &flags) == 7);
    CHECK(strcmp(value, "\"light\"") == 0);
    CHECK((flags & SH_CONFIG_STATUS_REPAIRED) != 0);
    CHECK((flags & SH_CONFIG_STATUS_VOLATILE) != 0);
    CHECK(read_file(path, &disk, NULL));
    CHECK(disk && memcmp(disk, original, sizeof(original) - 1) == 0);
    CHECK(disk && strlen(disk) == sizeof(original) - 1);
    CHECK(count_files_with_prefix(dir, L"config.json.tmp.") == 0);
    CHECK(count_files_with_prefix(dir, L"config.json.rollback.") == 0);

    free(disk);
    sh_config_test_reset();
    cleanup_temp_root(root);
}

static void test_startup_restores_interrupted_existing_replace(void)
{
    const char original[] =
        "{\"schema_version\":1,\"settings\":{\"theme\":\"dark\","
        "\"entities.show_hidden\":false,"
        "\"entities.selection_mode\":\"off\","
        "\"navmesh.enabled\":true,\"navmesh.preview\":true,\"navmesh.embed_in_saved_maps\":true,\"prefabs.open_folders\":[],\"timelines.open_folders\":[],\"mods.collapsed_groups\":[],\"mods.store\":\"https://api.snapmapplus.com\",\"mods.scripted_maps\":true,\"dialogs.prefab_export\":\"\",\"dialogs.prefab_import\":\"\",\"dialogs.rawmap_save\":\"\",\"dialogs.rawmap_load\":\"\",\"dialogs.asset_export\":\"\"},\"keep\":true}";
    const char replacement[] =
        "{\"schema_version\":1,\"settings\":{\"theme\":\"light\","
        "\"entities.show_hidden\":false,"
        "\"entities.selection_mode\":\"off\","
        "\"navmesh.enabled\":true,\"navmesh.preview\":true,\"navmesh.embed_in_saved_maps\":true,\"prefabs.open_folders\":[],\"timelines.open_folders\":[],\"mods.collapsed_groups\":[],\"mods.store\":\"https://api.snapmapplus.com\",\"mods.scripted_maps\":true,\"dialogs.prefab_export\":\"\",\"dialogs.prefab_import\":\"\",\"dialogs.rawmap_save\":\"\",\"dialogs.rawmap_load\":\"\",\"dialogs.asset_export\":\"\"},\"keep\":true}";
    wchar_t root[MAX_PATH], dir[MAX_PATH], path[MAX_PATH];
    wchar_t rollback[MAX_PATH], temp[MAX_PATH];
    char value[16];
    char *disk = NULL;
    unsigned int flags = 0;

    CHECK(make_temp_root(root, MAX_PATH));
    CHECK(make_config_dir(root, dir, path));
    _snwprintf_s(rollback, MAX_PATH, _TRUNCATE,
                 L"%s\\config.json.rollback.123.456", dir);
    _snwprintf_s(temp, MAX_PATH, _TRUNCATE,
                 L"%s\\config.json.tmp.123.456", dir);
    CHECK(write_file(rollback, original, sizeof(original) - 1));
    CHECK(write_file(temp, replacement, sizeof(replacement) - 1));
    sh_config_test_reset();
    sh_config_test_set_local_appdata(root);

    CHECK(sh_config_init() == 1);
    CHECK(sh_config_get_json("theme", value, (int)sizeof(value), &flags) == 6);
    CHECK(strcmp(value, "\"dark\"") == 0);
    CHECK(flags == 0);
    CHECK(read_file(path, &disk, NULL));
    CHECK(disk && memcmp(disk, original, sizeof(original) - 1) == 0);
    CHECK(disk && strlen(disk) == sizeof(original) - 1);
    CHECK(!file_exists(rollback));
    CHECK(!file_exists(temp));

    free(disk);
    sh_config_test_reset();
    cleanup_temp_root(root);
}

static void test_failed_corrupt_recovery_leaves_original_untouched(void)
{
    static const sh_config_test_fault faults[] = {
        SH_CONFIG_TEST_FAIL_BACKUP,
        SH_CONFIG_TEST_FAIL_REPLACE
    };
    const char corrupt[] = "{\"schema_version\":1,\"settings\":";
    size_t i;

    for (i = 0; i < sizeof(faults) / sizeof(faults[0]); i++) {
        wchar_t root[MAX_PATH], dir[MAX_PATH], path[MAX_PATH];
        char *disk = NULL;
        unsigned int flags = 0;

        CHECK(make_temp_root(root, MAX_PATH));
        CHECK(make_config_dir(root, dir, path));
        CHECK(write_file(path, corrupt, sizeof(corrupt) - 1));
        sh_config_test_reset();
        sh_config_test_set_local_appdata(root);
        sh_config_test_set_timestamp(L"20260722-150000");
        sh_config_test_fail_next(faults[i]);

        CHECK(sh_config_init() == 0);
        CHECK(sh_config_get_json("theme", NULL, 0, &flags) == 7);
        CHECK((flags & SH_CONFIG_STATUS_VOLATILE) != 0);
        CHECK((flags & SH_CONFIG_STATUS_RECOVERED_CORRUPT) == 0);
        CHECK(read_file(path, &disk, NULL));
        CHECK(disk && memcmp(disk, corrupt, sizeof(corrupt) - 1) == 0);
        CHECK(disk && strlen(disk) == sizeof(corrupt) - 1);
        CHECK(count_files_with_prefix(dir, L"config.json.tmp.") == 0);
        CHECK(count_files_with_prefix(dir, L"config.20260722-150000") == 0);

        free(disk);
        sh_config_test_reset();
        cleanup_temp_root(root);
    }
}

static void test_partial_replace_result_is_reconciled_from_disk(void)
{
    wchar_t root[MAX_PATH], dir[MAX_PATH], path[MAX_PATH], backup[MAX_PATH];
    char *disk = NULL;
    char *saved = NULL;
    unsigned int flags = 0;
    const char corrupt[] = "{\"schema_version\":1,\"settings\":";

    CHECK(make_temp_root(root, MAX_PATH));
    CHECK(make_config_dir(root, dir, path));
    CHECK(write_file(path, corrupt, sizeof(corrupt) - 1));
    sh_config_test_reset();
    sh_config_test_set_local_appdata(root);
    sh_config_test_set_timestamp(L"20260722-150500");
    sh_config_test_fail_next(SH_CONFIG_TEST_FAIL_REPLACE_AFTER_COMMIT);

    CHECK(sh_config_init() == 1);
    CHECK(sh_config_get_json("theme", NULL, 0, &flags) == 7);
    CHECK((flags & SH_CONFIG_STATUS_RECOVERED_CORRUPT) != 0);
    CHECK((flags & SH_CONFIG_STATUS_VOLATILE) == 0);
    CHECK(read_file(path, &disk, NULL));
    CHECK(disk && strstr(disk, "\"theme\": \"light\"") != NULL);
    _snwprintf_s(backup, MAX_PATH, _TRUNCATE,
                 L"%s\\config.20260722-150500.corrupt.json", dir);
    CHECK(read_file(backup, &saved, NULL));
    CHECK(saved && strcmp(saved, corrupt) == 0);
    CHECK(count_files_with_prefix(dir, L"config.json.tmp.") == 0);

    free(disk);
    free(saved);
    sh_config_test_reset();
    cleanup_temp_root(root);
}

static void test_oversized_file_is_recovered_with_exact_backup(void)
{
    wchar_t root[MAX_PATH], dir[MAX_PATH], path[MAX_PATH], backup[MAX_PATH];
    char *oversized;
    char *saved = NULL;
    size_t length = SH_CONFIG_MAX_FILE_BYTES + 1u;
    unsigned int flags = 0;

    oversized = (char *)malloc(length);
    CHECK(oversized != NULL);
    if (!oversized) return;
    memset(oversized, 'x', length);
    CHECK(make_temp_root(root, MAX_PATH));
    CHECK(make_config_dir(root, dir, path));
    CHECK(write_file(path, oversized, length));
    sh_config_test_reset();
    sh_config_test_set_local_appdata(root);
    sh_config_test_set_timestamp(L"20260722-151500");

    CHECK(sh_config_init() == 1);
    CHECK(sh_config_get_json("theme", NULL, 0, &flags) == 7);
    CHECK((flags & SH_CONFIG_STATUS_RECOVERED_CORRUPT) != 0);
    _snwprintf_s(backup, MAX_PATH, _TRUNCATE,
                 L"%s\\config.20260722-151500.corrupt.json", dir);
    {
        size_t saved_length = 0;
        CHECK(read_file(backup, &saved, &saved_length));
        CHECK(saved_length == length);
        CHECK(saved && memcmp(saved, oversized, length) == 0);
    }
    CHECK(count_files_with_prefix(dir, L"config.json.tmp.") == 0);

    free(saved);
    free(oversized);
    sh_config_test_reset();
    cleanup_temp_root(root);
}

static void test_structural_errors_are_recovered(void)
{
    static const char *documents[] = {
        "[]",
        "{\"settings\":{\"theme\":\"dark\"}}",
        "{\"schema_version\":0,\"settings\":{\"theme\":\"dark\"}}",
        "{\"schema_version\":-1,\"settings\":{\"theme\":\"dark\"}}",
        "{\"schema_version\":1.0,\"settings\":{\"theme\":\"dark\"}}",
        "{\"schema_version\":1e0,\"settings\":{\"theme\":\"dark\"}}",
        "{\"schema_version\":1,\"settings\":true}"
    };
    size_t i;

    for (i = 0; i < sizeof(documents) / sizeof(documents[0]); i++) {
        wchar_t root[MAX_PATH], dir[MAX_PATH], path[MAX_PATH];
        char *disk = NULL;
        unsigned int flags = 0;

        CHECK(make_temp_root(root, MAX_PATH));
        CHECK(make_config_dir(root, dir, path));
        CHECK(write_file(path, documents[i], strlen(documents[i])));
        sh_config_test_reset();
        sh_config_test_set_local_appdata(root);
        sh_config_test_set_timestamp(L"20260722-160000");

        CHECK(sh_config_init() == 1);
        CHECK(sh_config_get_json("theme", NULL, 0, &flags) == 7);
        CHECK((flags & SH_CONFIG_STATUS_RECOVERED_CORRUPT) != 0);
        CHECK(read_file(path, &disk, NULL));
        CHECK(disk && strstr(disk, "\"theme\": \"light\"") != NULL);
        CHECK(count_files_with_prefix(dir, L"config.20260722-160000") == 1);

        free(disk);
        sh_config_test_reset();
        cleanup_temp_root(root);
    }
}

static void test_backup_name_collision_never_overwrites_previous_recovery(void)
{
    wchar_t root[MAX_PATH], dir[MAX_PATH], path[MAX_PATH];
    wchar_t first_backup[MAX_PATH], second_backup[MAX_PATH];
    char *saved = NULL;
    const char previous[] = "previous recovery";
    const char corrupt[] = "{\"schema_version\":";

    CHECK(make_temp_root(root, MAX_PATH));
    CHECK(make_config_dir(root, dir, path));
    _snwprintf_s(first_backup, MAX_PATH, _TRUNCATE,
                 L"%s\\config.20260722-161500.corrupt.json", dir);
    _snwprintf_s(second_backup, MAX_PATH, _TRUNCATE,
                 L"%s\\config.20260722-161500.1.corrupt.json", dir);
    CHECK(write_file(first_backup, previous, sizeof(previous) - 1));
    CHECK(write_file(path, corrupt, sizeof(corrupt) - 1));
    sh_config_test_reset();
    sh_config_test_set_local_appdata(root);
    sh_config_test_set_timestamp(L"20260722-161500");

    CHECK(sh_config_init() == 1);
    CHECK(read_file(first_backup, &saved, NULL));
    CHECK(saved && strcmp(saved, previous) == 0);
    free(saved);
    saved = NULL;
    CHECK(read_file(second_backup, &saved, NULL));
    CHECK(saved && strcmp(saved, corrupt) == 0);

    free(saved);
    sh_config_test_reset();
    cleanup_temp_root(root);
}

static void test_rejects_oversized_api_inputs_without_mutation(void)
{
    wchar_t root[MAX_PATH], dir[MAX_PATH], path[MAX_PATH];
    char long_key[130];
    char *long_value;
    char value[16];
    char *before = NULL, *after = NULL;
    size_t length = SH_CONFIG_MAX_FILE_BYTES + 1u;

    long_value = (char *)malloc(length + 1u);
    CHECK(long_value != NULL);
    if (!long_value) return;
    memset(long_value, ' ', length);
    long_value[length] = 0;
    memset(long_key, 'k', sizeof(long_key) - 1);
    long_key[sizeof(long_key) - 1] = 0;

    CHECK(make_temp_root(root, MAX_PATH));
    CHECK(make_config_dir(root, dir, path));
    sh_config_test_reset();
    sh_config_test_set_local_appdata(root);
    CHECK(sh_config_init() == 1);
    CHECK(read_file(path, &before, NULL));

    CHECK(sh_config_set_json(long_key, "\"dark\"") ==
          SH_CONFIG_SET_REJECTED);
    CHECK(sh_config_set_json("theme", long_value) ==
          SH_CONFIG_SET_REJECTED);
    CHECK(sh_config_get_json(long_key, value, (int)sizeof(value), NULL) < 0);
    CHECK(sh_config_get_json("theme", value, (int)sizeof(value), NULL) == 7);
    CHECK(strcmp(value, "\"light\"") == 0);
    CHECK(read_file(path, &after, NULL));
    CHECK(before && after && strcmp(before, after) == 0);

    free(before);
    free(after);
    free(long_value);
    sh_config_test_reset();
    cleanup_temp_root(root);
}

static int start_child_set(const wchar_t *root, const wchar_t *theme,
                           unsigned int hold_ms, PROCESS_INFORMATION *process)
{
    STARTUPINFOW startup;
    wchar_t executable[MAX_PATH];
    wchar_t command[3 * MAX_PATH];
    if (!process ||
        !GetModuleFileNameW(NULL, executable,
                            (DWORD)(sizeof(executable) / sizeof(executable[0]))))
        return 0;
    memset(&startup, 0, sizeof(startup));
    memset(process, 0, sizeof(*process));
    startup.cb = sizeof(startup);
    if (_snwprintf_s(command, sizeof(command) / sizeof(command[0]), _TRUNCATE,
                     L"\"%s\" --child-set \"%s\" %s %u",
                     executable, root, theme, hold_ms) < 0)
        return 0;
    if (!CreateProcessW(NULL, command, NULL, NULL, FALSE, CREATE_NO_WINDOW,
                        NULL, NULL, &startup, process))
        return 0;
    CloseHandle(process->hThread);
    process->hThread = NULL;
    return 1;
}

static int wait_child_ok(PROCESS_INFORMATION *process)
{
    DWORD exit_code = (DWORD)-1;
    int ok;
    if (!process || !process->hProcess) return 0;
    ok = WaitForSingleObject(process->hProcess, 10000) == WAIT_OBJECT_0 &&
         GetExitCodeProcess(process->hProcess, &exit_code) &&
         exit_code == 0;
    CloseHandle(process->hProcess);
    process->hProcess = NULL;
    return ok;
}

static void test_process_writers_are_serialized(void)
{
    wchar_t root[MAX_PATH], dir[MAX_PATH], path[MAX_PATH];
    PROCESS_INFORMATION first = {0}, second = {0};
    char value[16];
    char *disk = NULL;
    const char initial[] =
        "{\"schema_version\":1,\"settings\":{\"theme\":\"light\","
        "\"entities.show_hidden\":false,"
        "\"entities.selection_mode\":\"off\","
        "\"navmesh.enabled\":true,\"navmesh.preview\":true,\"navmesh.embed_in_saved_maps\":true,\"prefabs.open_folders\":[],\"timelines.open_folders\":[],\"mods.collapsed_groups\":[],\"mods.store\":\"https://api.snapmapplus.com\",\"mods.scripted_maps\":true,\"dialogs.prefab_export\":\"\",\"dialogs.prefab_import\":\"\",\"dialogs.rawmap_save\":\"\",\"dialogs.rawmap_load\":\"\",\"dialogs.asset_export\":\"\","
        "\"future\":{\"keep\":true}},\"sentinel\":\"preserve\"}";

    CHECK(make_temp_root(root, MAX_PATH));
    CHECK(make_config_dir(root, dir, path));
    CHECK(write_file(path, initial, sizeof(initial) - 1));
    CHECK(start_child_set(root, L"dark", 400, &first));
    Sleep(50);
    CHECK(start_child_set(root, L"light", 0, &second));
    CHECK(wait_child_ok(&first));
    CHECK(wait_child_ok(&second));

    CHECK(read_file(path, &disk, NULL));
    CHECK(disk && strstr(disk, "\"sentinel\": \"preserve\"") != NULL);
    CHECK(disk && strstr(disk, "\"future\": {\"keep\":true}") != NULL);
    free(disk);
    disk = NULL;

    sh_config_test_reset();
    sh_config_test_set_local_appdata(root);
    CHECK(sh_config_init() == 1);
    CHECK(read_string("theme", value, (int)sizeof(value)) > 0);
    CHECK(strcmp(value, "light") == 0 || strcmp(value, "dark") == 0);

    sh_config_test_reset();
    cleanup_temp_root(root);
}

/* The window's read of a setting: the slot's owned text copied into value, and released. */
static int iface_get(sh_iface *iface, const char *key, char *value, size_t cap, unsigned int *flags)
{
    char *json = NULL;
    int n = iface->vtbl->config_get_json(iface, key, &json, flags);
    if (value && cap) value[0] = '\0';
    if (json && value && strlen(json) < cap) strcpy_s(value, cap, json);
    iface->vtbl->free_text(iface, json);
    return n;
}

static void test_asset_pins(void)
{
    wchar_t root[MAX_PATH], dir[MAX_PATH], path[MAX_PATH], legacy[MAX_PATH];
    char value[256], *disk = NULL;
    const char *seed = "{\"schema_version\":1,\"settings\":{\"theme\":\"dark\","
                       "\"assets.pins\":[{\"name\":\"bad\",\"type\":\"\"}],\"extra\":42}}";
    const char *list = "{\"version\":1,\"pins\":[null,{\"name\":\"x\"},"
                       "{\"type\":\"sound\",\"name\":\"Play\"},{\"type\":\"material\",\"name\":\"play\"}]}";
    const char *bare = "[{\"type\":\"material\",\"name\":\"Stone\"}]";
    const char *empty[] = {"{\"version\":1,\"pins\":[]}", "bad json", "[]"};
    CHECK(SH_CONFIG_MAX_FILE_BYTES == 256u * 1024u);
    CHECK(make_temp_root(root, MAX_PATH) && make_config_dir(root, dir, path));
    _snwprintf_s(legacy, MAX_PATH, _TRUNCATE, L"%s\\pinned.json", dir);
    sh_config_test_reset();
    sh_config_test_set_local_appdata(root);
    CHECK(write_file(path, seed, strlen(seed)) && sh_config_init());
    CHECK(sh_config_get_json("assets.pins", value, sizeof value, NULL) == 2 && !strcmp(value, "[]"));
    CHECK(read_string("theme", value, sizeof value) == 4 && !strcmp(value, "dark"));
    CHECK(read_file(path, &disk, NULL) && strstr(disk, "\"extra\": 42") && strstr(disk, "\"assets.pins\": []"));
    free(disk);
    for (size_t i = 0; i < ARRAYSIZE(empty); ++i) {
        CHECK(write_file(legacy, empty[i], strlen(empty[i])));
        CHECK(sh_config_init() && !file_exists(legacy));
    }
    CHECK(sh_config_set_json("assets.pins", "[{\"type\":\"a\",\"name\":3}]") == SH_CONFIG_SET_REJECTED);
    CHECK(sh_config_set_json("assets.pins", "[{\"type\":\"a\",\"name\":\"\"}]") == SH_CONFIG_SET_REJECTED);
    CHECK(sh_config_set_json("assets.pins", " [ ] ") == SH_CONFIG_SET_PERSISTED);
    CHECK(write_file(legacy, list, strlen(list)));
    sh_config_test_fail_next(SH_CONFIG_TEST_FAIL_REPLACE);
    CHECK(!sh_config_init() && file_exists(legacy));
    CHECK(sh_config_init() && !file_exists(legacy));
    CHECK(sh_config_get_json("assets.pins", value, sizeof value, NULL) > 2 &&
          !strcmp(value, "[{\"name\":\"Play\",\"type\":\"sound\"}]"));
    CHECK(write_file(legacy, bare, strlen(bare)));
    CHECK(sh_config_init() && !file_exists(legacy));
    CHECK(sh_config_get_json("assets.pins", value, sizeof value, NULL) > 2 && strstr(value, "Play"));
    CHECK(DeleteFileW(path) && write_file(legacy, bare, strlen(bare)));
    CHECK(sh_config_init() && !file_exists(legacy));
    CHECK(sh_config_get_json("assets.pins", value, sizeof value, NULL) > 2 && strstr(value, "Stone"));
    {
        char *large = malloc(100001);
        CHECK(large != NULL);
        if (large) {
            memset(large, 'x', 100000);
            const char prefix[] = "[{\"type\":\"a\",\"name\":\"";
            memcpy(large, prefix, sizeof prefix - 1);
            memcpy(large + 99997, "\"}]", 4);
            CHECK(sh_config_set_json("assets.pins", large) == SH_CONFIG_SET_PERSISTED);
            CHECK(sh_config_init() && sh_config_get_json("assets.pins", NULL, 0, NULL) == 100000);
            free(large);
        }
    }
    sh_config_test_reset();
    cleanup_temp_root(root);
}

static void test_shared_interface_uses_registered_config_service(void)
{
    wchar_t root[MAX_PATH];
    sh_iface *iface;
    char value[32] = {0};
    unsigned int flags = 99;

    CHECK(make_temp_root(root, MAX_PATH));
    sh_config_test_reset();
    sh_config_test_set_local_appdata(root);
    CHECK(sh_config_init() == 1);
    iface = sh_iface_create();
    CHECK(iface != NULL);
    sh_config_bind_iface_slots();
    CHECK(iface && iface->vtbl && iface->vtbl->config_get_json);
    CHECK(iface && iface->vtbl && iface->vtbl->config_set_json);
    if (iface && iface->vtbl && iface->vtbl->config_get_json &&
        iface->vtbl->config_set_json) {
        CHECK(iface_get(iface, "assets.pins", value, sizeof value, NULL) == 2 && !strcmp(value, "[]"));
        CHECK(iface->vtbl->config_set_json(iface, "assets.pins", "{}") == SH_CONFIG_SET_REJECTED);
        CHECK(iface->vtbl->config_set_json(iface, "assets.pins", "[{\"type\":\"a\",\"name\":\"b\"}]") == SH_CONFIG_SET_PERSISTED);
        CHECK(iface_get(iface, "assets.pins", value, sizeof value, NULL) > 2 && strstr(value, "\"b\""));
        CHECK(iface_get(iface, "assets.tab_split", value, sizeof value, NULL) == 3);
        CHECK(strcmp(value, "0.4") == 0);
        CHECK(iface->vtbl->config_set_json(iface, "assets.tab_split", "0.625") == SH_CONFIG_SET_PERSISTED);
        CHECK(iface->vtbl->config_set_json(iface, "assets.modal_split", "0.3") == SH_CONFIG_SET_PERSISTED);
        CHECK(iface->vtbl->config_set_json(iface, "assets.tab_split", "1.1") == SH_CONFIG_SET_REJECTED);
        CHECK(iface_get(iface, "assets.tab_split", value, sizeof value, NULL) == 5);
        CHECK(strcmp(value, "0.625") == 0);
        CHECK(iface_get(iface, "assets.stage_prefs", value, sizeof value, NULL) == 2);
        CHECK(strcmp(value, "{}") == 0);
        CHECK(iface->vtbl->config_set_json(iface, "assets.stage_prefs", "{\"material.material.surface\":\"sphere\"}") == SH_CONFIG_SET_PERSISTED);
        CHECK(iface->vtbl->config_set_json(iface, "assets.stage_prefs", "[]") == SH_CONFIG_SET_REJECTED);
        CHECK(iface_get(iface, "assets.stage_prefs", value, sizeof value, NULL) > 2);
        CHECK(iface_get(iface, "theme", value, sizeof value, &flags) == 7);
        CHECK(strcmp(value, "\"light\"") == 0);
        CHECK(flags == 0);
        CHECK(iface_get(iface, "entities.show_hidden", value, sizeof value, NULL) == 5);
        CHECK(strcmp(value, "false") == 0);
        CHECK(iface_get(iface, "navmesh.enabled", value, sizeof value, NULL) == 4);
        CHECK(strcmp(value, "true") == 0);
        CHECK(iface->vtbl->config_set_json(
                  iface, "navmesh.enabled", "false") ==
              SH_CONFIG_SET_PERSISTED);
        CHECK(iface_get(iface, "navmesh.enabled", value, sizeof value, NULL) == 5);
        CHECK(strcmp(value, "false") == 0);
        CHECK(iface->vtbl->config_set_json(
                  iface, "entities.selection_mode", "\"follow\"") ==
              SH_CONFIG_SET_PERSISTED);
        CHECK(iface_get(iface, "entities.selection_mode", value, sizeof value, NULL) == 8);
        CHECK(strcmp(value, "\"follow\"") == 0);
        CHECK(iface->vtbl->config_set_json(iface, "theme", "\"dark\"") ==
              SH_CONFIG_SET_PERSISTED);
        CHECK(iface->vtbl->config_set_json(iface, "unknown", "true") ==
              SH_CONFIG_SET_REJECTED);
        CHECK(iface_get(iface, "theme", value, sizeof value, NULL) == 6);
        CHECK(strcmp(value, "\"dark\"") == 0);
    }

    sh_config_test_reset();
    cleanup_temp_root(root);
}

static void test_editor_preferences(void)
{
    wchar_t root[MAX_PATH];
    sh_json_object edits = {0}, got = {0};
    char json[512];
    int n;
    CHECK(make_temp_root(root, MAX_PATH));
    sh_config_test_reset();
    sh_config_test_set_local_appdata(root);
    CHECK(sh_config_init());
    CHECK(sh_config_get_json("editor.settings", json, sizeof json, NULL) == 2 && !strcmp(json, "{}"));
    CHECK(sh_json_object_set(&edits, "aaaaaaaa/guides", "true", 2));
    CHECK(sh_config_apply_editor_settings(&edits));
    sh_json_object_free(&edits);
    CHECK(sh_json_object_set(&edits, "bbbbbbbb/guides", "false", 2));
    CHECK(sh_config_apply_editor_settings(&edits));
    sh_json_object_free(&edits);
    sh_config_test_reset();
    sh_config_test_set_local_appdata(root);
    CHECK(sh_config_init());
    n = sh_config_get_json("editor.settings", json, sizeof json, NULL);
    CHECK(n > 0 && sh_json_parse_object(json, n, 8, &got));
    CHECK(got.count == 2 && !strcmp(sh_json_object_get(&got, "aaaaaaaa/guides"), "true"));
    CHECK(!strcmp(sh_json_object_get(&got, "bbbbbbbb/guides"), "false"));
    sh_json_object_free(&got);
    sh_config_test_reset();
    cleanup_temp_root(root);
}

int wmain(int argc, wchar_t **argv)
{
    if (argc == 5 && wcscmp(argv[1], L"--child-set") == 0) {
        const char *value_json;
        unsigned int hold_ms = (unsigned int)_wtoi(argv[4]);
        if (wcscmp(argv[3], L"dark") == 0)
            value_json = "\"dark\"";
        else if (wcscmp(argv[3], L"light") == 0)
            value_json = "\"light\"";
        else
            return 2;
        sh_config_test_reset();
        sh_config_test_set_local_appdata(argv[2]);
        if (sh_config_init() != 1) return 3;
        sh_config_test_hold_mutex_ms(hold_ms);
        if (sh_config_set_json("theme", value_json) !=
            SH_CONFIG_SET_PERSISTED)
            return 4;
        sh_config_test_reset();
        return 0;
    }
    test_asset_pins();
    test_editor_preferences();
    test_first_run_creates_defaults_and_getter_contract();
    test_loads_existing_theme_without_rewriting();
    test_sets_valid_theme_and_preserves_unknown_values();
    test_entity_settings_validation_and_persistence();
    test_user_overrides_setting_validation_and_persistence();
    test_long_store_address();
    test_repairs_missing_and_invalid_registered_values();
    test_setter_rereads_external_edits_and_recreates_deleted_file();
    test_accepts_bom_and_canonicalizes_registered_strings();
    test_corrupt_file_is_backed_up_and_replaced();
    test_newer_schema_is_never_modified();
    test_first_write_failures_use_volatile_defaults_and_clean_temp();
    test_mutation_failures_keep_old_file_and_session_value();
    test_partial_existing_replace_keeps_old_file();
    test_partial_existing_replace_restores_moved_old_file();
    test_partial_startup_repair_restores_moved_old_file();
    test_startup_restores_interrupted_existing_replace();
    test_failed_corrupt_recovery_leaves_original_untouched();
    test_partial_replace_result_is_reconciled_from_disk();
    test_oversized_file_is_recovered_with_exact_backup();
    test_structural_errors_are_recovered();
    test_backup_name_collision_never_overwrites_previous_recovery();
    test_rejects_oversized_api_inputs_without_mutation();
    test_process_writers_are_serialized();
    test_shared_interface_uses_registered_config_service();
    if (g_failed) {
        fprintf(stderr, "config_test: %d failure(s)\n", g_failed);
        return 1;
    }
    puts("config_test: OK");
    return 0;
}
