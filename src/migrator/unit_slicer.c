#define WIN32_LEAN_AND_MEAN
#include "unit_slicer.h"
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "backend_log.h"
#include "modbundle.h"
#include "modunit.h"
#include "modlook.h"
#include "modprog.h"
#include "modstock.h"
#include "sdk.h"
#include "sdk_logic_node.h"
#include "text.h"
#include "../backend/script/script_compile.h"

/* Offline operations report their diagnostics to the caller. */
void backend_log(const char *message) { (void)message; }

typedef struct {
    const char *work;
    char *mod, *out, *doom;
    FILE *messages, *errors;
} slice_call;

/* Give each local CRT stream its own non-inheritable handle. _fdopen takes
 * ownership of its descriptor, which owns the duplicate after _open_osfhandle. */
static FILE *pipe_stream(HANDLE writer)
{
    HANDLE copy;
    if (!DuplicateHandle(GetCurrentProcess(), writer, GetCurrentProcess(), &copy, 0, FALSE, DUPLICATE_SAME_ACCESS))
        return NULL;
    int fd = _open_osfhandle((intptr_t)copy, _O_WRONLY | _O_TEXT | _O_NOINHERIT);
    if (fd < 0) { CloseHandle(copy); return NULL; }
    FILE *stream = _fdopen(fd, "wt");
    if (!stream) _close(fd);
    return stream;
}

/* The standalone CLI passes NULL for work and retains its argument spelling.
 * The installer supplies a fully qualified working directory for relative inputs. */
static char *work_path(const slice_call *call, const char *name)
{
    if (!call->work || !name[0] || name[0] == '\\' || name[0] == '/' || name[1] == ':')
        return sh_text(name);
    return sh_textf("%s\\%s", call->work, name);
}

/* A backend diagnostic can quote the path it was passed. Remove the work
 * prefix we supplied so the message names the caller's original argument. */
static void display_path(char *message, const char *resolved, const char *argument)
{
    if (message && strcmp(resolved, argument)) {
        char *at = strstr(message, resolved);
        if (at) {
            const char *suffix = at + strlen(resolved) - strlen(argument);
            memmove(at, suffix, strlen(suffix) + 1);
        }
    }
}

static unsigned char *read_work_file(const slice_call *call, const char *name, size_t *len)
{
    char *path = work_path(call, name);
    unsigned char *data = path ? sh_mb_read_file(path, (size_t)-1, len) : NULL;
    free(path);
    return data;
}

static int stock_exists(void *ctx, const char *request)
{
    (void)ctx;
    int exists = sh_modstock_exists(request);
    return sh_modprog_owns(request) ? 1 : exists;
}
static sh_mb_resolver g_resolver = { stock_exists, NULL };

typedef struct {
    const char *folder;
    const sh_mb_bundle *stored;
    int prepared;
} loaded_sdk;

static int game(void *ctx, const char *request, char sha256[SH_MB_HASH_HEX + 1], char *source, size_t cap)
{
    loaded_sdk *sdk = (loaded_sdk *)ctx;
    unsigned long long size = 0;
    int got;
    if (sdk && !sh_modprog_owns(request) && (sh_mb_product_decl(request) || sh_mb_product_hashed(request))) {
        /* Derive SDK bytes in this process using the same input layout as the original build.
         * Only compositions hold materialized units. Author folders can still contain font and editor sources. */
        if (!sdk->prepared) {
            sh_mb_bundle derived;
            int ok = sdk->stored->units_of_count
                         ? sh_mb_build_composition(sdk->folder, sdk->stored->id, &g_resolver, &derived)
                         : sh_mb_build(sdk->folder, sdk->stored->id, &g_resolver, &derived);
            sdk->prepared = ok ? 1 : -1;
            sh_mb_free(&derived);
        }
        if (sdk->prepared < 0) return -1;
    }
    if (sh_modprog_owns(request)) {
        unsigned char *bytes = NULL;
        size_t len = 0;
        if (sh_modprog_read(request, &bytes, &len) != SH_MB_STOCK_OK || !bytes) return -1;
        sh_mb_sha256_hex(bytes, len, sha256);
        HeapFree(GetProcessHeap(), 0, bytes);
        if (sdk) {
            for (size_t i = 0; i < sdk->stored->file_count; i++) {
                const sh_mb_file *f = &sdk->stored->files[i];
                if (f->stock && f->stock_source && !_stricmp(f->stock_source, request) && strcmp(f->blob, sha256))
                    return -1;
            }
        }
        strcpy_s(source, cap, SH_MODPROG_CONTAINER);
        return 1;
    }
    got = sh_modstock_exists(request);
    if (got != 1) return got;
    if (sh_modstock_identify(request, sha256, &size) != SH_MB_STOCK_OK) return -1;
    if (sh_modstock_container(request, sha256, source, cap) != SH_MB_STOCK_OK) strcpy_s(source, cap, "loose");
    return 1;
}

