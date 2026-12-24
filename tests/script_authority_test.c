/* Client permissions require review of the binding, including its receiver.
 * New server-only operations need no entry. A change of implementation or
 * exposure must be reviewed even if the method name stays unchanged. */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "../src/backend/script/script_api_table.gen.h"

static const char *const reviewed[] = {
#include "script_client_bindings.inc"
};

static const struct { const char *bus, *name; int realm; } hooks[] = {
#include "script_client_hooks.inc"
};

static int seen_binding[sizeof reviewed / sizeof reviewed[0]], seen_hook[sizeof hooks / sizeof hooks[0]];
static int checked, exposed, errors, exposed_hooks;

static void check_hooks(const char *bus, const sh_api_hook_info *rows, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        int realm = SH_API_REALM_SERVER;
        for (size_t j = 0; j < sizeof hooks / sizeof hooks[0]; j++) {
            if (!strcmp(bus, hooks[j].bus) && !strcmp(rows[i].name, hooks[j].name)) {
                if (seen_hook[j]++) errors++;
                realm = hooks[j].realm;
            }
        }
        if (rows[i].realm != SH_API_REALM_SERVER) exposed_hooks++;
        if (rows[i].realm != realm) {
            fprintf(stderr, "Unexpected %s hook realm for %s\n", bus, rows[i].name);
            errors++;
        }
    }
}

static int approved(const char *key)
{
    for (size_t i = 0; i < sizeof reviewed / sizeof reviewed[0]; i++)
        if (strcmp(key, reviewed[i]) == 0) return !seen_binding[i]++;
    return 0;
}

static void inspect(const char *path, const char *file)
{
    char line[2048], key[2048];
    int inside = 0;
    FILE *fp;
    if (fopen_s(&fp, path, "r") != 0) { errors++; return; }
    while (fgets(line, sizeof line, fp)) {
        char name[256], fn[256], form[80], owner[128], realm[64], cleanup[64], arg[128];
        int client;
        if (strstr(line, "static const sh_script_api_row ")) { inside = 1; continue; }
        if (!inside || !line[strspn(line, " \t\r\n")]) continue;
        if (!strncmp(line, "};", 2)) { inside = 0; continue; }
        if (sscanf_s(line, " { \"%255[^\"]\", %255[^,], %79[^,], %127[^,], %63[^,], %63[^,], %127[^,], %d",
                     name, (unsigned)sizeof name, fn, (unsigned)sizeof fn, form, (unsigned)sizeof form,
                     owner, (unsigned)sizeof owner, realm, (unsigned)sizeof realm, cleanup, (unsigned)sizeof cleanup,
                     arg, (unsigned)sizeof arg, &client) != 8) {
            fprintf(stderr, "Unparsed binding in %s: %s", file, line);
            errors++;
            continue;
        }
        checked++;
        if (!strcmp(realm, "SH_API_REALM_SERVER") && !client) continue;
        exposed++;
        snprintf(key, sizeof key, "%s %s %s %s %s %s %s", file, name, fn, form, owner, realm, arg);
        if (client != 1 || !approved(key)) {
            fprintf(stderr, "Client contract needs review: %s\n", key);
            errors++;
        }
    }
    if (inside || ferror(fp)) { fprintf(stderr, "Incomplete API table in %s\n", path); errors++; }
    fclose(fp);
}

static void walk(const char *dir)
{
    WIN32_FIND_DATAA entry;
    char path[2048];
    HANDLE h;
    snprintf(path, sizeof path, "%s\\*", dir);
    h = FindFirstFileA(path, &entry);
    if (h == INVALID_HANDLE_VALUE) { errors++; return; }
    do {
        const char *file = entry.cFileName;
        size_t n = strlen(file);
        if (file[0] == '.' || (entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        snprintf(path, sizeof path, "%s\\%s", dir, file);
        if (entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) walk(path);
        else if (!strncmp(file, "script_api_", 11) && n > 17 && !strcmp(file + n - 6, ".gen.h") &&
                 strcmp(file, "script_api_table.gen.h")) inspect(path, file);
    } while (FindNextFileA(h, &entry));
    if (GetLastError() != ERROR_NO_MORE_FILES) errors++;
    FindClose(h);
}

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    walk(argv[1]);
    check_hooks("entity", SH_API_ENTITY_HOOKS, SH_API_EHOOK_COUNT);
    check_hooks("engine", SH_SCRIPT_HOOKS, SH_SCRIPT_HOOK_COUNT);
    for (size_t i = 0; i < sizeof reviewed / sizeof reviewed[0]; i++)
        if (seen_binding[i] != 1) errors++;
    for (size_t j = 0; j < sizeof hooks / sizeof hooks[0]; j++)
        if (seen_hook[j] != 1) errors++;
    /* A part can contain only hooks. Check completeness against the expanded
     * function index, which counts each root of a universal method. */
    if (checked != SH_API_ROW_COUNT || exposed != sizeof reviewed / sizeof reviewed[0] ||
        exposed_hooks != sizeof hooks / sizeof hooks[0]) {
        fprintf(stderr, "Incomplete binding scan or stale client contract\n");
        errors++;
    }
    printf("%d bindings, %d client contracts, %d hooks, %d errors\n", checked, exposed,
           SH_API_EHOOK_COUNT + SH_SCRIPT_HOOK_COUNT, errors);
    return !checked || !exposed || errors;
}
