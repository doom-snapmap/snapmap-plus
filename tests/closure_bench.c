/* closure_bench.c -- measures a Refresh (the build of a mod folder) and the closure of what a map uses of it, on
 * a real mod folder and a real DOOM install, with no game running.
 *
 *   closure_bench mod=<mod folder> doom=<install root> [runs=<n>] [write=1] [cold=1] [list=<file>]
 *
 * The folder is read, and written only with write=1 (the build's own files under <mod folder>\.build, as a Refresh
 * writes them), so point it at a copy of a mod and never at a folder a game is serving. One line per measurement,
 * "<what>\t<milliseconds>\t<detail>", and a last line "ok" or "FAILED <why>". Exit 0, 1 when a step failed, 2 on a
 * usage error.
 *
 *   stock        the game's archive index, read once per process (not part of a build)
 *   build        sh_mb_build of the folder; run 1 is the first of the process
 *   unit         sh_unit_of one object the mod adds (a Toybox row), and the map root
 *   row          the units of every Toybox row and the map root: what a map placing them all pins
 *   warm         sh_unit_warm after the build: the closure graph made whole and its refs saved (run 2: nothing to
 *                do; run 3: the graph made again from the saved refs, as after a rebuild)
 *   view         the files a map placing them all is served in Play (sh_unit_view); run 1 has no graph in memory
 *   same         the view keeps exactly the files the units keep between them
 *
 * list=<file> writes what the build and that view say of the folder, to compare two versions of the builder on one
 * mod: a line "W\t<warning>" per build warning, then per file of the build "K\t<path>" when a map placing every
 * Toybox row is served it and "-\t<path>" when it is not.
 */
#define WIN32_LEAN_AND_MEAN
#include "heap_out.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "modbundle.h"
#include "modunit.h"
#include "modlook.h"
#include "modprog.h"
#include "modstock.h"
#include "sdk.h"
#include "text.h"
#include "../src/backend/script/script_compile.h"

#include "modserve.h"
#include "../src/backend/nav_bake.h"
#include "../src/backend/script/script_runtime.h"

void backend_log(const char *message) { (void)message; }
/* What the serving layer linked here would call: nothing of it runs. */
void sh_nav_bake_source_update_begin(void) {}
void sh_nav_bake_source_update_end(int committed) { (void)committed; }
int sh_nav_bake_open(const char *name, sh_nav_bake_reader read_shipped, unsigned char **out_bytes, size_t *out_len)
{ (void)name; (void)read_shipped; if (out_bytes) *out_bytes = NULL; if (out_len) *out_len = 0; return 0; }
int sh_nav_bake_overlay_open(const char *name, unsigned char **out, size_t *length)
{ (void)name; if (out) *out = NULL; if (length) *length = 0; return 0; }
int sh_navmesh_open(const char *name, unsigned char **out_bytes, size_t *out_len)
{ (void)name; *out_bytes = NULL; *out_len = 0; return 0; }
int sh_navmesh_validate_aas(const unsigned char *p, size_t n, char *e, size_t cap)
{ (void)p; (void)n; if (e && cap) e[0] = 0; return 0; }
void sh_script_set_map_provider(sh_script_map_mods_fn fn, void *context) { (void)fn; (void)context; }

static int stock_exists(void *ctx, const char *request)
{
    (void)ctx;
    return sh_modstock_exists(request) == 1 || sh_modprog_owns(request) ? 1 : sh_modstock_exists(request);
}
static sh_mb_resolver g_resolver = { NULL, NULL, stock_exists, NULL };