typedef struct src_ctx { const char *folder; } src_ctx;
static char *source_of(void *ctx, const char *path)
{
    const src_ctx *s = (const src_ctx *)ctx;
    return sh_mb_payload_path(s->folder, path);
}

/* A stock unit holds pointers only: no file of it is here to copy. */
static char *no_source(void *ctx, const char *path) { (void)ctx; (void)path; return NULL; }

static int make_directory(const char *path)
{
    wchar_t *wide = sh_mb_wpath(path);
    if (!wide) return 0;
    int ok = CreateDirectoryW(wide, NULL);
    if (!ok && GetLastError() == ERROR_ALREADY_EXISTS) {
        DWORD attrs = GetFileAttributesW(wide);
        ok = attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY);
    }
    free(wide);
    return ok;
}

static FILE *open_file(const char *path, const wchar_t *mode)
{
    wchar_t *wide = sh_mb_wpath(path);
    FILE *f = NULL;
    if (wide) _wfopen_s(&f, wide, mode);
    free(wide);
    return f;
}

static int write_file(const char *path, const void *data, size_t len)
{
    FILE *f = open_file(path, L"wb");
    if (!f) return 0;
    size_t n = fwrite(data, 1, len, f);
    return fclose(f) == 0 && n == len;
}

static int extract_stock(slice_call *call, const char *request, const char *sha, const char *out)
{
    unsigned char *bytes = NULL;
    size_t len = 0;
    if (sh_modstock_read(request, sha, &bytes, &len) != SH_MB_STOCK_OK || !bytes) {
        fprintf(call->errors, "installed game file %s does not match this build\n", request);
        return 0;
    }
    char *path = work_path(call, out);
    int ok = path && write_file(path, bytes, len);
    free(path);
    HeapFree(GetProcessHeap(), 0, bytes);
    return ok;
}

static FILE *open_requests(const slice_call *call)
{
    char *path = work_path(call, "requests.txt");
    FILE *f = path ? open_file(path, L"rb") : NULL;
    free(path);
    return f;
}

static int extract_stock_list(slice_call *call)
{
    FILE *requests = open_requests(call);
    char line[8192];
    int ok = 1;
    if (!requests) return 0;
    while (fgets(line, sizeof line, requests)) {
        char *tab = strchr(line, '\t');
        size_t end = strcspn(line, "\r\n");
        if (!line[end] || !tab || tab - line != SH_MB_HASH_HEX) { ok = 0; break; }
        line[end] = *tab = 0;
        if (strspn(line, "0123456789abcdef") != SH_MB_HASH_HEX || !sh_mb_check_source(tab + 1, NULL) ||
            !extract_stock(call, tab + 1, line, line)) { ok = 0; break; }
    }
    if (ferror(requests)) ok = 0;
    fclose(requests);
    return ok;
}

