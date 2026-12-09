/* unit_cli.c -- builds one mod folder, computes the units of the names given, and composes each into a folder of its
 * own.
 *
 *   unit_cli mod=<mod folder> out=<folder> doom=<install root> names=<name>[,<name>...] [compose=1]
 *   unit_cli closure=1 doom=<install root> names=<name>[,<name>...]   (names=@lines reads roots.txt, a name a line)
 *   (with out=<folder>, each name's stock unit is also composed there as the game composes a map's campaign content,
 *   one "compose <name>\t<files>" or "compose <name>\tFAILED\t<cause>" line each; the folder is left for served_cli)
 *   (names=@objects lists every object of the mod, one "object <name>\t<type>" line each before its unit line)
 *
 * A name is one a map places, an author path, or a root as a row names it ("map" for what the mod gives every map
 * that uses it, "asset/<path>"). Each gets one line "unit <name>\t<hash>\t<kind>\t<files>\t<bytes>\t<pointers>\t<root>"
 * on stdout, with a last column "empty" for a map unit that carries nothing, and its manifest at
 * <out>\units\<hash>.json; compose=1 composes the unit at <out>\<n>-unit for served_cli. Exit 0, 1 when a unit or a
 * composition failed, 2 on a usage error. load=1 uses the folder's existing build without writing it. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdlib.h>
#include "../src/migrator/unit_slicer.h"

int wmain(int argc, wchar_t **args)
{
    int i, result = 2;
    char **argv = calloc((size_t)argc + 1, sizeof *argv);
    if (!argv) return 2;
    for (i = 0; i < argc; i++) {
        int n = WideCharToMultiByte(CP_UTF8, 0, args[i], -1, NULL, 0, NULL, NULL);
        if (!n || !(argv[i] = malloc(n)) || !WideCharToMultiByte(CP_UTF8, 0, args[i], -1, argv[i], n, NULL, NULL))
            goto done;
    }
    result = sh_unit_run(NULL, argc, argv, 0);
done:
    for (i = 0; i < argc; i++) free(argv[i]);
    free(argv);
    return result;
}