static int game(void *ctx, const char *request, char sha256[SH_MB_HASH_HEX + 1], char *source, size_t cap)
{
    unsigned long long size = 0;
    int got;
    (void)ctx;
    if (sh_modprog_owns(request)) {
        unsigned char *bytes = NULL;
        size_t len = 0;
        if (sh_modprog_read(request, &bytes, &len) != SH_MB_STOCK_OK || !bytes) return -1;
        sh_mb_sha256_hex(bytes, len, sha256);
        HeapFree(GetProcessHeap(), 0, bytes);
        strcpy_s(source, cap, SH_MODPROG_CONTAINER);
        return 1;
    }
    got = sh_modstock_exists(request);
    if (got != 1) return got;
    if (sh_modstock_identify(request, sha256, &size) != SH_MB_STOCK_OK) return -1;
    if (sh_modstock_container(request, sha256, source, cap) != SH_MB_STOCK_OK) strcpy_s(source, cap, "loose");
    return 1;
}

static double now_ms(void)
{
    static LARGE_INTEGER freq;
    LARGE_INTEGER t;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * 1000.0 / (double)freq.QuadPart;
}

static void line(const char *what, double ms, const char *fmt, ...)
{
    va_list ap;
    printf("%s\t%.1f\t", what, ms);
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    fflush(stdout);
}