static int write_unit(const char *out, const sh_mb_bundle *bundle, const sh_unit *unit)
{
    char *path = sh_textf("%s\\units\\%s.json", out, unit->hash);
    int ok = write_file(path, unit->manifest, unit->manifest_len);
    free(path);
    if (!ok) return 0;
    path = sh_textf("%s\\units\\%s.keep.txt", out, unit->hash);
    FILE *keep = open_file(path, L"wb");
    free(path);
    if (!keep) return 0;
    for (size_t i = 0; ok && i < bundle->file_count; i++) {
        if (unit->keep[i])
            ok = fprintf(keep, "%s\t%s\t%llu\t%s\n", bundle->files[i].stock ? "pointer" : "file", bundle->files[i].path,
                         bundle->files[i].size, unit->from[i] >= 0 ? bundle->files[unit->from[i]].path : "(seed)") >= 0;
    }
    return fclose(keep) == 0 && ok;
}

static int run_cli(slice_call *call, int argc, char **argv)
{
    const char *mod = NULL, *out = NULL, *doom = NULL, *names = NULL;
    int compose = 0, loaded = 0, bad = 0, k, n = 0;
    const char *stock_sha = NULL, *stock_source = NULL, *separator = ",";
    char *list = NULL, *ctxp = NULL, *name, *cause = NULL;
    sh_mb_bundle b = {0};
    sh_unit_env env;
    if (argc > 1 && !strncmp(argv[1], "verify=", 7)) {
        size_t len;
        unsigned char *text = read_work_file(call, "original.json", &len);
        int valid = text && sh_mb_verify_earlier_assets_text((const char *)text, len, argv[1] + 7);
        free(text);
        return !valid;
    }
    for (k = 1; k < argc; k++) {
        if (!strncmp(argv[k], "mod=", 4)) mod = argv[k] + 4;
        else if (!strncmp(argv[k], "out=", 4)) out = argv[k] + 4;
        else if (!strncmp(argv[k], "doom=", 5)) doom = argv[k] + 5;
        else if (!strncmp(argv[k], "names=", 6)) names = argv[k] + 6;
        else if (!strcmp(argv[k], "load=1")) loaded = 1;
        else if (!strncmp(argv[k], "stock=", 6)) stock_sha = argv[k] + 6;
        else if (!strncmp(argv[k], "source=", 7)) stock_source = argv[k] + 7;
        else if (!strcmp(argv[k], "compose=1")) compose = 1;
    }
    const char *mod_name = mod, *out_name = out;
    if (mod && !(mod = call->mod = work_path(call, mod))) return 1;
    if (out && !(out = call->out = work_path(call, out))) return 1;
    if (doom && !(doom = call->doom = work_path(call, doom))) return 1;
    if (doom && argc > 1 && !strcmp(argv[1], "classify=1")) {
        FILE *f = open_requests(call);
        char request[4096];
        if (!f) return 1;
        sh_modstock_set_install(doom);
        int ok = 1;
        while (fgets(request, sizeof request, f)) {
            size_t len = strcspn(request, "\r\n");
            if (!len || !request[len]) { ok = 0; break; }
            request[len] = 0;
            int found = stock_exists(NULL, request);
            if (found < 0) { ok = 0; break; }
            fprintf(call->messages, "%d\t%s\n", found, request);
        }
        if (ferror(f)) ok = 0;
        fclose(f);
        return !ok;
    }
    if (doom && argc > 1 && !strcmp(argv[1], "stocks=1")) {
        sh_modstock_set_install(doom);
        return !extract_stock_list(call);
    }
    if (doom && names && argc > 1 && !strcmp(argv[1], "closure=1")) {
        /* The stock closure of each name, as a placed DOOM name gets it (sh_mb_stock_closure): one line per pointer. */
        sh_modstock_set_install(doom);
        sh_modstock_register();
        if (!strcmp(names, "@lines")) {
            list = (char *)read_work_file(call, "roots.txt", NULL);
            separator = "\r\n";
        } else list = _strdup(names);
        if (!list) return 1;
        for (name = strtok_s(list, separator, &ctxp); name; name = strtok_s(NULL, separator, &ctxp)) {
            sh_mb_stock_ptr *ptrs = NULL;
            size_t count = 0, i;
            char *why = NULL;
            if (!sh_mb_stock_closure(name, &ptrs, &count, &why)) {
                fprintf(call->messages, "closure %s\tFAILED\t%s\n", name, why ? why : "?");
                free(why);
                bad = 1;
                continue;
            }
            fprintf(call->messages, "closure %s\t%zu\n", name, count);
            for (i = 0; i < count; i++)
                fprintf(call->messages, "pointer %s\t%s\t%llu\n", ptrs[i].path, ptrs[i].source, ptrs[i].size);
            sh_mb_stock_ptrs_free(ptrs, count);
            if (out && count) {
                /* The unit and its composition (modcache.c sh_cache_stock_unit, mc_compose): a pointer the
                 * composition's own build refuses is a file the game never serves. */
                sh_unit u;
                sh_mb_bundle c;
                const char *m[1];
                size_t len[1];
                char *path = sh_textf("%s\\%d-stock", out, n++);
                why = NULL;
                if (!make_directory(out) || !path || !sh_unit_stock(name, &u, &why)) {
                    fprintf(call->messages, "compose %s\tFAILED\t%s\n", name, why ? why : "no unit");
                    bad = 1;
                } else {
                    m[0] = u.manifest;
                    len[0] = u.manifest_len;
                    free(why);
                    why = NULL;
                    if (!sh_unit_compose(m, len, 1, no_source, NULL, "zzstock0", "DOOM campaign content", &g_resolver, path, &c,
                                         &why)) {
                        display_path(why, out, out_name);
                        fprintf(call->messages, "compose %s\tFAILED\t%s\n", name, why ? why : "?");
                        bad = 1;
                    } else {
                        fprintf(call->messages, "compose %s\t%zu\n", name, c.file_count);
                        sh_mb_free(&c);
                    }
                    sh_unit_free(&u);
                }
                free(why);
                free(path);
            }
        }
        free(list);
        return bad;
    }
    if (doom && stock_sha && stock_source) {
        sh_modstock_set_install(doom);
        return !extract_stock(call, stock_source, stock_sha, "stock.bin");
    }
    if (!mod || !out || !doom || !names) {
        fprintf(call->errors, "usage: unit_cli mod=<folder> out=<folder> doom=<install root> names=<a,b,...> [compose=1]\n");
        return 2;
    }
    sh_modstock_set_install(doom);
    sh_modstock_register();
    sh_mb_set_script_check(sh_script_compile_check);
    sh_mb_set_look_compiler(sh_look_compile_notes);
    sh_mb_set_sdk_compiler(sh_sdk_build_compile);
    char *units = sh_textf("%s\\units", out);
    int ready = units && make_directory(out) && make_directory(units);
    free(units);
    if (!ready) { fprintf(call->errors, "cannot create the unit output under %s\n", out_name); return 1; }
    if (!(loaded ? sh_mb_load_folder(mod, &b) && b.validated : sh_mb_build(mod, NULL, &g_resolver, &b))) {
        display_path(b.first_cause, mod, mod_name);
        fprintf(call->errors, "the mod does not build: %s\n", sh_mb_first_cause(&b));
        bad = 1;
        goto done;
    }
    if (!loaded && !sh_mb_write(&b, mod, &cause)) {
        fprintf(call->errors, "not written: %s\n", cause ? cause : "?");
        bad = 1;
        goto done;
    }
    fprintf(call->messages, "build %s\t%s\t%zu files\t%llu bytes\tspelled %s\n", b.id, b.hash, b.file_count, b.total_size,
           b.spelled[0] ? b.spelled : "-");
    if (sh_mb_placeable(&b)) fprintf(call->messages, "placeable\n");
    memset(&env, 0, sizeof env);
    loaded_sdk sdk = { mod, &b, 0 };
    env.game = game;
    env.game_context = loaded ? &sdk : NULL;
    if (!strcmp(names, "@objects")) {
        /* Every object a map can place of this mod: the walk's root types (modunit.c uw_root_file) that the mod adds
         * under its namespace (a DOOM entityDef it replaces is a change of the mod, placed as DOOM's own). */
        static const char *const types[] = { "snapModule", "snapEditorEntityDef", "entityDef" };
        size_t i, t, len = 1;
        for (i = 0; i < b.file_count; i++) if (b.files[i].pname) len += strlen(b.files[i].pname) + 1;
        list = (char *)calloc(len, 1);
        for (t = 0; list && t < 3; t++)
            for (i = 0; i < b.file_count; i++) {
                const sh_mb_file *f = &b.files[i];
                if (f->absent || f->cls != SH_MB_CLASS_ADD || !f->pname || !f->ptype || _stricmp(f->ptype, types[t]))
                    continue;
                fprintf(call->messages, "object %s\t%s\n", f->pname, types[t]);
                if (list[0]) strcat_s(list, len, ",");
                strcat_s(list, len, f->pname);
            }
    } else if (!strcmp(names, "@lines")) {
        list = (char *)read_work_file(call, "roots.txt", NULL);
        separator = "\n";
    } else list = _strdup(names);
    if (!list) { bad = 1; goto done; }
    for (name = strtok_s(list, separator, &ctxp); name; name = strtok_s(NULL, separator, &ctxp), n++) {
        sh_unit u;
        char *why = NULL;
        if (!sh_unit_of(&b, mod, name, &env, &u, &why)) {
            fprintf(call->messages, "unit %s\tFAILED\t%s\n", name, why ? why : "?");
            free(why);
            bad = 1;
            continue;
        }
        if (!write_unit(out, &b, &u)) {
            fprintf(call->errors, "cannot write unit %s under %s\n", u.hash, out_name);
            sh_unit_free(&u);
            bad = 1;
            break;
        }
        fprintf(call->messages, "unit %s\t%s\t%d\t%zu\t%llu\t%zu\t%s%s\n", name, u.hash, u.kind, u.files, u.bytes, u.pointers, u.root,
               u.empty ? "\tempty" : "");
        if (compose) {
            const char *m[1];
            size_t len[1];
            src_ctx sc = { mod };
            sh_mb_bundle c;
            m[0] = u.manifest;
            len[0] = u.manifest_len;
            char *path = sh_textf("%s\\%d-unit", out, n);
            if (!path || !sh_unit_compose(m, len, 1, source_of, &sc, b.id, b.name, &g_resolver, path, &c, &why)) {
                display_path(why, out, out_name);
                fprintf(call->messages, "compose %s\tFAILED\t%s\n", name, why ? why : "?");
                bad = 1;
            } else {
                fprintf(call->messages, "compose %s\t%s\\%d-unit\t%zu files\t%llu bytes\n", name, out_name, n,
                       c.file_count, c.total_size);
                sh_mb_free(&c);
            }
            free(why);
            free(path);
        }
        sh_unit_free(&u);
    }
done:
    free(list);
    free(cause);
    sh_mb_free(&b);
    return bad;
}