int main(int argc, char **argv)
{
    const char *mod = NULL, *doom = NULL, *list = NULL;
    int runs = 3, write = 0, k, r, failed = 0;
    size_t i, nroots = 0;
    char **roots = NULL, *cause = NULL, first_hash[SH_MB_HASH_HEX + 1] = "";
    unsigned char *view_keep = NULL, *union_keep = NULL;
    sh_mb_bundle b;
    sh_unit_env env;
    double t0;
    for (k = 1; k < argc; k++) {
        if (!strncmp(argv[k], "mod=", 4)) mod = argv[k] + 4;
        else if (!strncmp(argv[k], "doom=", 5)) doom = argv[k] + 5;
        else if (!strncmp(argv[k], "runs=", 5)) runs = atoi(argv[k] + 5);
        else if (!strcmp(argv[k], "write=1")) write = 1;
        else if (!strncmp(argv[k], "list=", 5)) list = argv[k] + 5;
    }
    if (!mod || !doom || runs < 1) {
        fprintf(stderr, "usage: closure_bench mod=<folder> doom=<install root> [runs=<n>] [write=1]\n");
        return 2;
    }
    t0 = now_ms();
    sh_modstock_set_install(doom);
    sh_modstock_register();
    (void)sh_modstock_exists("generated/decls/entitydef/ai/demon/imp.decl");
    line("stock", now_ms() - t0, "%s", doom);
    sh_mb_set_script_check(sh_script_compile_check);
    sh_mb_set_look_compiler(sh_look_compile_notes);
    sh_mb_set_sdk_compiler(sh_sdk_build_compile);

    memset(&b, 0, sizeof b);
    for (r = 1; r <= runs; r++) {
        sh_mb_free(&b);
        t0 = now_ms();
        if (!sh_mb_build(mod, NULL, &g_resolver, &b)) {
            printf("FAILED the mod does not build: %s\n", sh_mb_first_cause(&b));
            return 1;
        }
        line("build", now_ms() - t0, "run %d\t%s\t%zu files\t%llu bytes", r, b.hash, b.file_count, b.total_size);
        if (r == 1) strcpy_s(first_hash, sizeof first_hash, b.hash);
        else if (strcmp(first_hash, b.hash)) { printf("FAILED two builds of the same folder differ\n"); return 1; }
        if (write) {
            t0 = now_ms();
            if (!sh_mb_write(&b, mod, &cause)) { printf("FAILED not written: %s\n", cause ? cause : "?"); return 1; }
            line("write", now_ms() - t0, "run %d", r);
        }
    }

    /* the Toybox rows the mod adds: what a map places */
    roots = (char **)calloc(b.file_count + 2, sizeof *roots);
    if (!roots) return 1;
    for (i = 0; i < b.file_count; i++) {
        const sh_mb_file *f = &b.files[i];
        if (f->absent || f->cls != SH_MB_CLASS_ADD || !f->pname || !f->ptype || _stricmp(f->ptype, "snapEditorEntityDef")) continue;
        roots[nroots++] = f->pname;
    }
    roots[nroots++] = (char *)SH_UNIT_ROOT_MAP;

    /* what a Refresh does after its build: the build's graph made whole, its refs saved beside the build */
    t0 = now_ms();
    sh_unit_warm(&b, mod);
    line("warm", now_ms() - t0, "run 1");
    t0 = now_ms();
    sh_unit_warm(&b, mod);
    line("warm", now_ms() - t0, "run 2");
    /* as after a rebuild: no graph of the build in memory, its files' refs in the folder's cache */
    sh_unit_forget();
    t0 = now_ms();
    sh_unit_warm(&b, mod);
    line("warm", now_ms() - t0, "run 3\tno graph in memory");

    /* the files a map placing every row is served in Play: run 1 with no graph in memory (the refs are read from
     * the folder's cache), the others on the graph run 1 left */
    sh_unit_forget();
    for (r = 1; r <= 3; r++) {
        unsigned char *keep = NULL;
        char *why = NULL;
        size_t kept = 0;
        t0 = now_ms();
        if (!sh_unit_view(&b, mod, (const char *const *)roots, nroots, &keep, &why)) {
            printf("FAILED view: %s\n", why ? why : "?");
            free(why);
            failed = 1;
            break;
        }
        for (i = 0; i < b.file_count; i++) kept += keep[i];
        line("view", now_ms() - t0, "run %d\t%zu roots\t%zu files kept of %zu", r, nroots, kept, b.file_count);
        if (r == 1) view_keep = keep;
        else free(keep);
    }

    env.game = game;
    env.game_context = NULL;
    union_keep = (unsigned char *)calloc(b.file_count + 1, 1);
    for (r = 1; r <= 2; r++) {
        double total = 0;
        unsigned long long bytes = 0;
        size_t files = 0;
        for (i = 0; i < nroots; i++) {
            sh_unit u;
            char *why = NULL;
            double ms;
            t0 = now_ms();
            if (!sh_unit_of(&b, mod, roots[i], &env, &u, &why)) {
                printf("FAILED unit %s: %s\n", roots[i], why ? why : "?");
                free(why);
                failed = 1;
                continue;
            }
            ms = now_ms() - t0;
            total += ms;
            files += u.files;
            bytes += u.bytes;
            line("unit", ms, "run %d\t%s\t%s\t%zu files\t%zu pointers\t%llu bytes", r, roots[i], u.hash, u.files, u.pointers, u.bytes);
            if (union_keep && u.keep) { size_t k; for (k = 0; k < b.file_count; k++) union_keep[k] |= u.keep[k]; }
            sh_unit_free(&u);
        }
        line("row", total, "run %d\t%zu roots\t%zu file visits\t%llu bytes", r, nroots, files, bytes);
    }
    /* the view is the union of the units */
    if (view_keep && union_keep && !failed) {
        size_t differ = 0;
        for (i = 0; i < b.file_count; i++) differ += (view_keep[i] != 0) != (union_keep[i] != 0);
        if (differ) { printf("FAILED the view and the units differ in %zu files\n", differ); failed = 2; }
        else printf("same\tthe view keeps exactly the files of the units\n");
    }
    if (list && view_keep) {
        FILE *out = NULL;
        if (fopen_s(&out, list, "wb") || !out) { printf("FAILED %s cannot be written\n", list); failed = 1; }
        else {
            for (i = 0; i < b.warning_list_count; i++) fprintf(out, "W\t%s\n", b.warning_list[i]);
            for (i = 0; i < b.file_count; i++) fprintf(out, "%c\t%s\n", view_keep[i] ? 'K' : '-', b.files[i].path);
            fclose(out);
        }
    }
    free(view_keep);
    free(union_keep);
    free(roots);
    sh_mb_free(&b);
    printf(failed == 1 ? "FAILED a unit was not made\n" : failed ? "FAILED\n" : "ok\n");
    return failed;
}