int sh_unit_run(const char *work, int argc, char **argv, uintptr_t writer)
{
    static SRWLOCK lock = SRWLOCK_INIT;
    slice_call call = {0};
    int status = 1;
    call.work = work;
    if (writer) {
        /* Match the CLI writing to a pipe: stdout flushes in blocks, stderr
         * immediately. In particular a write failure can precede its build line. */
        call.messages = pipe_stream((HANDLE)writer);
        call.errors = pipe_stream((HANDLE)writer);
        if (!call.messages || !call.errors || setvbuf(call.errors, NULL, _IONBF, 0) != 0) goto done;
    } else {
        call.messages = stdout;
        call.errors = stderr;
    }

    /* The offline copy of the backend has one stock resolver and one registry
     * of derived SDK files. Each invocation owns them until teardown. */
    AcquireSRWLockExclusive(&lock);
    status = run_cli(&call, argc, argv);
    sh_unit_forget();
    sh_sdk_logic_node_registry_reset();
    sh_modprog_reset();
    sh_modstock_reset();
    sh_mb_set_stock_ops(NULL);
    sh_mb_set_script_check(NULL);
    sh_mb_set_look_compiler(NULL);
    sh_mb_set_sdk_compiler(NULL);
    ReleaseSRWLockExclusive(&lock);

done:
    free(call.mod);
    free(call.out);
    free(call.doom);
    if (writer) {
        if (call.messages && fclose(call.messages) != 0) status = 1;
        if (call.errors && fclose(call.errors) != 0) status = 1;
    }
    return status;
}
