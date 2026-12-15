/* modcache_test.c -- the map content cache (modcache.h) and the publishing key (modkey.h): composition, hard links,
 * stand-ins and notices for absent objects, the sweep, the one row shape and unit format read, and the key's
 * signature, claim secrets and file.
 *
 *   modcache_test.exe
 */
#include "mod_store_stub.h"   /* Winsock before windows.h */
#include "cache_paths.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "modauthor.h"
#include "modbundle.h"
#include "modunit.h"
#include "modmanifest.h"
#include "modserve.h"
#include "grid_room.h"
#include "modcache.h"
#include "mp_json.h"
#include "decl_tree.h"
#include "modkey.h"
#include "saved_map_fixture.h"
#include "mod_test_util.h"
#include "modzip.h"
#include "modnet.h"

#define SALT  "pk7salt1"
#define SALT2 "qw3erty1"

static int failures;
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); failures++; } } while (0)

/* Serving-layer doubles that modmanifest.c links. */
static sh_modmanifest_list g_current_rows;
int sh_modserve_active(void) { return 1; }
static const char *g_refused_placed, *g_refuse_on_parse;
int modserve_activate_bundles(const char *const *bundle_hashes, int count)
{
    (void)bundle_hashes;
    if (count && g_refuse_on_parse) g_refused_placed = g_refuse_on_parse;
    return 0;
}
void sh_modserve_bundle_ref_free(sh_modserve_bundle_ref *ref) { (void)ref; }
/* A local row's folder that is here but cannot be used (modserve.h): none here. */
static int g_salt_installed;
int sh_modserve_salt_installed(const char *salt) { (void)salt; return g_salt_installed; }
int sh_modserve_refusal_version(void) { return g_refused_placed != NULL; }
int sh_modserve_root_lacks(const char *salt, const char *name)
{ (void)salt; return g_refused_placed && !strcmp(name, g_refused_placed) ? SH_MODMANIFEST_LOCAL_REFUSED : 0; }
int sh_modserve_row_build(const sh_modmanifest_row *row, sh_modserve_bundle_ref *out)
{
    (void)row;
    if (out) { memset(out, 0, sizeof *out); if (g_refused_placed || g_refuse_on_parse) out->place = ""; }
    return g_refused_placed != NULL || g_refuse_on_parse != NULL;
}
size_t modserve_bundles_for_names_visit(const char *const *names, size_t count, sh_modserve_closure_fn visit, void *context)
{ (void)names; (void)count; (void)visit; (void)context; return 0; }
int sh_modserve_scope_set_choices(const char *const *slots, const char *const *keys, int n, int recompute)
{ (void)slots; (void)keys; (void)n; (void)recompute; return 0; }
int sh_modserve_spawn_pins(void (*fn)(void *context, const char *salt, const char *slot), void *context)
{ (void)fn; (void)context; return 0; }

static int game_exists(void *ctx, const char *request) { (void)ctx; return strstr(request, "mods/") ? 0 : 1; }
static const sh_mb_resolver g_game = { game_exists, NULL };

typedef struct publish_probe {
    char folder[MAX_PATH * 2], child[MAX_PATH * 3];
    HANDLE held, together, prepared, resume;
    volatile LONG arrivals, timed_out;
} publish_probe;

static publish_probe *watch_publish;

void backend_log(const char *message)
{
    const char *prefix = "MODS: content: prepared ";
    publish_probe *p = watch_publish;
    if (!p || strncmp(message, prefix, strlen(prefix))) return;
    if (p->prepared) {
        if (InterlockedIncrement(&p->arrivals) == 1) {
            SetEvent(p->prepared);
            if (WaitForSingleObject(p->resume, 10000) != WAIT_OBJECT_0) InterlockedExchange(&p->timed_out, 1);
        }
    } else if (p->together) {
        if (InterlockedIncrement(&p->arrivals) == 2) SetEvent(p->together);
        if (WaitForSingleObject(p->together, 10000) != WAIT_OBJECT_0) InterlockedExchange(&p->timed_out, 1);
    } else {
        /* the view the line names, held open while its sidecar is put in place */
        snprintf(p->child, sizeof p->child, "%s\\%s", p->folder, message + strlen(prefix));
        p->held = CreateFileA(p->child, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    }
}

static DWORD WINAPI compose_thread(void *hash)
{
    return (DWORD)sh_cache_compose_now((const char *)hash, SH_CACHE_ABSENT_OFFLINE, NULL);
}

static DWORD WINAPI metadata_thread(void *rows)
{
    sh_cache_published_probe(1);
    sh_cache_on_load((const sh_modmanifest_list *)rows, NULL, 0);
    sh_cache_published_probe(0);
    return 0;
}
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
{ (void)file; (void)entry; (void)text; (void)len; (void)line; (void)what; (void)todo; return 1; }

/* Fixtures: modunit_test.c's pack. */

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

static void add_object(const char *folder, const char *n, size_t pad, unsigned seed)
{
    char rel[MAX_PATH], text[1024], spell[128];
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "entities\\%s.decl", n);
    _snprintf_s(text, sizeof text, _TRUNCATE,
                "{\n\tinherit = \"snapmaps/props/crate\";\n\tedit = {\n\t\trenderModelInfo = {\n"
                "\t\t\tmodel = \"mods/" SALT "/models/%s.lwo\";\n\t\t}\n\t}\n}\n", n);
    mt_write(folder, rel, text);
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "meshes\\models\\%s.bmodel", n);
    _snprintf_s(spell, sizeof spell, _TRUNCATE, "mods/" SALT "/%s_skin", n);
    put_binary(folder, rel, spell, pad, seed);
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "materials\\%s_skin.decl", n);
    _snprintf_s(text, sizeof text, _TRUNCATE, "{\ndiffusemap\t\"mods/" SALT "/%s_d.tga\"\n}\n", n);
    mt_write(folder, rel, text);
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "images\\%s_d.bimage", n);
    put_binary(folder, rel, NULL, pad, seed + 2);
    /* the shared gore kit: one file both objects' materials name */
    mt_write(folder, "images\\shared_gore.bimage", "gore gore gore gore gore");
}

static void write_pack(const char *folder)
{
    mt_write(folder, "mod.json",
             "{\n  \"name\": \"Crates and barrels\",\n"
             "  \"strings\": { \"en\": { \"crate_name\": \"Crate\", \"barrel_name\": \"Barrel\" } }\n}\n");
    add_object(folder, "crate", 200, 1);
    add_object(folder, "barrel", 3000, 5);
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

static int unit(const sh_mb_bundle *b, const char *folder, const char *name, sh_unit *u)
{
    sh_unit_env env;
    char *why = NULL;
    int ok;
    memset(&env, 0, sizeof env);
    env.game = game_where;
    ok = sh_unit_of(b, folder, name, &env, u, &why);
    if (!ok) { fprintf(stderr, "unit %s: %s\n", name, why ? why : "?"); failures++; }
    free(why);
    return ok;
}

/* What a download brings: the unit's manifest and every file (from the author's folder) into the cache. */
static void download(const sh_unit *u, const sh_mb_bundle *b, const char *folder, int files)
{
    size_t i;
    CHECK(sh_cache_put_manifest(u->hash, u->manifest, u->manifest_len));
    for (i = 0; files && i < b->file_count; i++) {
        char from[MAX_PATH * 2], tmp[MAX_PATH * 2], *p;
        if (!u->keep[i] || b->files[i].stock || b->files[i].absent) continue;
        _snprintf_s(from, sizeof from, _TRUNCATE, "%s\\%s", folder, b->files[i].path);
        for (p = from; *p; p++) if (*p == '/') *p = '\\';
        _snprintf_s(tmp, sizeof tmp, _TRUNCATE, "%s.dl", from);
        CHECK(CopyFileA(from, tmp, FALSE));
        CHECK(sh_cache_put_blob(tmp, b->files[i].blob, b->files[i].size));
    }
}

static void row_of(sh_modmanifest_row *r, const char *salt, const sh_unit *const *units, size_t n)
{
    const char *roots[8], *hashes[8];
    size_t i;
    memset(r, 0, sizeof *r);
    strcpy_s(r->salt, sizeof r->salt, salt);
    for (i = 0; i < n; i++) { roots[i] = units[i]->root; hashes[i] = units[i]->hash; }
    CHECK(sh_modmanifest_row_pin(r, roots, hashes, n));
    CHECK(sh_modmanifest_row_set_name(r, "Crates and barrels"));
}

static void load_rows(sh_modmanifest_row *rows, size_t n, const char *const *placed, size_t nplaced)
{
    sh_modmanifest_list list;
    size_t i;
    memset(&list, 0, sizeof list);
    for (i = 0; i < n; i++) CHECK(sh_modmanifest_list_add(&list, &rows[i]));
    sh_cache_on_load(&list, (char *const *)placed, nplaced);
    sh_modmanifest_list_free(&list);
}

static size_t count_files(const char *dir)
{
    char pattern[MAX_PATH * 2];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    size_t n = 0;
    _snprintf_s(pattern, sizeof pattern, _TRUNCATE, "%s\\*", dir);
    h = FindFirstFileA(pattern, &fd);
    while (h != INVALID_HANDLE_VALUE) {
        if (strcmp(fd.cFileName, ".") && strcmp(fd.cFileName, "..")) {
            char sub[MAX_PATH * 2];
            _snprintf_s(sub, sizeof sub, _TRUNCATE, "%s\\%s", dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) n += count_files(sub);
            else n++;
        }
        if (!FindNextFileA(h, &fd)) { FindClose(h); h = INVALID_HANDLE_VALUE; }
    }
    return n;
}

/* The folders directly under `dir` whose name holds `part`. */
static int count_dirs_like(const char *dir, const char *part)
{
    WIN32_FIND_DATAA fd;
    char pattern[MAX_PATH * 3];
    HANDLE h;
    int n = 0;
    _snprintf_s(pattern, sizeof pattern, _TRUNCATE, "%s\\*", dir);
    h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && strstr(fd.cFileName, part)) n++;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return n;
}

static DWORD links_of(const char *path)
{
    BY_HANDLE_FILE_INFORMATION info;
    HANDLE h = CreateFileA(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    DWORD n = 0;
    if (h == INVALID_HANDLE_VALUE) return 0;
    if (GetFileInformationByHandle(h, &info)) n = info.nNumberOfLinks;
    CloseHandle(h);
    return n;
}

static void write_file(const char *path, const char *bytes, size_t len)
{
    FILE *f = NULL;
    if (!fopen_s(&f, path, "wb") && f) { fwrite(bytes, 1, len, f); fclose(f); }
}

static char *read_text(const char *path)
{
    size_t len = 0;
    return (char *)sh_mb_read_file(path, 1u << 24, &len);
}

/* A local save slot as the game writes it: <saves>\<profile>\SNAPMAPS<id>\map.decl (a 4-byte checksum, then zlib of
 * the map's JSON, written here as stored DEFLATE blocks) and game.details naming its cloud item. `text` NULL writes
 * a map.decl that does not decode. */
static void write_slot(const char *saves, const char *id, const char *item, const char *text, size_t len)
{
    char dir[MAX_PATH * 2], path[MAX_PATH * 2];
    unsigned char *z;
    size_t at = 0, off = 0;
    unsigned long a = 1, bsum = 0;
    FILE *f = NULL;
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\76561198000000001", saves);
    CreateDirectoryA(saves, NULL);
    CreateDirectoryA(dir, NULL);
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\76561198000000001\\SNAPMAPS%s", saves, id);
    CreateDirectoryA(dir, NULL);
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\game.details", dir);
    if (!fopen_s(&f, path, "wb") && f) { fprintf(f, "checksum=1\nitemId=%s\nmetadata={\"name\":\"t\"}\nmodified=0\n", item); fclose(f); }
    z = (unsigned char *)malloc(4 + 2 + len + (len / 65535 + 1) * 5 + 4 + 16);
    if (!z) return;
    memset(z, 0, 4);
    at = 4;
    z[at++] = 0x78;
    z[at++] = text ? 0x01 : 0x02;   /* a header the reader refuses: the slot does not decode */
    do {
        size_t n = len - off > 65535 ? 65535 : len - off;
        z[at++] = (unsigned char)(off + n == len ? 1 : 0);
        z[at++] = (unsigned char)(n & 0xff); z[at++] = (unsigned char)(n >> 8);
        z[at++] = (unsigned char)(~n & 0xff); z[at++] = (unsigned char)((~n >> 8) & 0xff);
        if (text) memcpy(z + at, text + off, n);
        at += n;
        off += n;
    } while (off < len);
    for (off = 0; text && off < len; off++) { a = (a + (unsigned char)text[off]) % 65521; bsum = (bsum + a) % 65521; }
    a |= bsum << 16;
    z[at++] = (unsigned char)(a >> 24); z[at++] = (unsigned char)(a >> 16); z[at++] = (unsigned char)(a >> 8); z[at++] = (unsigned char)a;
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\map.decl", dir);
    if (!fopen_s(&f, path, "wb") && f) { fwrite(z, 1, at, f); fclose(f); }
    free(z);
}

static void test_pointer_sources(void)
{
    printf("-- a unit's pointers into the product's container are not checked against DOOM's files\n");
    CHECK(sh_cache_pointer_checked("snap_gameresources") == 1);
    CHECK(sh_cache_pointer_checked("gameresources") == 1);
    CHECK(sh_cache_pointer_checked("snapmapplus") == 0);   /* what the walker writes (modprog.h) */
    CHECK(sh_cache_pointer_checked("product") == 0);
}

static void test_net_retry(void)
{
    printf("-- a unit file stopped by the network is tried again, four times, the pause doubling\n");
    CHECK(sh_cache_net_retry_ms(MODNET_E_NET, 0) == 250);   /* winhttp 12030: the connection reset */
    CHECK(sh_cache_net_retry_ms(MODNET_E_NET, 3) == 2000);
    CHECK(sh_cache_net_retry_ms(MODNET_E_NET, 4) == -1);    /* the tries are spent */
    CHECK(sh_cache_net_retry_ms(MODNET_E_TIMEOUT, 1) == 500);
    CHECK(sh_cache_net_retry_ms(MODNET_E_RATE, 0) == 250);
    CHECK(sh_cache_net_retry_ms(MODNET_E_UNAVAILABLE, 2) == 1000);
    CHECK(sh_cache_net_retry_ms(MODNET_E_PROTOCOL, 0) == 250);   /* truncated stream: up to 3 retries */
    CHECK(sh_cache_net_retry_ms(MODNET_E_PROTOCOL, 1) == 500);
    CHECK(sh_cache_net_retry_ms(MODNET_E_PROTOCOL, 2) == 1000);
    CHECK(sh_cache_net_retry_ms(MODNET_E_PROTOCOL, 3) == -1);
    CHECK(sh_cache_net_retry_ms(MODNET_E_NOT_FOUND, 0) == -1);   /* an answer, not a failure */
    CHECK(sh_cache_net_retry_ms(MODNET_E_BLOCKED, 0) == -1);
    CHECK(sh_cache_net_retry_ms(MODNET_E_CANCELLED, 0) == -1);   /* the player said no */
    CHECK(sh_cache_net_retry_ms(MODNET_OK, 0) == -1);
}

static void test_composition_hash(void)
{
    const char *a[] = { "1111111111111111111111111111111111111111111111111111111111111111",
                        "2222222222222222222222222222222222222222222222222222222222222222" };
    const char *b[] = { a[1], a[0], a[1] };
    char x[65], y[65], z[65];
    CHECK(sh_modmanifest_composition_hash(SALT, a, 2, x));
    CHECK(sh_modmanifest_composition_hash(SALT, b, 3, y));
    CHECK(sh_modmanifest_composition_hash(SALT2, a, 2, z));
    CHECK(!strcmp(x, y));           /* order and repeats do not matter */
    CHECK(strcmp(x, z) != 0);       /* the namespace does */
}

static void test_rows(void)
{
    const char *roots[] = { "entities/crate", "asset/materials/rock", SH_UNIT_ROOT_SUPPORT };
    const char *units[] = { "1111111111111111111111111111111111111111111111111111111111111111",
                            "2222222222222222222222222222222222222222222222222222222222222222",
                            "4444444444444444444444444444444444444444444444444444444444444444" };
    sh_modmanifest_row r, back, local;
    char *v, err[128];
    size_t len = 0;
    memset(&r, 0, sizeof r);
    strcpy_s(r.salt, sizeof r.salt, SALT);
    CHECK(sh_modmanifest_row_pin(&r, roots, units, 3));
    CHECK(sh_modmanifest_row_set_name(&r, "Eternal Demons"));
    r.size = 42;
    v = sh_modmanifest_format_value(&r, &len);
    CHECK(v && !strcmp(v, "{\"mod\":\"" SALT "\",\"name\":\"Eternal Demons\",\"size\":42,\"units\":{\"entities/crate\":\""
                          "1111111111111111111111111111111111111111111111111111111111111111\",\"asset/materials/rock\":\""
                          "2222222222222222222222222222222222222222222222222222222222222222\",\"support\":\""
                          "4444444444444444444444444444444444444444444444444444444444444444\"}}"));
    CHECK(v && sh_modmanifest_parse_value(v, len, &back, err, sizeof err));
    /* It places an object: the mod's support unit came with the pin, and the map did not turn its rule on. */
    CHECK(back.pinned && back.unit_count == 3 && !strcmp(back.build, r.build) && !back.uses_map);
    free(v);
    sh_modmanifest_row_free(&back);
    /* A map that did choose it says so beside the units, and reads back the same. */
    r.uses_map = 1;
    v = sh_modmanifest_format_value(&r, &len);
    CHECK(v && strstr(v, "4444444444444444444444444444444444444444444444444444444444444444\"},\"roots\":[\"map\"]}"));
    CHECK(v && sh_modmanifest_parse_value(v, len, &back, err, sizeof err) && back.pinned && back.uses_map &&
          back.unit_count == 3 && back.name_count == 0 && !strcmp(back.build, r.build));
    free(v);
    sh_modmanifest_row_free(&back);
    r.uses_map = 0;
    /* "units" is the one way a row names them: a row with the members an unreleased build wrote is not read. */
    {
        const char *two = "{\"mod\":\"" SALT "\",\"name\":\"Eternal Demons\",\"size\":42,\"objects\":{\"entities/crate\":\""
                          "1111111111111111111111111111111111111111111111111111111111111111\"},\"whole\":\""
                          "4444444444444444444444444444444444444444444444444444444444444444\"}";
        CHECK(!sh_modmanifest_parse_value(two, strlen(two), &back, err, sizeof err) && strstr(err, "\"objects\""));
    }
    /* A local row names no unit. */
    memset(&local, 0, sizeof local);
    strcpy_s(local.salt, sizeof local.salt, SALT);
    strcpy_s(local.build, sizeof local.build, "3333333333333333333333333333333333333333333333333333333333333333");
    CHECK(sh_modmanifest_row_add_name(&local, "mods/" SALT "/crate"));
    v = sh_modmanifest_format_value(&local, &len);
    CHECK(v && !strcmp(v, "{\"mod\":\"" SALT "\",\"name\":\"\",\"size\":0,\"local\":true,\"roots\":[\"mods/" SALT "/crate\"]}"));
    CHECK(v && sh_modmanifest_parse_value(v, len, &back, err, sizeof err) && !back.pinned && !back.uses_map &&
          !strcmp(back.build, SH_MODMANIFEST_LOCAL_BUILD));
    free(v);
    sh_modmanifest_row_free(&back);
    /* A format 1 row ("<salt>@<build>") is an earlier shape and is not read. */
    {
        const char *old = "{\"mod\":\"" SALT "@3333333333333333333333333333333333333333333333333333333333333333\",\"name\":\"x\",\"size\":1,\"roots\":[]}";
        CHECK(!sh_modmanifest_parse_value(old, strlen(old), &back, err, sizeof err));
    }
    sh_modmanifest_row_free(&local);
    sh_modmanifest_row_free(&r);
}

static void test_notices(void)
{
    sh_cache_absent one = { "Tyrant", "Eternal Demons", SH_CACHE_ABSENT_REMOVED };
    sh_cache_absent many[] = { { "Tyrant", "Eternal Demons", SH_CACHE_ABSENT_REMOVED },
                               { "Marauder", "Eternal Demons", SH_CACHE_ABSENT_UNREACHABLE },
                               { "Hell Guard", "Hell Guards", SH_CACHE_ABSENT_NOT_IN_STORE } };
    sh_cache_absent five[] = { { "A", "M", SH_CACHE_ABSENT_OFFLINE }, { "B", "M", SH_CACHE_ABSENT_OFFLINE },
                               { "C", "M", SH_CACHE_ABSENT_OFFLINE }, { "D", "M", SH_CACHE_ABSENT_OFFLINE },
                               { "E", "M", SH_CACHE_ABSENT_OFFLINE } };
    char *t;
    int c;
    static const char *const singles[] = {
        "",
        "This map is playing without the Tyrant from Eternal Demons, which is not on this computer. Connect to the internet and open the map again to get it.",
        "This map is playing without the Tyrant from Eternal Demons: the mod store could not be reached. Open the map again later to get it.",
        "This map is playing without the Tyrant from Eternal Demons, which needs a newer Snapmap+; run the Snapmap+ installer to update.",
        "This map is playing without the Tyrant from Eternal Demons, which needs a different version of DOOM's own files.",
        "This map is playing without the Tyrant from Eternal Demons, which is not in the mod store yet.",
        "This map is playing without the Tyrant from Eternal Demons, which was removed from the mod store.",
        "This map is playing without the Tyrant from Eternal Demons, because there is not enough free disk space.",
    };
    for (c = SH_CACHE_ABSENT_OFFLINE; c <= SH_CACHE_ABSENT_DISK; c++) {
        one.cause = c;
        t = sh_cache_notice_text(&one, 1);
        CHECK(t && !strcmp(t, singles[c]));
        if (t && strcmp(t, singles[c])) fprintf(stderr, "  got: %s\n", t);
        free(t);
    }
    /* Several causes: the most actionable cause's sentence names every object (SPEC 8). */
    t = sh_cache_notice_text(many, 3);
    CHECK(t && !strcmp(t, "This map is playing without 3 objects from 2 mods (the Tyrant, the Marauder and the Hell Guard): the mod "
                          "store could not be reached. Open it again later to get them."));
    if (t) printf("  %s\n", t);
    free(t);
    t = sh_cache_notice_text(five, 5);
    CHECK(t && !strcmp(t, "This map is playing without 5 objects from M (the A, the B, the C and 2 more), which are not on this "
                          "computer. Connect to the internet and open the map again to get them."));
    free(t);
    t = sh_cache_object_name("entities/ai/demon/hell_guard");
    CHECK(t && !strcmp(t, "Hell Guard"));
    free(t);
    /* An asset is named by its file. */
    t = sh_cache_object_name("asset/materials/rock_wall");
    CHECK(t && !strcmp(t, "Rock Wall"));
    free(t);
    /* The map root (what a mod gives the whole map) is named by the mod itself, alone and in a list. */
    t = sh_cache_object_name(SH_UNIT_ROOT_MAP);
    CHECK(t && !t[0]);
    free(t);
    {
        sh_cache_absent whole = { "", "Eternal Demons", SH_CACHE_ABSENT_OFFLINE };
        sh_cache_absent mixed[] = { { "", "Eternal Demons", SH_CACHE_ABSENT_OFFLINE },
                                    { "Barrel", "Crates", SH_CACHE_ABSENT_OFFLINE } };
        t = sh_cache_notice_text(&whole, 1);
        CHECK(t && !strcmp(t, "This map is playing without Eternal Demons, which is not on this computer. Connect to the "
                              "internet and open the map again to get it."));
        free(t);
        whole.cause = SH_CACHE_ABSENT_NEWER;
        t = sh_cache_notice_text(&whole, 1);
        CHECK(t && !strstr(t, "its objects") && !strstr(t, "the Eternal") && strstr(t, "without Eternal Demons, which needs"));
        free(t);
        t = sh_cache_objects_subject(&whole, 1);
        CHECK(t && !strcmp(t, "Eternal Demons"));
        free(t);
        t = sh_cache_objects_subject(mixed, 2);
        CHECK(t && !strcmp(t, "2 objects from 2 mods (Eternal Demons and the Barrel)"));
        free(t);
    }
    /* A row with no name is "a mod", never its salt. */
    {
        sh_cache_absent anon[] = { { "Crate", "", SH_CACHE_ABSENT_LOCAL } };
        t = sh_cache_notice_text(anon, 1);
        CHECK(t && !strcmp(t, "This map is playing without the Crate from a mod, which is not on this computer."));
        free(t);
    }
    /* Names too long for the game's dialog give way to the count, never over 250 bytes. */
    {
        static char longname[2][80];
        sh_cache_absent big[3];
        int k;
        for (k = 0; k < 2; k++) { memset(longname[k], 'a' + k, 70); longname[k][70] = 0; }
        for (k = 0; k < 3; k++) { big[k].object = longname[k & 1]; big[k].mod = k < 2 ? "Eternal Demons" : "Hell Guards"; big[k].cause = SH_CACHE_ABSENT_OFFLINE; }
        t = sh_cache_notice_text(big, 3);
        CHECK(t && strlen(t) <= 250 && !strcmp(t, "This map is playing without 3 objects from 2 mods, which are not on this computer. Connect to the "
                                                  "internet and open the map again to get them."));
        free(t);
        big[2].mod = "Eternal Demons";
        t = sh_cache_notice_text(big, 3);
        CHECK(t && strlen(t) <= 250 && strstr(t, "3 objects from Eternal Demons, which are not on this computer.") != NULL);
        free(t);
        /* a mod name that is itself too long: the count alone */
        {
            char huge[260];
            sh_cache_absent two[2];
            memset(huge, 'm', sizeof huge - 1);
            huge[sizeof huge - 1] = 0;
            two[0].object = "A"; two[0].mod = huge; two[0].cause = SH_CACHE_ABSENT_NEWER;
            two[1] = two[0];
            t = sh_cache_notice_text(two, 2);
            CHECK(t && strlen(t) <= 250 && !strcmp(t, "This map is playing without 2 objects, which need a newer Snapmap+; run the Snapmap+ installer to update."));
            free(t);
        }
    }
    /* A 410 on a download is the newer Snapmap+ (S6), not a store that could not be reached (S4). */
    CHECK(sh_cache_net_cause(MODNET_E_RETIRED) == SH_CACHE_ABSENT_NEWER);
    CHECK(sh_cache_net_cause(MODNET_E_UNAVAILABLE) == SH_CACHE_ABSENT_UNREACHABLE);
    CHECK(sh_cache_net_cause(MODNET_E_NOT_FOUND) == SH_CACHE_ABSENT_NOT_IN_STORE);
    CHECK(sh_cache_net_cause(MODNET_E_BLOCKED) == SH_CACHE_ABSENT_REMOVED);
    {
        sh_cache_absent retired = { "Tyrant", "Eternal Demons", 0 };
        retired.cause = sh_cache_net_cause(MODNET_E_RETIRED);
        t = sh_cache_notice_text(&retired, 1);
        CHECK(t && !strcmp(t, "This map is playing without the Tyrant from Eternal Demons, which needs a newer Snapmap+; run the "
                              "Snapmap+ installer to update."));
        free(t);
    }
}

/* The module decls a pinning step reads: the hall only. */
static const char *g_module_decl;
static char *read_module(void *context, const char *request, size_t *len)
{
    char *t;
    (void)context;
    if (!g_module_decl || !strstr(request, "/rooms/hall.decl")) return NULL;
    *len = strlen(g_module_decl);
    if ((t = (char *)malloc(*len + 1)) != NULL) memcpy(t, g_module_decl, *len + 1);
    return t;
}

static void age_path(const char *path);

static void test_cache(const char *top)
{
    char pack[MAX_PATH * 2], mods[MAX_PATH * 2], mods2[MAX_PATH * 2], path[MAX_PATH * 3], chash[65], chash2[65], *t;
    sh_mb_bundle b, back1, back2;
    sh_unit crate, barrel;
    const sh_unit *both[2];
    sh_modmanifest_row rows[2];
    const char *placed[] = { "mods/" SALT "/crate", "mods/" SALT "/barrel" };
    int complete = 0;
    size_t blobs;

    _snprintf_s(pack, sizeof pack, _TRUNCATE, "%s\\author\\crates", top);
    _snprintf_s(mods, sizeof mods, _TRUNCATE, "%s\\player\\mods", top);
    _snprintf_s(mods2, sizeof mods2, _TRUNCATE, "%s\\player2\\mods", top);
    write_pack(pack);
    if (!build(pack, &b)) return;
    if (!unit(&b, pack, "mods/" SALT "/crate", &crate) || !unit(&b, pack, "mods/" SALT "/barrel", &barrel)) { sh_mb_free(&b); return; }
    both[0] = &crate;
    both[1] = &barrel;

    /* A second player: the units downloaded into a clean cache, then composed (no local mod of the namespace). */
    CreateDirectoryA(mods, NULL);
    sh_cache_set_mods_root(mods);
    download(&crate, &b, pack, 1);
    download(&barrel, &b, pack, 1);
    CHECK(sh_cache_unit_state(crate.hash, NULL, NULL, NULL) == 1);
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\player\\cache\\content\\units\\%s.json", top, crate.hash);
    CHECK(mt_exists(path));
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\.content", mods);
    CHECK(GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES);
    row_of(&rows[0], SALT, both, 2);
    strcpy_s(chash, sizeof chash, rows[0].build);
    {
        publish_probe probe = {0};
        probe.held = INVALID_HANDLE_VALUE;
        snprintf(probe.folder, sizeof probe.folder, "%s\\content\\served", mt_cache_dir(mods));
        watch_publish = &probe;
        load_rows(rows, 1, placed, 2);
        watch_publish = NULL;
        CHECK(probe.held != INVALID_HANDLE_VALUE);
        snprintf(path, sizeof path, "%s", mt_view(mods, chash));
        CHECK(path[0] && !_stricmp(probe.child, path));
        if (probe.held != INVALID_HANDLE_VALUE) CloseHandle(probe.held);
    }
    CHECK(sh_cache_composed(chash, &complete) && complete);
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s", mt_composed(mods, chash, "mod.json"));
    CHECK(mt_exists(path));
    {
        /* A composition another version's builder rules wrote names files as that version did, so it is not this
         * version's: the row has nothing composed, and its next load composes it again from its units, as a view
         * of its own. */
        char side[HO_TEXT], first[HO_TEXT], *text, *at;
        size_t n = 0;
        snprintf(first, sizeof first, "%s", mt_view(mods, chash));
        snprintf(side, sizeof side, "%s\\content\\served\\%s.json", mt_cache_dir(mods), chash);
        text = (char *)sh_mb_read_file(side, 1u << 20, &n);
        at = text ? strstr(text, "\"rules\":") : NULL;
        CHECK(at != NULL && atoi(at + 8) == SH_MB_RULES);
        if (at) {
            FILE *f = NULL;
            char *digit;
            for (digit = at + 8; *digit >= '0' && *digit <= '9'; digit++) *digit = digit == at + 8 ? '1' : ' ';
            if (!fopen_s(&f, side, "wb") && f) { fwrite(text, 1, n, f); fclose(f); }
            CHECK(!sh_cache_composed(chash, &complete));
            load_rows(rows, 1, placed, 2);
            CHECK(sh_cache_composed(chash, &complete) && complete);
            snprintf(path, sizeof path, "%s", mt_view(mods, chash));
            CHECK(path[0] && _stricmp(path, first));
        }
        free(text);
    }
    /* A missing object never hides a real sibling. Reopen A after B with the same salt and real unit. */
    {
        sh_modmanifest_row picked[2] = {0};
        const char *gone[] = {"mods/" SALT "/missing_a", "mods/" SALT "/missing_b"};
        const char *roots[] = {crate.root}, *hashes[] = {crate.hash};
        for (int j = 0; j < 2; j++) {
            strcpy_s(picked[j].salt, sizeof picked[j].salt, SALT);
            CHECK(sh_modmanifest_row_add_missing(&picked[j], gone[j]));
            CHECK(sh_modmanifest_row_pin(&picked[j], roots, hashes, 1));
        }
        CHECK(strcmp(picked[0].build, picked[1].build));
        for (int pass = 0; pass < 3; pass++) {
            int j = pass == 1;
            const char *objects[] = {placed[0], gone[j]};
            load_rows(&picked[j], 1, objects, 2);
            CHECK(sh_cache_prepare(picked[j].build, NULL) == 0);
            CHECK(sh_cache_composed(picked[j].build, &complete) && !complete);
            _snprintf_s(path, sizeof path, _TRUNCATE, "%s", mt_composed(mods, picked[j].build, "entities\\crate.decl"));
            t = read_text(path);
            CHECK(t && !strstr(t, "snapmaps/unknown"));
            free(t);
            _snprintf_s(path, sizeof path, _TRUNCATE, "%s", mt_composed(mods, picked[j].build, j ? "entities\\missing_b.decl" : "entities\\missing_a.decl"));
            t = read_text(path);
            CHECK(t && strstr(t, "snapmaps/unknown"));
            free(t);
            _snprintf_s(path, sizeof path, _TRUNCATE, "%s", mt_composed(mods, picked[j].build, j ? "entities\\missing_a.decl" : "entities\\missing_b.decl"));
            CHECK(!mt_exists(path));
            t = sh_cache_take_notice();
            CHECK(t && strstr(t, "author published") && !strstr(t, "Crate"));
            free(t);
        }
        sh_modmanifest_row_free(&picked[0]);
        sh_modmanifest_row_free(&picked[1]);
    }
    /* Every file of the composition is its blob: no second copy on disk, no link, and no folder of files. */
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s", mt_composed(mods, chash, "images\\crate_d.bimage"));
    {
        char files[MAX_PATH * 2], served[MAX_PATH * 2], crate_blob[MAX_PATH * 3];
        _snprintf_s(files, sizeof files, _TRUNCATE, "%s\\content\\files\\", mt_cache_dir(mods));
        CHECK(mt_exists(path) && !_strnicmp(path, files, strlen(files)) && links_of(path) == 1);
        strcpy_s(crate_blob, sizeof crate_blob, path);
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s", mt_composed(mods, chash, "entities\\crate.decl"));
        CHECK(mt_exists(path) && !_strnicmp(path, files, strlen(files)) && _stricmp(path, crate_blob));
        /* under served\ the row has its sidecar and its view, and its folder is empty */
        _snprintf_s(served, sizeof served, _TRUNCATE, "%s\\content\\served\\%s", mt_cache_dir(mods), chash);
        CHECK(mt_exists(served) && count_files(served) == 0);
        _snprintf_s(served, sizeof served, _TRUNCATE, "%s\\content\\served", mt_cache_dir(mods));
        CHECK(count_dirs_like(served, ".tmp-") == 0);
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s", crate_blob);
    }
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\content\\files", mt_cache_dir(mods));
    blobs = count_files(path);
    CHECK(blobs > 0);
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s", mt_composition(mods, chash));
    memset(&back1, 0, sizeof back1);
    CHECK(sh_mb_load_folder(path, &back1) && back1.validated && back1.units_of_count == 2);

    /* Ten maps and two compositions (the crate alone, both objects): one copy of each file however many rows use it. */
    {
        int k;
        row_of(&rows[1], SALT, both, 1);
        strcpy_s(chash2, sizeof chash2, rows[1].build);
        CHECK(strcmp(chash, chash2) != 0);
        {
            publish_probe probe = {0};
            sh_modmanifest_list list = {0};
            HANDLE workers[2];
            DWORD code;
            probe.together = CreateEventA(NULL, TRUE, FALSE, NULL);
            CHECK(probe.together != NULL);
            CHECK(sh_modmanifest_list_add(&list, &rows[1]));
            sh_cache_note_rows(&list, NULL, 0);
            sh_modmanifest_list_free(&list);
            watch_publish = &probe;
            for (k = 0; k < 2; k++) workers[k] = CreateThread(NULL, 0, compose_thread, chash2, 0, NULL);
            for (k = 0; k < 2; k++) {
                CHECK(workers[k] && WaitForSingleObject(workers[k], INFINITE) == WAIT_OBJECT_0);
                CHECK(workers[k] && GetExitCodeThread(workers[k], &code) && code == 1);
                if (workers[k]) CloseHandle(workers[k]);
            }
            watch_publish = NULL;
            CHECK(probe.arrivals == 2 && !probe.timed_out);
            if (probe.together) CloseHandle(probe.together);
        }
        for (k = 0; k < 10; k++) load_rows(rows, 2, placed, 2);
        CHECK(sh_cache_composed(chash2, &complete) && complete);
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\content\\files", mt_cache_dir(mods));
        CHECK(count_files(path) == blobs);
        {
            char first[MAX_PATH * 3];
            _snprintf_s(first, sizeof first, _TRUNCATE, "%s", mt_composed(mods, chash, "images\\crate_d.bimage"));
            _snprintf_s(path, sizeof path, _TRUNCATE, "%s", mt_composed(mods, chash2, "images\\crate_d.bimage"));
            CHECK(!_stricmp(first, path) && links_of(path) == 1);   /* both compositions serve the one blob */
        }
    }

    /* Deterministic: another machine composes the same bytes from the same units. */
    CreateDirectoryA(mods2, NULL);
    sh_cache_set_mods_root(mods2);
    download(&crate, &b, pack, 1);
    download(&barrel, &b, pack, 1);
    /* A published metadata read prepares only the safe palette. The existing launch worker uses the cached
     * files without a request, and the ordinary resume gets the exact complete build. */
    sh_cache_published_probe(1);
    load_rows(rows, 1, placed, 2);
    sh_cache_published_probe(0);
    CHECK(sh_cache_composed(chash, &complete) && !complete);
    CHECK(sh_cache_prepare(chash, NULL) == 0 && sh_cache_composed(chash, &complete) && complete);
    load_rows(rows, 1, placed, 2);
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s", mt_composition(mods2, chash));
    memset(&back2, 0, sizeof back2);
    CHECK(sh_mb_load_folder(path, &back2) && !strcmp(back1.hash, back2.hash));
    sh_mb_free(&back1);
    sh_mb_free(&back2);

    /* An absent object: a stand-in and one notice; the map's own row is kept. Then it arrives: composed in full. */
    {
        char mods3[MAX_PATH * 2];
        _snprintf_s(mods3, sizeof mods3, _TRUNCATE, "%s\\player3\\mods", top);
        CreateDirectoryA(mods3, NULL);
        sh_cache_set_mods_root(mods3);
        download(&crate, &b, pack, 1);
        {
            publish_probe probe = {0};
            sh_modmanifest_list list = {0};
            probe.prepared = CreateEventA(NULL, TRUE, FALSE, NULL);
            probe.resume = CreateEventA(NULL, TRUE, FALSE, NULL);
            CHECK(sh_modmanifest_list_add(&list, &rows[0]));
            watch_publish = &probe;
            HANDLE worker = CreateThread(NULL, 0, metadata_thread, &list, 0, NULL);
            CHECK(worker && WaitForSingleObject(probe.prepared, 10000) == WAIT_OBJECT_0);
            CHECK(sh_cache_compose_now(chash, SH_CACHE_ABSENT_OFFLINE, NULL));
            SetEvent(probe.resume);
            if (worker) { WaitForSingleObject(worker, INFINITE); CloseHandle(worker); }
            watch_publish = NULL;
            CloseHandle(probe.prepared);
            CloseHandle(probe.resume);
            CHECK(probe.arrivals == 2 && !probe.timed_out);
            sh_modmanifest_list_free(&list);
            snprintf(path, sizeof path, "%s", mt_composed(mods3, chash, "entities\\crate.decl"));
            t = read_text(path);
            CHECK(t && strstr(t, "renderModelInfo"));
            free(t);
        }
        (void)sh_cache_take_notice();
        load_rows(rows, 1, placed, 2);
        CHECK(sh_cache_composed(chash, &complete) && !complete);
        {
            /* the causes of what stands in: a host waits only while someone could get it, so not asked, S2 */
            unsigned mask = 0;
            CHECK(sh_cache_absent_causes(chash, &mask) && mask == (1u << SH_CACHE_ABSENT_OFFLINE));
            CHECK(!sh_cache_absent_causes("0000000000000000000000000000000000000000000000000000000000000000", &mask) &&
                  !mask);
        }
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s", mt_composed(mods3, chash, "entities\\barrel.decl"));
        t = read_text(path);
        CHECK(t && strstr(t, "snapmaps/unknown"));
        free(t);
        t = sh_cache_take_notice();
        CHECK(t && !strcmp(t, "This map is playing without the Barrel from Crates and barrels, which is not on this computer. "
                              "Connect to the internet and open the map again to get it."));
        if (t) printf("  %s\n", t);
        free(t);
        CHECK(!sh_cache_take_notice());   /* once */
        /* The load after a fetch says the fetch's answer, not "not on this computer": the store could not be reached,
         * the composition records it, and the load that asks nothing repeats it. */
        {
            modnet_io io;
            memset(&io, 0, sizeof io);
            CHECK(modnet_set_base_url("http://127.0.0.1:9/"));
            CHECK(sh_cache_prepare(chash, &io) == 0);
            CHECK(modnet_set_base_url(NULL));
            t = sh_cache_take_notice();
            CHECK(t && strstr(t, "the mod store could not be reached"));
            free(t);
            load_rows(rows, 1, placed, 2);
            t = sh_cache_take_notice();
            CHECK(t && strstr(t, "the mod store could not be reached") && !strstr(t, "not on this computer"));
            free(t);
            {
                unsigned mask = 0;
                CHECK(sh_cache_absent_causes(chash, &mask) && mask == (1u << SH_CACHE_ABSENT_UNREACHABLE));   /* S4 */
            }
            /* No name resolves (this computer is not connected): S2, not S4. */
            CHECK(modnet_set_base_url("https://snapmapplus-offline-test.invalid/"));
            CHECK(sh_cache_prepare(chash, &io) == 0);
            CHECK(modnet_set_base_url(NULL));
            t = sh_cache_take_notice();
            CHECK(t && strstr(t, "which is not on this computer. Connect to the internet"));
            free(t);
        }
        download(&barrel, &b, pack, 1);
        {
            char side[MAX_PATH * 3], *why = NULL;
            HANDLE held;
            _snprintf_s(side, sizeof side, _TRUNCATE, "%s\\content\\served\\%s.json", mt_cache_dir(mods3), chash);
            held = CreateFileA(side, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
            CHECK(held != INVALID_HANDLE_VALUE);
            CHECK(!sh_cache_compose_now(chash, SH_CACHE_ABSENT_OFFLINE, &why));
            free(why);
            t = read_text(path);
            CHECK(t && strstr(t, "snapmaps/unknown"));
            free(t);
            if (held != INVALID_HANDLE_VALUE) CloseHandle(held);
        }
        HANDLE old_child = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        CHECK(old_child != INVALID_HANDLE_VALUE);
        load_rows(rows, 1, placed, 2);
        CHECK(sh_cache_composed(chash, &complete) && complete);
        t = read_text(path);
        CHECK(t && strstr(t, "snapmaps/unknown"));
        free(t);
        if (old_child != INVALID_HANDLE_VALUE) CloseHandle(old_child);
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s", mt_composed(mods3, chash, "entities\\barrel.decl"));
        {
            unsigned mask = 7;
            CHECK(sh_cache_absent_causes(chash, &mask) && mask == 0);   /* whole: nothing stands in */
        }
        t = read_text(path);
        CHECK(t && !strstr(t, "snapmaps/unknown") && strstr(t, "renderModelInfo"));
        free(t);
        CHECK(!sh_cache_take_notice());
    }

    /* The stand-ins keep what the map saved of each placed entity: its definition keeps the class, and a palette row
     * with the map's slot counts inherits DOOM's row of that class (or the class's row with the counts written over
     * it), so the validator finds the entity and the map loads. */
    {
        char mods5[MAX_PATH * 2];
        static const char map[] =
            "{\"entities\":["
            "{\"entityDef\":{\"className\":\"idInteractable\",\"inherit\":\"mods/" SALT "/barrel\"},\"uniqueId\":0},"
            "{\"entityDef\":{\"className\":\"idPlaceableSnapAIEncounter\",\"inherit\":\"mods/" SALT "/demons/lamp\"},\"uniqueId\":1},"
            "{\"entityDef\":{\"className\":\"idPlaceableSnapAIEncounter\",\"inherit\":\"mods/" SALT "/demons/lamp2\"},\"uniqueId\":2},"
            "{\"entityDef\":{\"className\":\"idEntity\",\"inherit\":\"mods/" SALT "/plain\"},\"uniqueId\":3},"
            "{\"entityDef\":{\"className\":\"bad\\\"class\",\"inherit\":\"mods/" SALT "/odd\"},\"uniqueId\":4},"
            "{\"entityDef\":{\"className\":\"idAI2\",\"inherit\":\"mods/" SALT "/actors/borrowed\"},\"uniqueId\":5}],"
            "\"references\":{\"entityEntRefs\":{\"keyValues\":[0,1,1,3,3,3,3],\"values\":[5,0,0]},"
            "\"entityVarRefs\":{\"keyValues\":[0,4,4,4,4,4,4],\"values\":[1,2,3,4]}}}";
        sh_modmanifest_list list;
        _snprintf_s(mods5, sizeof mods5, _TRUNCATE, "%s\\player5\\mods", top);
        CreateDirectoryA(mods5, NULL);
        sh_cache_set_mods_root(mods5);
        download(&crate, &b, pack, 1);
        (void)sh_cache_take_notice();
        memset(&list, 0, sizeof list);
        CHECK(sh_modmanifest_list_add(&list, &rows[0]));
        sh_modmanifest_set_content(sh_cache_on_load);
        sh_modmanifest_content_for(map, sizeof map - 1, &list);
        sh_modmanifest_set_content(NULL);
        sh_modmanifest_list_free(&list);
        CHECK(sh_cache_composed(chash, &complete) && !complete);
        CHECK(!sh_modmanifest_content_text(NULL));   /* only inside the step */

        _snprintf_s(path, sizeof path, _TRUNCATE, "%s", mt_composed(mods5, chash, "entities\\barrel.decl"));
        t = read_text(path);
        CHECK(t && strstr(t, "inherit = \"snapmaps/unknown\";") && strstr(t, "class = \"idInteractable\";"));
        free(t);
        _snprintf_s(path, sizeof path, _TRUNCATE,
                    "%s", mt_composed(mods5, chash, "decls\\snapeditorentitydef\\snapmapplus_standin\\barrel.decl"));
        t = read_text(path);
        CHECK(t && strstr(t, "inherit = \"interactives/tripod_panel\";") && strstr(t, "entityDef = \"entities/barrel\";") &&
              strstr(t, "placeable = false;") && strstr(t, "isMoveable = true;") && !strstr(t, "entRefs"));
        free(t);

        _snprintf_s(path, sizeof path, _TRUNCATE, "%s", mt_composed(mods5, chash, "entities\\demons\\lamp.decl"));
        t = read_text(path);
        CHECK(t && strstr(t, "class = \"idPlaceableSnapAIEncounter\";"));
        free(t);
        _snprintf_s(path, sizeof path, _TRUNCATE,
                    "%s", mt_composed(mods5, chash, "decls\\snapeditorentitydef\\snapmapplus_standin\\demons\\lamp.decl"));
        t = read_text(path);
        CHECK(t && strstr(t, "inherit = \"demons/demon_base\";") && strstr(t, "entityDef = \"entities/demons/lamp\";") &&
              !strstr(t, "entRefs"));
        free(t);
        /* Counts DOOM gives no row of the class: the class's row, with the map's counts written over it. */
        _snprintf_s(path, sizeof path, _TRUNCATE,
                    "%s", mt_composed(mods5, chash, "decls\\snapeditorentitydef\\snapmapplus_standin\\demons\\lamp2.decl"));
        t = read_text(path);
        CHECK(t && strstr(t, "inherit = \"demons/demon_base\";") && strstr(t, "entRefs = {\n\t\t\tnum = 2;") &&
              strstr(t, "varRefs = {\n\t\t\tnum = 0;"));
        free(t);
        /* idEntity: the bare stock stand-in; a class the decl text cannot carry: the same. */
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s", mt_composed(mods5, chash, "entities\\plain.decl"));
        t = read_text(path);
        CHECK(t && strstr(t, "snapmaps/unknown") && !strstr(t, "class ="));
        free(t);
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s", mt_composed(mods5, chash, "entities\\odd.decl"));
        t = read_text(path);
        CHECK(t && strstr(t, "snapmaps/unknown") && !strstr(t, "class ="));
        free(t);
        /* A missing named actor still has the editor identity and reference counts its saved placement needs. */
        _snprintf_s(path, sizeof path, _TRUNCATE,
                    "%s", mt_composed(mods5, chash, "decls\\snapeditorentitydef\\snapmapplus_standin\\actors\\borrowed.decl"));
        t = read_text(path);
        CHECK(t && strstr(t, "entityDef = \"entities/actors/borrowed\";") && strstr(t, "placeable = false;") &&
              strstr(t, "entRefs = {\n\t\t\tnum = 0;") && strstr(t, "varRefs = {\n\t\t\tnum = 0;"));
        free(t);
        /* The present crate is served from its unit, not stood in for. */
        _snprintf_s(path, sizeof path, _TRUNCATE,
                    "%s", mt_composed(mods5, chash, "decls\\snapeditorentitydef\\snapmapplus_standin\\crate.decl"));
        CHECK(!mt_exists(path));
        t = sh_cache_take_notice();
        CHECK(t != NULL);
        free(t);
        /* The composition built and validated with the rows: the builder admits them as the bundle's editor rows. */
        {
            sh_mb_bundle sb;
            size_t r;
            int rows_found = 0;
            _snprintf_s(path, sizeof path, _TRUNCATE, "%s", mt_composition(mods5, chash));
            memset(&sb, 0, sizeof sb);
            CHECK(sh_mb_load_folder(path, &sb) && sb.validated);
            for (r = 0; r < sb.file_count; r++)
                if (sb.files[r].ptype && !_stricmp(sb.files[r].ptype, "snapEditorEntityDef") && sb.files[r].pname &&
                    !_strnicmp(sb.files[r].pname, "mods/" SALT "/snapmapplus_standin/", strlen("mods/" SALT "/snapmapplus_standin/")))
                    rows_found++;
            CHECK(rows_found == 6);
            sh_mb_free(&sb);
        }
    }

    /* A placed mod module whose unit cannot be had stands in as the product's blank room of its size (height raised
     * to the grid room's least, 432), with the bounds and portals the row recorded through sh_cache_module_record;
     * the record survives the row's write and read. */
    {
        char mods6[MAX_PATH * 2], *rec, *arr, *room = NULL;
        static const char decl[] =
            "{\n\tedit = {\n\t\tmodule = {\n\t\t\tname = \"modules/hall.map\";\n"
            "\t\t\tbounds = {\n\t\t\t\tb = {\n\t\t\t\t\tb[0] = {\n\t\t\t\t\t\tx = -512;\n\t\t\t\t\t\ty = -256;\n\t\t\t\t\t}\n"
            "\t\t\t\t\tb[1] = {\n\t\t\t\t\t\tx = 512;\n\t\t\t\t\t\ty = 768;\n\t\t\t\t\t\tz = 384;\n\t\t\t\t\t}\n\t\t\t\t}\n\t\t\t}\n"
            "\t\t\tportals = {\n\t\t\t\tnum = 2;\n"
            "\t\t\t\titem[0] = {\n\t\t\t\t\tbounds = {\n\t\t\t\t\t\tb = {\n\t\t\t\t\t\t\tb[0] = {\n\t\t\t\t\t\t\t\tx = -128;\n"
            "\t\t\t\t\t\t\t\ty = 768;\n\t\t\t\t\t\t\t}\n\t\t\t\t\t\t\tb[1] = {\n\t\t\t\t\t\t\t\tx = 128;\n\t\t\t\t\t\t\t\ty = 768;\n"
            "\t\t\t\t\t\t\t\tz = 256;\n\t\t\t\t\t\t\t}\n\t\t\t\t\t\t}\n\t\t\t\t\t}\n\t\t\t\t\tdir = \"PORTAL_DIR_POS_X\";\n\t\t\t\t}\n"
            "\t\t\t\titem[1] = {\n\t\t\t\t\tbounds = {\n\t\t\t\t\t\tb = {\n\t\t\t\t\t\t\tb[0] = {\n\t\t\t\t\t\t\t\tx = 512;\n"
            "\t\t\t\t\t\t\t\ty = 0;\n\t\t\t\t\t\t\t}\n\t\t\t\t\t\t\tb[1] = {\n\t\t\t\t\t\t\t\tx = 512;\n\t\t\t\t\t\t\t\ty = 256;\n"
            "\t\t\t\t\t\t\t\tz = 256;\n\t\t\t\t\t\t\t}\n\t\t\t\t\t\t}\n\t\t\t\t\t}\n\t\t\t\t\tdir = \"PORTAL_DIR_POS_Y\";\n\t\t\t\t}\n"
            "\t\t\t}\n\t\t}\n\t}\n}\n";
        rec = sh_cache_module_record("maps/modules/mods/" SALT "/rooms/hall.decl", decl, sizeof decl - 1);
        CHECK(rec && !strcmp(rec, "{\"name\":\"maps/modules/mods/" SALT "/rooms/hall.decl\",\"bounds\":[-512,-256,0,512,768,384],"
                                  "\"portals\":[{\"bounds\":[-128,768,0,128,768,256],\"dir\":\"PORTAL_DIR_POS_X\"},"
                                  "{\"bounds\":[512,0,0,512,256,256],\"dir\":\"PORTAL_DIR_POS_Y\"}]}"));
        if (rec) printf("  module record: %s\n", rec);
        CHECK(!sh_cache_module_record("x", "{\n\tedit = {\n\t}\n}\n", 18));   /* not a module */
        t = rec ? sh_cache_module_standin_text(rec, strlen(rec), &room) : NULL;
        CHECK(t && room && !strcmp(room, "maps/modules/smpgrid/v1/m/1024_1024_432.decl") &&
              strstr(t, "inherit = \"maps/modules/smpgrid/v1/m/1024_1024_432.decl\";") && strstr(t, "num = 2;") &&
              strstr(t, "dir = \"PORTAL_DIR_POS_Y\";") && strstr(t, "x = -128;"));
        if (room && strcmp(room, "maps/modules/smpgrid/v1/m/1024_1024_432.decl")) printf("  room: %s\n", room);
        free(t);
        free(room);

        /* The pinning step records each module of the namespace the map places, once; a stock module is not one. */
        {
            static const char map[] =
                "{\"instances\":[{\"moduleName\":\"maps/modules/mods/" SALT "/rooms/hall.decl\"},"
                "{\"moduleName\":\"maps/modules/ind_dlc/ind_totally_blank_room_4x.decl\"},"
                "{\"moduleName\":\"maps/modules/mods/" SALT "/rooms/hall.decl\"},"
                "{\"moduleName\":\"maps/modules/mods/" SALT "/rooms/gone.decl\"}]}";
            g_module_decl = decl;
            CHECK(sh_cache_row_record_modules(&rows[0], map, sizeof map - 1, read_module, NULL) == 1);
            arr = rows[0].modules;
            CHECK(arr && rec && arr[0] == '[' && !strncmp(arr + 1, rec, strlen(rec)) && !strcmp(arr + 1 + strlen(rec), "]"));
        }
        /* The row carries the records whole through a write and a read. */
        {
            size_t vl = 0;
            char *v = sh_modmanifest_format_value(&rows[0], &vl);
            CHECK(v && strstr(v, ",\"modules\":[{\"name\":\"maps/modules/mods/" SALT "/rooms/hall.decl\""));
            {
                sh_modmanifest_row back;
                sh_modmanifest_list copy;
                char err[200];
                memset(&back, 0, sizeof back);
                memset(&copy, 0, sizeof copy);
                CHECK(v && sh_modmanifest_parse_value(v, vl, &back, err, sizeof err) && back.modules &&
                      !strcmp(back.modules, arr));
                CHECK(sh_modmanifest_list_add(&copy, &back) && copy.rows[0].modules && !strcmp(copy.rows[0].modules, arr));
                sh_modmanifest_list_free(&copy);
                sh_modmanifest_row_free(&back);
            }
            free(v);
        }

        _snprintf_s(mods6, sizeof mods6, _TRUNCATE, "%s\\player6\\mods", top);
        CreateDirectoryA(mods6, NULL);
        sh_cache_set_mods_root(mods6);
        download(&crate, &b, pack, 1);
        (void)sh_cache_take_notice();
        load_rows(rows, 1, placed, 2);
        CHECK(sh_cache_composed(chash, &complete) && !complete);
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s", mt_composed(mods6, chash, "map-modules\\rooms\\hall.decl"));
        t = read_text(path);
        CHECK(t && strstr(t, "smpgrid/v1/m/1024_1024_432.decl") && strstr(t, "PORTAL_DIR_POS_X"));
        free(t);
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s", mt_composed(mods6, chash, "decls\\snapmoduleinfo\\rooms\\hall.decl"));
        t = read_text(path);
        CHECK(t && strstr(t, "inherit = \"ind_dlc/ind_totally_blank_room_4x\";"));
        free(t);
        /* After a map that did not open ("world collision is not served"), the module stands in as the grid room of its
         * size under its own name (grid_room_asset.h); a composition already on disk marks it too. */
        {
            sh_grid_size size;
            memset(&size, 0, sizeof size);
            CHECK(sh_cache_module_standin("mods/" SALT "/rooms/hall", &size) && size.kind == SH_GRID_MODERN &&
                  size.xyz[0] == 1024 && size.xyz[1] == 1024 && size.xyz[2] == 432);
            CHECK(!sh_cache_module_standin("mods/" SALT "/rooms/gone", NULL));   /* the row records no such module */
            CHECK(sh_cache_compose_now(chash, SH_CACHE_ABSENT_OFFLINE, NULL));
            CHECK(sh_cache_module_standin("mods/" SALT "/rooms/hall", NULL));
        }
        {
            sh_mb_bundle mb;
            size_t r;
            int module_found = 0;
            _snprintf_s(path, sizeof path, _TRUNCATE, "%s", mt_composition(mods6, chash));
            memset(&mb, 0, sizeof mb);
            CHECK(sh_mb_load_folder(path, &mb) && mb.validated);
            for (r = 0; r < mb.file_count; r++)
                if (mb.files[r].request && !_stricmp(mb.files[r].request, "maps/modules/mods/" SALT "/rooms/hall.decl")) module_found = 1;
            CHECK(module_found);
            sh_mb_free(&mb);
        }
        t = sh_cache_take_notice();
        CHECK(t != NULL);
        free(t);
        rows[0].modules = NULL;
        free(arr);
        free(rec);
    }

    /* A local mod serves a stranger's unit only by exact hash, checked again when the file changes. */
    {
        char mods4[MAX_PATH * 2], local[MAX_PATH * 2], img[MAX_PATH * 3];
        sh_mb_bundle lb;
        _snprintf_s(mods4, sizeof mods4, _TRUNCATE, "%s\\player4\\mods", top);
        _snprintf_s(local, sizeof local, _TRUNCATE, "%s\\crates", mods4);
        { char p4[MAX_PATH * 2]; _snprintf_s(p4, sizeof p4, _TRUNCATE, "%s\\player4", top); CreateDirectoryA(p4, NULL); CreateDirectoryA(mods4, NULL); }
        CHECK(mt_copy_tree(pack, local));
        if (build(local, &lb)) {
            char *w = NULL;
            CHECK(sh_mb_write(&lb, local, &w));
            free(w);
            sh_mb_free(&lb);
        }
        sh_cache_set_mods_root(mods4);
        download(&crate, &b, pack, 0);    /* the manifests only: the files are the local mod's */
        download(&barrel, &b, pack, 0);
        CHECK(sh_cache_unit_state(crate.hash, NULL, NULL, NULL) == 1);
        _snprintf_s(img, sizeof img, _TRUNCATE, "%s\\images\\barrel_d.bimage", local);
        mt_write(local, "images\\barrel_d.bimage", "the author edited this image");
        CHECK(sh_cache_unit_state(barrel.hash, NULL, NULL, NULL) == 0);   /* another SHA-256: inert */
        CHECK(sh_cache_unit_state(crate.hash, NULL, NULL, NULL) == 1);
        (void)img;
    }

    /* The sweep: what no kept map names goes; a map only played keeps its content until "Remove content of maps
     * you only played". */
    {
        char game_cache[MAX_PATH * 2], saved[MAX_PATH * 2], played[MAX_PATH * 2], saves[MAX_PATH * 2], err[128], *map;
        const char *body = "{\"entities\":[]}";
        sh_modmanifest_list one;
        sh_cache_sweep_stats st;
        sh_modmanifest_row crate_row;
        const sh_unit *only[1] = { &crate };
        size_t len = 0;
        sh_cache_set_mods_root(mods);
        _snprintf_s(game_cache, sizeof game_cache, _TRUNCATE, "%s\\player", top);
        _snprintf_s(saved, sizeof saved, _TRUNCATE, "%s\\base\\doomsnapmaps\\saved-maps", game_cache);
        _snprintf_s(played, sizeof played, _TRUNCATE, "%s\\base\\doomsnapmaps\\published-maps", game_cache);
        mt_mkdirs_for(saved);
        CreateDirectoryA(saved, NULL);
        CreateDirectoryA(played, NULL);
        sh_cache_set_map_folders(saved, played);
        /* The local saves are this test's own folder, empty at first. */
        _snprintf_s(saves, sizeof saves, _TRUNCATE, "%s\\player\\saves", top);
        CreateDirectoryA(saves, NULL);
        sh_saved_maps_set_root(saves);
        row_of(&crate_row, SALT, only, 1);
        memset(&one, 0, sizeof one);
        CHECK(sh_modmanifest_list_add(&one, &crate_row));
        map = sh_modmanifest_write(body, strlen(body), &one, &len, err, sizeof err);
        CHECK(map != NULL);
        if (map) {
            FILE *f = NULL;
            _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\aaaa_bbbb_map.decl", saved);
            if (!fopen_s(&f, path, "wb") && f) { fwrite(map, 1, len, f); fclose(f); }
        }
        sh_modmanifest_list_free(&one);
        free(map);
        /* The both-objects map, only played. */
        memset(&one, 0, sizeof one);
        CHECK(sh_modmanifest_list_add(&one, &rows[0]));
        map = sh_modmanifest_write(body, strlen(body), &one, &len, err, sizeof err);
        if (map) {
            FILE *f = NULL;
            _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\cccc_dddd_map.decl", played);
            if (!fopen_s(&f, path, "wb") && f) { fwrite(map, 1, len, f); fclose(f); }
        }
        sh_modmanifest_list_free(&one);
        free(map);
        {
            char orphan[MAX_PATH * 3], active[MAX_PATH * 3];
            /* a folder a composition being made left behind (it is laid out in <chash>.tmp-<generation>) */
            snprintf(orphan, sizeof orphan, "%s\\content\\served\\%s.tmp-ffffffffffffffffffffffffffffffff", mt_cache_dir(mods), chash);
            CHECK(CreateDirectoryA(orphan, NULL));
            snprintf(active, sizeof active, "%s", mt_view(mods, chash));
            CHECK(active[0]);
            age_path(active);
            age_path(orphan);
            CHECK(sh_cache_sweep(0, NULL, 0, &st));
            CHECK(mt_exists(active) && !mt_exists(orphan));
        }
        CHECK(sh_cache_sweep(0, NULL, 0, &st));
        CHECK(st.units_removed == 0 && st.served_removed == 0);   /* both compositions are some kept map's */
        CHECK(sh_cache_unit_state(barrel.hash, NULL, NULL, NULL) == 1);
        t = sh_cache_storage_line();
        CHECK(t && !strncmp(t, "Map content: ", 13) && strstr(t, "for 2 maps."));
        if (t) printf("  %s\n", t);
        free(t);
        /* A download cut short leaves partial files: a kept map's resumes the next time, one no kept map names goes
         * once nothing wrote it for an hour, and a fresh one (a download running) stays. */
        {
            static const char stale[] = "1111111111111111111111111111111111111111111111111111111111111111.zip.part";
            static const char fresh[] = "2222222222222222222222222222222222222222222222222222222222222222.part";
            char pdir[MAX_PATH * 2], kept_part[MAX_PATH * 2], one_path[MAX_PATH * 2];
            FILETIME old_time;
            SYSTEMTIME sys = { 2020, 1, 3, 1, 0, 0, 0, 0 };
            HANDLE h;
            _snprintf_s(pdir, sizeof pdir, _TRUNCATE, "%s\\content\\partial", mt_cache_dir(mods));
            CreateDirectoryA(pdir, NULL);
            _snprintf_s(kept_part, sizeof kept_part, _TRUNCATE, "%s\\%s.zip.part", pdir, crate.hash);
            write_file(kept_part, "x", 1);
            _snprintf_s(one_path, sizeof one_path, _TRUNCATE, "%s\\%s", pdir, stale);
            write_file(one_path, "x", 1);
            SystemTimeToFileTime(&sys, &old_time);
            h = CreateFileA(one_path, FILE_WRITE_ATTRIBUTES, 0, NULL, OPEN_EXISTING, 0, NULL);
            if (h != INVALID_HANDLE_VALUE) { SetFileTime(h, NULL, NULL, &old_time); CloseHandle(h); }
            h = CreateFileA(kept_part, FILE_WRITE_ATTRIBUTES, 0, NULL, OPEN_EXISTING, 0, NULL);
            if (h != INVALID_HANDLE_VALUE) { SetFileTime(h, NULL, NULL, &old_time); CloseHandle(h); }
            _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\%s", pdir, fresh);
            write_file(path, "x", 1);
            CHECK(sh_cache_sweep(0, NULL, 0, &st));
            CHECK(st.partials_removed == 1);
            CHECK(GetFileAttributesA(one_path) == INVALID_FILE_ATTRIBUTES);     /* no kept map's, untouched: gone */
            CHECK(GetFileAttributesA(kept_part) != INVALID_FILE_ATTRIBUTES);    /* the crate's: resumes */
            CHECK(GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES);         /* just written: a running download */
            DeleteFileA(kept_part);
            DeleteFileA(path);
        }
        /* Shared bytes count once, on the kept side. Preview must leave both units intact. */
        sh_cache_sweep_stats plan;
        sh_cache_preview_clear(&plan);
        CHECK(!plan.unreadable && plan.bytes_removed > 0 && plan.bytes_kept > 0);
        CHECK(sh_cache_unit_state(barrel.hash, NULL, NULL, NULL) == 1);
        CHECK(sh_cache_sweep(1, NULL, 0, &st));      /* Remove content of maps you only played */
        CHECK(st.bytes_removed == plan.bytes_removed && st.bytes_kept == plan.bytes_kept);
        sh_cache_preview_clear(&plan);
        CHECK(!plan.bytes_removed && plan.bytes_kept == st.bytes_kept);
        CHECK(st.units_removed == 1 && st.served_removed == 1 && sh_cache_unit_state(barrel.hash, NULL, NULL, NULL) == -1);
        CHECK(sh_cache_unit_state(crate.hash, NULL, NULL, NULL) == 1);
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\content\\files", mt_cache_dir(mods));
        CHECK(count_files(path) < blobs);            /* the barrel's own files went; the shared one stayed */
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\content\\files\\%.2s", mt_cache_dir(mods), crate.hash);
        /* An upload in progress keeps its unit (held). */
        {
            const char *held[1] = { barrel.hash };
            download(&barrel, &b, pack, 1);
            CHECK(sh_cache_sweep(1, held, 1, &st) && sh_cache_unit_state(barrel.hash, NULL, NULL, NULL) == 1);
        }
        /* A map saved offline exists only in its local slot (My Maps), and its unit stays; its cloud copy in
         * saved-maps is the same map, reported once. A slot that does not decode may use anything: nothing goes. */
        {
            sh_modmanifest_row barrel_row;
            const sh_unit *bonly[1] = { &barrel };
            row_of(&barrel_row, SALT, bonly, 1);
            memset(&one, 0, sizeof one);
            CHECK(sh_modmanifest_list_add(&one, &barrel_row));
            map = sh_modmanifest_write(body, strlen(body), &one, &len, err, sizeof err);
            CHECK(map != NULL);
            /* The only local map that pins the barrel is under the game's redirected save path. */
            char native[MAX_PATH * 2];
            _snprintf_s(native, sizeof native, _TRUNCATE, "%s\\redirected", top);
            _snprintf_s(saves, sizeof saves, _TRUNCATE, "%s\\base\\savegame.user", native);
            mt_mkdirs_for(saves);
            if (map) write_slot(saves, "0123456789ABCDEF0123", "aaaa", map, len);
            bind_save_session(NULL, 0);
            sh_cache_preview_clear(&plan);
            CHECK(plan.unreadable && !plan.bytes_removed);
            CHECK(sh_cache_sweep(1, NULL, 0, &st) && st.unreadable && !st.units_removed);
            sh_cache_set_map_folders(NULL, NULL);
            bind_game_paths(native, NULL, 0);
            CHECK(sh_cache_sweep(0, NULL, 0, &st) && st.unreadable && !st.units_removed);
            bind_game_paths(native, game_cache, 0);
            free(map);
            sh_modmanifest_list_free(&one);
            sh_modmanifest_row_free(&barrel_row);
            CHECK(sh_cache_sweep(1, NULL, 0, &st));
            CHECK(st.unreadable == 0 && sh_cache_unit_state(barrel.hash, NULL, NULL, NULL) == 1);   /* failed before */
            CHECK(sh_cache_unit_state(crate.hash, NULL, NULL, NULL) == 1);
            t = sh_cache_storage_line();
            /* The slot, its cloud copy aaaa_bbbb (the slot's item is aaaa: not counted again) and the map played. */
            CHECK(t && strstr(t, "for 2 maps."));
            if (t) printf("  %s\n", t);
            free(t);
            /* A row with "id", "version" and "bundle" (a map saved before units existed) names no unit: it reads, and does
             * not keep the sweep from removing anything. */
            {
                const char *old = "{\"entities\":[],\"snapmap-plus\":{\"format\":1,\"mods\":[{\"id\":\"bare-hands\","
                                  "\"version\":\"1.2.0\",\"bundle\":\"f34fd3eba67a6817553afe4bbde142f87c58716dfdf67de5a5ca230f9fb47fb7\","
                                  "\"size\":3824}]}}";
                FILE *f = NULL;
                _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\eeee_ffff_map.decl", saved);
                if (!fopen_s(&f, path, "wb") && f) { fwrite(old, 1, strlen(old), f); fclose(f); }
                CHECK(sh_cache_sweep(1, NULL, 0, &st));
                CHECK(st.unreadable == 0 && sh_cache_unit_state(crate.hash, NULL, NULL, NULL) == 1);
                /* A format 1 row names no unit either: the map is read. */
                {
                    const char *f1 = "{\"entities\":[],\"snapmap-plus\":{\"format\":1,\"mods\":[{\"mod\":\"abcdefgh@"
                                     "f34fd3eba67a6817553afe4bbde142f87c58716dfdf67de5a5ca230f9fb47fb7\",\"name\":\"Old\","
                                     "\"size\":3,\"roots\":[]}]}}";
                    FILE *g = NULL;
                    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\ffff_f1f1_map.decl", saved);
                    if (!fopen_s(&g, path, "wb") && g) { fwrite(f1, 1, strlen(f1), g); fclose(g); }
                    CHECK(sh_cache_sweep(1, NULL, 0, &st) && st.unreadable == 0);
                    CHECK(DeleteFileA(path));
                }
                /* A member that does not read leaves what the map uses unknown: the sweep removes nothing. */
                {
                    const char *bad = "{\"entities\":[],\"snapmap-plus\":{\"format\":3,\"mods\":7}}";
                    FILE *g = NULL;
                    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\ffff_bad0_map.decl", saved);
                    if (!fopen_s(&g, path, "wb") && g) { fwrite(bad, 1, strlen(bad), g); fclose(g); }
                    CHECK(sh_cache_sweep(1, NULL, 0, &st) && st.unreadable == 1 && st.units_removed == 0);
                    CHECK(DeleteFileA(path));
                }
            }
            write_slot(saves, "FEDCBA98765432100123", "", NULL, 64);
            _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\aaaa_bbbb_map.decl", saved);
            CHECK(DeleteFileA(path));   /* the crate is no map's ... */
            CHECK(sh_cache_sweep(1, NULL, 0, &st));
            CHECK(st.unreadable == 1 && st.units_removed == 0 && sh_cache_unit_state(crate.hash, NULL, NULL, NULL) == 1);
            _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\76561198000000001\\SNAPMAPSFEDCBA98765432100123\\map.decl", saves);
            CHECK(DeleteFileA(path));   /* ... and once every kept map reads, it goes */
            CHECK(sh_cache_sweep(1, NULL, 0, &st));
            CHECK(st.unreadable == 0 && st.units_removed == 1 && sh_cache_unit_state(crate.hash, NULL, NULL, NULL) == -1);
            CHECK(sh_cache_unit_state(barrel.hash, NULL, NULL, NULL) == 1);
        }
        bind_save_session("", 0);
        sh_saved_maps_set_root(NULL);
        sh_modmanifest_row_free(&crate_row);
    }
    sh_modmanifest_row_free(&rows[0]);
    sh_modmanifest_row_free(&rows[1]);
    sh_unit_free(&crate);
    sh_unit_free(&barrel);
    sh_mb_free(&b);
}

/* The product's own derived files (modprog.h), as a double: one path with known bytes. */
#define PRODUCT_FILE  "snapmapplus/layered/derived_by_this_product.bimage"
static const char PRODUCT_BYTES[] = "bytes this product derives";
int sh_modprog_owns(const char *path) { return path && !_stricmp(path, PRODUCT_FILE); }
int sh_modprog_read(const char *path, unsigned char **bytes, size_t *len)
{
    if (!sh_modprog_owns(path)) return SH_MB_STOCK_ABSENT;
    *len = sizeof PRODUCT_BYTES - 1;
    *bytes = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, *len + 1);
    if (!*bytes) return SH_MB_STOCK_UNAVAILABLE;
    memcpy(*bytes, PRODUCT_BYTES, *len);
    return SH_MB_STOCK_OK;
}

/* A unit naming a pointer into the product's own container (source "snapmapplus") is checked against what this product
 * derives: a path or bytes it does not derive make the unit absent with the S6 cause; the product's own bytes compose. */
static void n13_variant(const char *top, int variant, const char *pointer, int expect_complete)
{
    char pack[MAX_PATH * 2], mods[MAX_PATH * 2], path[MAX_PATH * 3], newhash[65], *t, *text;
    static const char EMPTY[] = "\"game\":[]";
    const char *at, *placed[] = { "mods/" SALT "/crate" };
    sh_mb_bundle b;
    sh_unit crate, forged;
    const sh_unit *units[1];
    sh_modmanifest_row row;
    size_t len, plen = strlen(pointer);
    int complete = 1;
    _snprintf_s(pack, sizeof pack, _TRUNCATE, "%s\\author_n13_%d\\crates", top, variant);
    _snprintf_s(mods, sizeof mods, _TRUNCATE, "%s\\player_n13_%d\\mods", top, variant);
    write_pack(pack);
    if (!build(pack, &b)) return;
    if (!unit(&b, pack, "mods/" SALT "/crate", &crate)) { sh_mb_free(&b); return; }
    at = strstr(crate.manifest, EMPTY);
    CHECK(at != NULL);
    if (!at) { sh_mb_free(&b); return; }
    len = crate.manifest_len - (sizeof EMPTY - 1) + plen;
    text = (char *)malloc(len + 1);
    CHECK(text != NULL);
    if (!text) { sh_mb_free(&b); return; }
    memcpy(text, crate.manifest, (size_t)(at - crate.manifest));
    memcpy(text + (at - crate.manifest), pointer, plen);
    memcpy(text + (at - crate.manifest) + plen, at + sizeof EMPTY - 1,
           crate.manifest_len - (size_t)(at - crate.manifest) - (sizeof EMPTY - 1));
    text[len] = 0;
    sh_mb_sha256_hex(text, len, newhash);
    forged = crate;                                   /* the same objects and files, the other manifest */
    strcpy_s(forged.hash, sizeof forged.hash, newhash);

    CreateDirectoryA(mods, NULL);
    sh_cache_set_mods_root(mods);
    download(&crate, &b, pack, 1);                    /* its files */
    CHECK(sh_cache_put_manifest(newhash, text, len));
    units[0] = &forged;
    row_of(&row, SALT, units, 1);
    (void)sh_cache_take_notice();
    load_rows(&row, 1, placed, 1);
    CHECK(sh_cache_composed(row.build, &complete) && !!complete == !!expect_complete);
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s", mt_composed(mods, row.build, "entities\\crate.decl"));
    t = read_text(path);
    CHECK(t && (strstr(t, "snapmaps/unknown") != NULL) == !expect_complete);   /* the object stands in, or is whole */
    free(t);
    t = sh_cache_take_notice();
    if (expect_complete) CHECK(!t);
    else CHECK(t && strstr(t, "which needs a newer Snapmap+; run the Snapmap+ installer to update."));
    if (t) printf("  %s\n", t);
    free(t);
    free(text);
    sh_mb_free(&b);
}

static void test_product_pointer(const char *top)
{
    char pointer[400], sha[SH_MB_HASH_HEX + 1];
    printf("-- a unit's pointer into the product's own files is checked against what this product derives (N13, S6)\n");
    /* a file this product does not derive */
    n13_variant(top, 1, "\"game\":[{\"path\":\"snapmapplus/layered/not_derived_by_this_product.bimage\","
                        "\"sha256\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\",\"source\":\"snapmapplus\"}]", 0);
    /* a file it derives, with other bytes */
    _snprintf_s(pointer, sizeof pointer, _TRUNCATE, "\"game\":[{\"path\":\"%s\","
                "\"sha256\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\",\"source\":\"snapmapplus\"}]", PRODUCT_FILE);
    n13_variant(top, 2, pointer, 0);
    /* a file it derives, with the same bytes: the unit is whole */
    sh_mb_sha256_hex(PRODUCT_BYTES, sizeof PRODUCT_BYTES - 1, sha);
    _snprintf_s(pointer, sizeof pointer, _TRUNCATE, "\"game\":[{\"path\":\"%s\",\"sha256\":\"%s\",\"source\":\"snapmapplus\"}]",
                PRODUCT_FILE, sha);
    n13_variant(top, 3, pointer, 1);
    /* a file the product names by its bytes' hash (a look's image) that this process has not derived yet: the unit's own
     * material derives it when it serves, so the unit is whole */
    n13_variant(top, 4, "\"game\":[{\"path\":\"generated/image/snapmapplus/look/0123456789abcdef.bimage\","
                        "\"sha256\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\",\"source\":\"snapmapplus\"}]", 1);
    /* a name of that place without the hash's shape is no such file: refused */
    n13_variant(top, 5, "\"game\":[{\"path\":\"generated/image/snapmapplus/look/not_a_hash.bimage\","
                        "\"sha256\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\",\"source\":\"snapmapplus\"}]", 0);
}

/* Stock content (docs/authoring.md, "Stock content"): a fake install whose campaign archive holds an entity and a
 * material with its image, and whose SnapMap archive holds an entity of SnapMap's own. */
#define SG_THING "generated/decls/entitydef/campaign/thing.decl"
#define SG_ROCK  "generated/decls/material/art/campaign/rock.decl"
#define SG_ROCKD "generated/image/art/campaign/rock_d.bimage"
#define SG_SNAP  "generated/decls/entitydef/snap/stock_thing.decl"
static int g_sg_missing_image;
static int g_sg_mismatch;   /* this computer's campaign entity is another text than the author's */
static const char *sg_bytes(const char *source, const char **where)
{
    if (!_stricmp(source, SG_THING)) { *where = "gameresources"; return g_sg_mismatch ? "{\n\tinherit = \"other\";\n}\n" : "{\n\tinherit = \"campaign/base\";\n}\n"; }
    if (!_stricmp(source, SG_ROCK)) { *where = "gameresources"; return "{\ndiffusemap\t\"art/campaign/rock_d\"\n}\n"; }
    if (!_stricmp(source, SG_ROCKD) && !g_sg_missing_image) { *where = "gameresources"; return "BIMAGE-campaign-rock"; }
    if (!_stricmp(source, SG_SNAP)) { *where = "snap_gameresources"; return "{\n editorVars { material = \"art/campaign/rock\"; }\n}\n"; }
    return NULL;
}
static int sg_identify(void *c, const char *source, char sha[SH_MB_HASH_HEX + 1], unsigned long long *size)
{
    const char *where, *b = sg_bytes(source, &where);
    (void)c;
    if (!b) return SH_MB_STOCK_ABSENT;
    sh_mb_sha256_hex(b, strlen(b), sha);
    *size = strlen(b);
    return SH_MB_STOCK_OK;
}
static int sg_verify(void *c, const char *source, const char *sha256, unsigned long long *size)
{
    char have[SH_MB_HASH_HEX + 1];
    if (sg_identify(c, source, have, size) != SH_MB_STOCK_OK) return SH_MB_STOCK_ABSENT;
    return _stricmp(have, sha256) ? SH_MB_STOCK_MISMATCH : SH_MB_STOCK_OK;
}
static int sg_read(void *c, const char *source, const char *sha, unsigned char **bytes, size_t *len)
{
    char have[SH_MB_HASH_HEX + 1];
    unsigned long long size;
    const char *where, *b = sg_bytes(source, &where);
    if (!b || sg_identify(c, source, have, &size) != SH_MB_STOCK_OK) return SH_MB_STOCK_ABSENT;
    if (sha && sha[0] && _stricmp(have, sha)) return SH_MB_STOCK_MISMATCH;
    *len = strlen(b);
    *bytes = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, *len + 1);
    if (!*bytes) return SH_MB_STOCK_UNAVAILABLE;
    memcpy(*bytes, b, *len);
    return SH_MB_STOCK_OK;
}
static int sg_container(void *c, const char *source, const char *sha256, char *out, size_t cap)
{
    const char *where, *b = sg_bytes(source, &where);
    (void)c; (void)sha256;
    if (!b) return SH_MB_STOCK_ABSENT;
    if (out) strcpy_s(out, cap, where);
    return SH_MB_STOCK_OK;
}
static const sh_mb_stock_ops g_sg_ops = { NULL, NULL, sg_identify, sg_verify, sg_read, sg_container };

/* The composition's build manifest (what the serving layer serves for the row), malloc'd, or NULL. */
static char *sg_build_text(const char *mods_root, const char *hash)
{
    char *base = sh_textf("%s\\content\\served\\%s", mt_cache_dir(mods_root), hash), *out = NULL, *vp;
    mpj *side = base ? sh_composition_side(base) : NULL;
    sh_composition_view v;
    if (side && sh_composition_virtual(side) && (vp = sh_composition_view_path(base, side)) != NULL) {
        if (sh_composition_view_read(vp, &v)) {
            if (v.build) out = sh_textn(v.build, v.build_len);
            sh_composition_view_free(&v);
        }
        free(vp);
    }
    mpj_free(side);
    free(base);
    return out;
}

static void test_stock_content(const char *top)
{
    char mods[MAX_PATH * 2], unit_a[65] = "", unit_b[65] = "", *t;
    const char *placed[] = { "campaign/thing", "art/campaign/rock" };
    sh_unit thing, again, rock, snap, none;
    char *why = NULL;
    sh_modmanifest_row row;
    sh_modmanifest_list list;
    int complete = 0;
    printf("-- stock content: one unit per stock name, its DOOM files checked, one that differs stands in alone\n");
    sh_mb_set_stock_ops(&g_sg_ops);
    g_sg_mismatch = 0;

    /* The unit: no file, DOOM's files as pointers at their own path, the campaign settings, the stock root. */
    CHECK(sh_unit_stock("campaign/thing", &thing, &why) && !thing.empty && thing.pointers == 1 && thing.files == 0);
    CHECK(thing.kind == SH_UNIT_STOCK && thing.root && !strcmp(thing.root, "campaign/thing"));
    CHECK(thing.manifest && !strncmp(thing.manifest, "{\"files\":[],\"format\":2,\"game\":[{\"at\":\"native/" SG_THING
                                     "\",\"path\":\"" SG_THING "\",\"sha256\":\"", 140));
    CHECK(thing.manifest && strstr(thing.manifest, "\"source\":\"gameresources\"}],\"mod\":{\"requirements\":{\"cvars\":"
                                                   "{\"g_useImageBlackList\":\"0\",\"g_useResourceBlackList\":\"0\"}}},"
                                                   "\"root\":{\"kind\":\"stock\",\"name\":\"campaign/thing\"}}"));
    if (thing.manifest) printf("  %s\n", thing.manifest);
    CHECK(sh_unit_stock("campaign/thing", &again, &why) && !strcmp(again.hash, thing.hash));   /* deterministic */
    sh_unit_free(&again);
    /* The material reaches its image: both pointers, by path. */
    CHECK(sh_unit_stock("art/campaign/rock", &rock, &why) && rock.pointers == 2);
    CHECK(rock.manifest && strstr(rock.manifest, "\"path\":\"" SG_ROCKD "\"") && strstr(rock.manifest, "\"path\":\"" SG_ROCK "\"") &&
          strstr(rock.manifest, SG_ROCK) < strstr(rock.manifest, SG_ROCKD));
    /* SnapMap's own name, and a name no archive holds: no unit. */
    CHECK(sh_unit_stock("snap/stock_thing", &snap, &why) && snap.empty && snap.pointers == 0);
    CHECK(sh_unit_stock("nothing/at/all", &none, &why) && none.empty);
    sh_unit_free(&snap);
    sh_unit_free(&none);

    /* The cache's step: the manifest goes into the cache; SnapMap's own name is no stock content. */
    _snprintf_s(mods, sizeof mods, _TRUNCATE, "%s\\stock_player\\mods", top);
    mt_mkdirs_for(mods);
    CreateDirectoryA(mods, NULL);
    sh_cache_set_mods_root(mods);
    CHECK(sh_cache_stock_unit("campaign/thing", unit_a) == 1 && !strcmp(unit_a, thing.hash) && sh_cache_manifest_exists(unit_a));
    CHECK(sh_cache_stock_unit("art/campaign/rock", unit_b) == 1 && !strcmp(unit_b, rock.hash));
    {
        char u[65];
        CHECK(sh_cache_stock_unit("snap/stock_thing", u) == 0);
    }

    /* The row composes whole: DOOM's own bytes at DOOM's own path. */
    sh_modmanifest_set_stock(sh_cache_stock_unit, sh_cache_stock_ready);
    CHECK(sh_modmanifest_stock_row(placed, 2, &row) == 1 && row.unit_count == 2);
    memset(&list, 0, sizeof list);
    CHECK(sh_modmanifest_list_add(&list, &row));
    (void)sh_cache_take_notice();
    sh_cache_on_load(&list, NULL, 0);
    CHECK(sh_cache_composed(row.build, &complete) && complete);
    t = sg_build_text(mods, row.build);
    CHECK(t && strstr(t, SG_THING) && strstr(t, SG_ROCK) && strstr(t, SG_ROCKD));
    free(t);
    t = sh_cache_take_notice();
    CHECK(!t);
    free(t);

    /* A clean player can recover both current and pre-rules-36 pins from DOOM alone. Every request to the
     * loopback store would return an error and increment its counter. No unit or ZIP is staged. */
    {
        char player[MAX_PATH * 2], url[160], old_hash[65];
        const char *roots[] = {"snap/stock_thing", "campaign/thing"};
        const char *hashes[] = {old_hash, thing.hash};
        const char *suffix = strstr(rock.manifest, "\"root\":{\"kind\":\"stock\",\"name\":\"art/campaign/rock\"}");
        char *old = suffix ? sh_textf("%.*s\"root\":{\"kind\":\"stock\",\"name\":\"snap/stock_thing\"}}",
                                     (int)(suffix - rock.manifest), rock.manifest) : NULL;
        sh_modmanifest_row published = {0};
        sh_modmanifest_list pinned = {0};
        modnet_io io = {0};
        CHECK(old != NULL);
        sh_mb_sha256_hex(old, strlen(old), old_hash);
        strcpy_s(published.salt, sizeof published.salt, SH_MODMANIFEST_STOCK_SALT);
        CHECK(sh_modmanifest_row_pin(&published, roots, hashes, 2));
        CHECK(sh_modmanifest_list_add(&pinned, &published));
        CHECK(stub_start() > 0);
        stub_url(url, sizeof url);
        CHECK(modnet_set_base_url(url));
        for (int entry = 0; entry < 3; entry++) {
            _snprintf_s(player, sizeof player, _TRUNCATE, "%s\\stock_cold_%d\\mods", top, entry);
            mt_mkdirs_for(player);
            CreateDirectoryA(player, NULL);
            sh_cache_set_mods_root(player);
            CHECK(!sh_cache_composed(published.build, NULL) && !sh_cache_manifest_exists(old_hash) &&
                  !sh_cache_manifest_exists(thing.hash));
            if (entry == 1) CHECK(sh_cache_prepare_prefab(&pinned, &io, &why) && !why);
            else if (entry == 2) {
                sh_cache_note_rows(&pinned, NULL, 0);
                CHECK(sh_cache_prepare(published.build, &io) == MODNET_OK);
            } else {
                sh_cache_published_probe(1);
                sh_cache_on_load(&pinned, NULL, 0);
                sh_cache_published_probe(0);
            }
            CHECK(sh_cache_composed(published.build, &complete) && complete);
            CHECK(sh_cache_manifest_exists(old_hash) && sh_cache_manifest_exists(thing.hash) && !g_stub.requests);
        }
        CHECK(modnet_set_base_url(NULL));
        stub_stop();
        sh_modmanifest_list_free(&pinned);
        sh_modmanifest_row_free(&published);
        free(old);
        sh_cache_set_mods_root(mods);
        sh_cache_note_rows(&list, NULL, 0);
    }

    /* The pinned material manifest is intact, but a particular required archive entry is absent. */
    {
        unsigned mask = 0;
        g_sg_missing_image = 1;
        sh_cache_on_load(&list, NULL, 0);
        CHECK(sh_cache_composed(row.build, &complete) && !complete);
        CHECK(sh_cache_absent_causes(row.build, &mask) && (mask & (1u << SH_CACHE_ABSENT_GAME)));
        free(sh_cache_take_notice());
        g_sg_missing_image = 0;
        sh_cache_on_load(&list, NULL, 0);
        CHECK(sh_cache_composed(row.build, &complete) && complete);
    }

    /* The pin is checked again when its manifest disappears or an archive changes. */
    g_sg_mismatch = 1;
    sh_cache_on_load(&list, NULL, 0);
    CHECK(sh_cache_composed(row.build, &complete) && !complete);
    free(sh_cache_take_notice());
    g_sg_mismatch = 0;
    sh_cache_on_load(&list, NULL, 0);
    CHECK(sh_cache_composed(row.build, &complete) && complete);
    {
        char *path = sh_textf("%s\\content\\units\\%s.json", mt_cache_dir(mods), thing.hash);
        CHECK(path && DeleteFileA(path));
        sh_cache_on_load(&list, NULL, 0);
        CHECK(sh_cache_manifest_exists(thing.hash) && sh_cache_composed(row.build, &complete) && complete);
        CHECK(path && DeleteFileA(path));
        free(path);
        g_sg_mismatch = 1;
        sh_cache_on_load(&list, NULL, 0);
        CHECK(!sh_cache_manifest_exists(thing.hash) && sh_cache_composed(row.build, &complete) && !complete);
        g_sg_mismatch = 0;
        free(sh_cache_take_notice());
    }

    /* Another computer whose campaign entity is not the author's: that object alone stands in; the material plays. */
    _snprintf_s(mods, sizeof mods, _TRUNCATE, "%s\\stock_other\\mods", top);
    mt_mkdirs_for(mods);
    CreateDirectoryA(mods, NULL);
    sh_cache_set_mods_root(mods);
    CHECK(sh_cache_put_manifest(thing.hash, thing.manifest, thing.manifest_len));
    CHECK(sh_cache_put_manifest(rock.hash, rock.manifest, rock.manifest_len));
    g_sg_mismatch = 1;
    sh_cache_on_load(&list, NULL, 0);
    CHECK(sh_cache_composed(row.build, &complete) && !complete);
    t = read_text(mt_composed(mods, row.build, "native\\" SG_THING));
    CHECK(t && strstr(t, "snapmaps/unknown") && !strstr(t, "other"));
    free(t);
    t = sg_build_text(mods, row.build);
    CHECK(t && strstr(t, SG_ROCK) && strstr(t, SG_ROCKD));
    free(t);
    t = sh_cache_take_notice();
    CHECK(t != NULL);
    if (t) printf("  %s\n", t);
    free(t);
    g_sg_mismatch = 0;

    sh_modmanifest_set_stock(NULL, NULL);
    sh_modmanifest_list_free(&list);
    sh_modmanifest_row_free(&row);
    sh_unit_free(&thing);
    sh_unit_free(&rock);
    sh_mb_set_stock_ops(NULL);
}

/* An unbuilt Workshop release is kept by the sweep through a bound provider; a composition
 * folder still being built ("<chash>.staging-...") is removed only when nothing wrote it for an hour. */
static char g_held_hash[SH_CACHE_HASH_HEX + 1];
static size_t held_provider(char (**out)[SH_CACHE_HASH_HEX + 1])
{
    *out = (char (*)[SH_CACHE_HASH_HEX + 1])malloc(sizeof **out);
    if (!*out) return 0;
    strcpy_s((*out)[0], sizeof **out, g_held_hash);
    return 1;
}

static void age_path(const char *path)
{
    FILETIME old_time;
    SYSTEMTIME sys = { 2020, 1, 3, 1, 0, 0, 0, 0 };
    HANDLE h = CreateFileA(path, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    SystemTimeToFileTime(&sys, &old_time);
    if (h != INVALID_HANDLE_VALUE) { SetFileTime(h, &old_time, &old_time, &old_time); CloseHandle(h); }
}

static void test_sweep_held(const char *top)
{
    char pack[MAX_PATH * 2], mods[MAX_PATH * 2], saved[MAX_PATH * 2], played[MAX_PATH * 2], saves[MAX_PATH * 2];
    char fresh[MAX_PATH * 3], aged[MAX_PATH * 3], inner[MAX_PATH * 3];
    static const char HASH[] = "3333333333333333333333333333333333333333333333333333333333333333";
    sh_mb_bundle b;
    sh_unit crate;
    sh_cache_sweep_stats st;
    printf("-- the sweep keeps an unbuilt release; a composition being built is kept for an hour\n");
    _snprintf_s(pack, sizeof pack, _TRUNCATE, "%s\\author_held\\crates", top);
    _snprintf_s(mods, sizeof mods, _TRUNCATE, "%s\\player_held\\mods", top);
    _snprintf_s(saved, sizeof saved, _TRUNCATE, "%s\\player_held\\saved-maps", top);
    _snprintf_s(played, sizeof played, _TRUNCATE, "%s\\player_held\\published-maps", top);
    _snprintf_s(saves, sizeof saves, _TRUNCATE, "%s\\player_held\\saves", top);
    write_pack(pack);
    if (!build(pack, &b)) return;
    if (!unit(&b, pack, "mods/" SALT "/crate", &crate)) { sh_mb_free(&b); return; }
    CreateDirectoryA(mods, NULL);
    sh_cache_set_mods_root(mods);
    CreateDirectoryA(saved, NULL);
    CreateDirectoryA(played, NULL);
    CreateDirectoryA(saves, NULL);
    sh_cache_set_map_folders(saved, played);
    sh_saved_maps_set_root(saves);
    download(&crate, &b, pack, 1);
    CHECK(sh_cache_unit_state(crate.hash, NULL, NULL, NULL) == 1);

    /* No kept map names it, but an unbuilt release does: the sweep through the provider keeps it. */
    strcpy_s(g_held_hash, sizeof g_held_hash, crate.hash);
    sh_cache_set_held_releases(held_provider);
    CHECK(sh_cache_sweep_kept(0, &st) && st.units_removed == 0);
    CHECK(sh_cache_unit_state(crate.hash, NULL, NULL, NULL) == 1);
    CHECK(sh_cache_sweep_kept(1, &st) && st.units_removed == 0 && sh_cache_unit_state(crate.hash, NULL, NULL, NULL) == 1);

    /* A fresh staging folder (a composition being built) survives; one nothing wrote for an hour goes. */
    _snprintf_s(fresh, sizeof fresh, _TRUNCATE, "%s\\content\\served\\%s.staging-1-2", mt_cache_dir(mods), HASH);
    _snprintf_s(aged, sizeof aged, _TRUNCATE, "%s\\content\\served\\%s.staging-3-4", mt_cache_dir(mods), HASH);
    mt_mkdirs_for(fresh);
    CreateDirectoryA(fresh, NULL);
    CreateDirectoryA(aged, NULL);
    _snprintf_s(inner, sizeof inner, _TRUNCATE, "%s\\x.bin", fresh);
    write_file(inner, "x", 1);
    _snprintf_s(inner, sizeof inner, _TRUNCATE, "%s\\x.bin", aged);
    write_file(inner, "x", 1);
    age_path(inner);
    age_path(aged);
    CHECK(sh_cache_sweep_kept(0, &st));
    CHECK(GetFileAttributesA(fresh) != INVALID_FILE_ATTRIBUTES);   /* just written: being built */
    CHECK(GetFileAttributesA(aged) == INVALID_FILE_ATTRIBUTES);    /* nothing wrote it for an hour */
    CHECK(sh_cache_unit_state(crate.hash, NULL, NULL, NULL) == 1);

    /* Without the provider the same sweep removes the unit nothing else names. */
    sh_cache_set_held_releases(NULL);
    CHECK(sh_cache_sweep_kept(0, &st) && st.units_removed == 1);
    CHECK(sh_cache_unit_state(crate.hash, NULL, NULL, NULL) == -1);
    CHECK(GetFileAttributesA(fresh) != INVALID_FILE_ATTRIBUTES);   /* still being built */
    sh_mb_free(&b);
}

/* A local row whose mod folder is not on this computer loads with its objects stood in and one
 * sentence; the content step hands it to the cache as a row of no units under the composition hash of none. */
static void test_local_standins(const char *top)
{
    char mods[MAX_PATH * 2], path[MAX_PATH * 3], none[65], *t;
    const char *placed2[] = { "mods/" SALT "/crate", "mods/" SALT "/barrel" };
    const char *placed1[] = { "mods/" SALT "/crate" };
    static const char map[] =
        "{\"entities\":[{\"entityDef\":{\"className\":\"idInteractable\",\"inherit\":\"mods/" SALT "/crate\"},\"uniqueId\":0}],"
        "\"snapmap-plus\":{\"format\":3,\"mods\":[{\"mod\":\"" SALT "\",\"name\":\"Crates and barrels\",\"size\":10,"
        "\"local\":true,\"roots\":[\"mods/" SALT "/crate\"]}]}}";
    sh_modmanifest_row row;
    sh_modmanifest_list list;
    int complete = 1;
    unsigned char want_text[64];
    char want[65];
    size_t n;

    _snprintf_s(mods, sizeof mods, _TRUNCATE, "%s\\player-local\\mods", top);
    CreateDirectoryA(mods, NULL);
    sh_cache_set_mods_root(mods);
    (void)sh_cache_take_notice();
    /* The composition hash of none is the formula with no unit (modserve.c computes the same for the resolver). */
    CHECK(sh_modmanifest_composition_hash(SALT, NULL, 0, none));
    n = (size_t)_snprintf_s((char *)want_text, sizeof want_text, _TRUNCATE, "snapmap-plus/composition/1\n1\n%s\n", SALT);
    sh_mb_sha256_hex(want_text, n, want);
    CHECK(!strcmp(none, want));

    /* A row of no units: every placed object under the namespace stands in, with one sentence. */
    memset(&row, 0, sizeof row);
    strcpy_s(row.salt, sizeof row.salt, SALT);
    strcpy_s(row.build, sizeof row.build, none);
    row.pinned = 1;
    CHECK(sh_modmanifest_row_set_name(&row, "Crates and barrels"));
    load_rows(&row, 1, placed2, 2);
    CHECK(sh_cache_composed(none, &complete) && !complete);
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s", mt_composed(mods, none, "entities\\crate.decl"));
    t = read_text(path);
    CHECK(t && strstr(t, "snapmaps/unknown"));
    free(t);
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s", mt_composed(mods, none, "entities\\barrel.decl"));
    CHECK(mt_exists(path));
    t = sh_cache_take_notice();
    CHECK(t && !strcmp(t, "This map is playing without 2 objects from Crates and barrels (the Crate and the Barrel), which "
                          "are not on this computer."));
    free(t);
    /* Another map of the same mod places other objects: composed again for it, one sentence for its one object. */
    load_rows(&row, 1, placed1, 1);
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s", mt_composed(mods, none, "entities\\barrel.decl"));
    CHECK(!mt_exists(path));
    t = sh_cache_take_notice();
    CHECK(t && !strcmp(t, "This map is playing without the Crate from Crates and barrels, which is not on this computer."));
    free(t);
    sh_modmanifest_row_free(&row);

    /* The load's content step: the map's local row, nothing at the root serving it, reaches the cache so. */
    mt_composition_drop(mods, none);
    memset(&list, 0, sizeof list);
    CHECK(sh_modmanifest_read(map, sizeof map - 1, &list, NULL) == 1 && list.count == 1 && !list.rows[0].pinned);
    sh_modmanifest_set_content(sh_cache_on_load);
    sh_modmanifest_content_for(map, sizeof map - 1, &list);
    sh_modmanifest_set_content(NULL);
    sh_modmanifest_list_free(&list);
    CHECK(sh_cache_composed(none, &complete) && !complete);
    _snprintf_s(path, sizeof path, _TRUNCATE,
                "%s", mt_composed(mods, none, "decls\\snapeditorentitydef\\snapmapplus_standin\\crate.decl"));
    t = read_text(path);
    CHECK(t && strstr(t, "entityDef = \"entities/crate\";"));
    free(t);
    t = sh_cache_take_notice();
    CHECK(t && !strcmp(t, "This map is playing without the Crate from Crates and barrels, which is not on this computer."));
    free(t);

    {
        static const char affected[] = "{\"entities\":[{\"entityDef\":{\"className\":\"idPlaceableSnapAIEncounter\","
            "\"inherit\":\"mods/" SALT "/arachnotron\"},\"uniqueId\":0},{\"entityDef\":{\"className\":\"idPlaceableSnapAIEncounter\","
            "\"inherit\":\"mods/" SALT "/tyrant\"},\"uniqueId\":1}],\"references\":{\"entityEntRefs\":{\"keyValues\":[0,2,2],"
            "\"values\":[1,1]}},\"snapmap-plus\":{\"format\":3,\"mods\":[{\"mod\":\"" SALT "\",\"name\":\"Eternal Demons\","
            "\"local\":true,\"size\":0,\"roots\":[\"mods/" SALT "/arachnotron\",\"mods/" SALT "/tyrant\"]}]}}";
        g_refused_placed = "mods/" SALT "/arachnotron";
        memset(&list, 0, sizeof list);
        CHECK(sh_modmanifest_read(affected, sizeof affected - 1, &list, NULL) == 1);
        sh_modmanifest_set_content(sh_cache_on_load);
        sh_modmanifest_content_for(affected, sizeof affected - 1, &list);
        sh_modmanifest_set_content(NULL);
        sh_modmanifest_list_free(&list);
        g_refused_placed = NULL;
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s", mt_composed(mods, none, "decls\\snapeditorentitydef\\snapmapplus_standin\\arachnotron.decl"));
        t = read_text(path);
        CHECK(t && strstr(t, "entities/arachnotron") && strstr(t, "entRefs = {\n\t\t\tnum = 2;"));
        free(t);
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s", mt_composed(mods, none, "entities\\tyrant.decl"));
        CHECK(!mt_exists(path));
        t = sh_cache_take_notice();
        CHECK(t && strstr(t, "Arachnotron from Eternal Demons") && strstr(t, "could not load") && !strstr(t, "Tyrant"));
        free(t);
        static const char direct[] = "{\"entities\":[{\"uniqueId\":5,\"entityDef\":{\"className\":\"idAI2\","
            "\"inherit\":\"mods/" SALT "/arachnotron\"}},{\"uniqueId\":6,\"entityDef\":{\"className\":\"idAI2\","
            "\"inherit\":\"mods/" SALT "/tyrant\"}}],\"snapmap-plus\":{\"format\":3,\"mods\":[{\"mod\":\"" SALT "\","
            "\"name\":\"Eternal Demons\",\"local\":true,\"size\":0,\"roots\":[\"mods/" SALT "/arachnotron\",\"mods/" SALT "/tyrant\"]}]}}";
        g_refuse_on_parse = "mods/" SALT "/arachnotron";
        sh_modmanifest_set_content(sh_cache_on_load);
        sh_modmanifest_prepare_load(direct, sizeof direct - 1);
        sh_modmanifest_set_content(NULL);
        CHECK(g_refused_placed != NULL);
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s", mt_composed(mods, none, "entities\\arachnotron.decl"));
        t = read_text(path);
        CHECK(t && strstr(t, "\"idAI2\""));
        free(t);
        t = sh_cache_take_notice();
        CHECK(t && strstr(t, "Arachnotron from Eternal Demons") && strstr(t, "could not load") && !strstr(t, "Tyrant"));
        free(t);
        {
            mpj *map_with_wire = mpj_parse(direct, sizeof direct - 1);
            static const char refs[] = "{\"entityEntRefs\":{\"keyValues\":[0,0,0,0,0,0,1,1],\"values\":[6]}}";
            size_t len = 0;
            CHECK(mpj_set(map_with_wire, "references", mpj_parse(refs, sizeof refs - 1)));
            char *wired = mpj_dump(map_with_wire, &len);
            sh_modmanifest_set_content(sh_cache_on_load);
            if (wired) sh_modmanifest_prepare_load(wired, len);
            sh_modmanifest_set_content(NULL);
            free(wired);
            mpj_free(map_with_wire);
            _snprintf_s(path, sizeof path, _TRUNCATE, "%s",
                        mt_composed(mods, none, "decls\\snapeditorentitydef\\snapmapplus_standin\\arachnotron.decl"));
            t = read_text(path);
            CHECK(t && strstr(t, "entRefs = {\n\t\t\tnum = 1;"));
            free(t);
            free(sh_cache_take_notice());
        }
        g_refuse_on_parse = g_refused_placed = NULL;
        memset(&list, 0, sizeof list);
        CHECK(sh_modmanifest_read(map, sizeof map - 1, &list, NULL) == 1);
        sh_modmanifest_set_content(sh_cache_on_load);
        sh_modmanifest_content_for(map, sizeof map - 1, &list);
        sh_modmanifest_set_content(NULL);
        sh_modmanifest_list_free(&list);
        free(sh_cache_take_notice());
    }

    /* Loaded again with the same objects: the composition stays as it is (a marker in it survives), one sentence. */
    memset(&row, 0, sizeof row);
    strcpy_s(row.salt, sizeof row.salt, SALT);
    strcpy_s(row.build, sizeof row.build, none);
    row.pinned = 1;
    CHECK(sh_modmanifest_row_set_name(&row, "Crates and barrels"));
    /* (its view is the one it had) */
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s", mt_view(mods, none));
    CHECK(path[0]);
    load_rows(&row, 1, placed1, 1);
    CHECK(mt_exists(path) && !strcmp(path, mt_view(mods, none)));
    t = sh_cache_take_notice();
    CHECK(t && strstr(t, "the Crate from Crates and barrels"));
    free(t);
    /* The mod's folder is here and cannot be used: stood in too, and the sentence says so. */
    row.local_broken = 1;
    load_rows(&row, 1, placed2, 2);
    t = sh_cache_take_notice();
    CHECK(t && !strcmp(t, "This map is playing without 2 objects from Crates and barrels (the Crate and the Barrel): your folder "
                          "of it cannot be used. The Mods tab says why."));
    free(t);
    row.local_broken = SH_MODMANIFEST_LOCAL_STALE;
    load_rows(&row, 1, placed2, 2);
    t = sh_cache_take_notice();
    CHECK(t && strstr(t, "local mod files for 2 objects from Crates and barrels") && strstr(t, "Reopen the map"));
    free(t);
    /* A row with no name is "a mod" in the sentence, never its salt. */
    {
        sh_modmanifest_row nameless;
        memset(&nameless, 0, sizeof nameless);
        strcpy_s(nameless.salt, sizeof nameless.salt, SALT);
        strcpy_s(nameless.build, sizeof nameless.build, none);
        nameless.pinned = 1;
        load_rows(&nameless, 1, placed2, 2);
        t = sh_cache_take_notice();
        CHECK(t && !strstr(t, SALT) && strstr(t, "2 objects from a mod (the Crate and the Barrel)"));
        free(t);
        sh_modmanifest_row_free(&nameless);
    }
    sh_modmanifest_row_free(&row);

    /* The sweep keeps the open map's stand-ins; once no map is open, they go. */
    {
        char saved[MAX_PATH * 2], played[MAX_PATH * 2], saves[MAX_PATH * 2];
        sh_cache_sweep_stats st;
        _snprintf_s(saved, sizeof saved, _TRUNCATE, "%s\\local-saved", top);
        _snprintf_s(played, sizeof played, _TRUNCATE, "%s\\local-played", top);
        _snprintf_s(saves, sizeof saves, _TRUNCATE, "%s\\local-saves", top);
        CreateDirectoryA(saved, NULL);
        CreateDirectoryA(played, NULL);
        CreateDirectoryA(saves, NULL);
        sh_cache_set_map_folders(saved, played);
        sh_saved_maps_set_root(saves);
        sh_modmanifest_prepare_load(map, sizeof map - 1);
        CHECK(sh_cache_sweep(0, NULL, 0, &st) && st.unreadable == 0);
        CHECK(sh_cache_composed(none, NULL));
        sh_modmanifest_reset();
        CHECK(sh_cache_sweep(0, NULL, 0, &st) && st.served_removed >= 1);
        CHECK(!sh_cache_composed(none, NULL));
        sh_saved_maps_set_root(NULL);
        sh_cache_set_map_folders(NULL, NULL);
    }
}

static void test_key(const char *top)
{
    sh_key *k = NULL, *back = NULL;
    char *why = NULL, s1[65], s2[65], s3[65], folder[MAX_PATH * 2];
    wchar_t *headers = NULL;
    modnet_signer signer;
    CHECK(sh_key_create(&k, &why));
    if (!k) { fprintf(stderr, "key: %s\n", why ? why : "?"); free(why); return; }
    CHECK(strlen(sh_key_public(k)) == SH_KEY_PUBLIC_B64 && sh_key_public(k)[0] == 'B');   /* 0x04 point */
    CHECK(sh_key_claim_secret(k, "item-1", s1) && sh_key_claim_secret(k, "item-1", s2) && sh_key_claim_secret(k, "item-2", s3));
    CHECK(!strcmp(s1, s2) && strcmp(s1, s3));
    signer = sh_key_signer(k);
    CHECK(sh_key_set_name(k, "\xc3\x85lice B"));
    CHECK(signer.sign(signer.context, "POST", "/mods/map/claim", NULL, s1, &headers) && headers &&
          wcsstr(headers, L"X-Publisher-Name: %C3%85lice%20B\r\n") && wcsstr(headers, L"X-Publisher-Signature: "));
    free(headers);
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\publishing", top);
    CHECK(sh_key_save(k, folder, &why));
    CHECK(sh_key_load_or_create(folder, &back, &why) && back);
    if (back) {
        CHECK(!strcmp(sh_key_public(back), sh_key_public(k)));
        CHECK(sh_key_claim_secret(back, "item-1", s3) && !strcmp(s1, s3));   /* the key restores its claims */
    }
    sh_key_free(back);
    sh_key_free(k);
    free(why);
}

typedef struct report_result {
    char lines[8][400], tokens[8][65];
    int count;
} report_result;

static void report_line(void *context, const char *line, const char *row)
{
    report_result *r = context;
    CHECK(r->count < 8);
    if (r->count >= 8) return;
    strcpy_s(r->lines[r->count], sizeof r->lines[0], line);
    strcpy_s(r->tokens[r->count++], sizeof r->tokens[0], row ? row : "storage");
}

static void check_report(report_result *r, int maps, int rows, int kb)
{
    char summary[64];
    memset(r, 0, sizeof *r);
    CHECK(sh_cache_report(report_line, r) == rows + 1 && r->count == rows + 1);
    snprintf(summary, sizeof summary, "Map content: %d %s for %d map%s.", kb, kb ? "KB" : "B",
             maps, maps == 1 ? "" : "s");
    CHECK(!strcmp(r->lines[r->count-1], summary));
}

static void report_map(const char *dir, const char *leaf, const char *const *hashes, size_t count, char *token)
{
    const char *roots[] = {"entities/alpha", "entities/beta"};
    const char body[] = "{\"entities\":[]}";
    char path[MAX_PATH * 3], err[256], *text;
    size_t len;
    sh_modmanifest_row row = {0};
    sh_modmanifest_list list = {0};
    strcpy_s(row.salt, sizeof row.salt, SALT);
    CHECK(sh_modmanifest_row_pin(&row, roots, hashes, count));
    CHECK(sh_modmanifest_row_set_name(&row, "Pack") && sh_modmanifest_list_add(&list, &row));
    if (token) strcpy_s(token, 65, row.build);
    text = sh_modmanifest_write(body, strlen(body), &list, &len, err, sizeof err);
    CHECK(text != NULL);
    if (text) { snprintf(path, sizeof path, "%s\\%s", dir, leaf); write_file(path, text, len); }
    sh_modmanifest_row_free(&row);
    sh_modmanifest_list_free(&list);
    free(text);
}

static void test_partly_cached_unit(const char *mods, const char *played, const char *first_sha)
{
    char second[2049], sha[65], hash[65], pin[65], manifest[600];
    char local[MAX_PATH*2], *blob_path, *why = NULL;
    const char *units[] = {hash};
    int damaged = 0;
    size_t len;
    report_result r;
    sh_mb_bundle built;

    memset(second, ' ', sizeof second - 1);
    memcpy(second, "-- second script\n", 17);
    second[sizeof second - 1] = '\0';
    sh_mb_sha256_hex(second, sizeof second - 1, sha);
    len = snprintf(manifest, sizeof manifest, "{\"format\":2,\"files\":["
                   "{\"path\":\"scripts/first.lua\",\"sha256\":\"%s\",\"size\":1024},"
                   "{\"path\":\"scripts/second.lua\",\"sha256\":\"%s\",\"size\":2048}],\"mod\":{},\"game\":[]}", first_sha, sha);
    sh_mb_sha256_hex(manifest, len, hash);
    CHECK(sh_cache_put_manifest(hash, manifest, len));
    report_map(played, "aaaa_revision1_map.decl", units, 1, pin);
    check_report(&r, 1, 1, 1);
    CHECK(!r.tokens[0][0] && strstr(r.lines[0], "Some content is missing"));

    CHECK(sh_cache_import_blob(sha, second, sizeof second - 1, &damaged));
    check_report(&r, 1, 1, 3);
    CHECK(!strcmp(r.tokens[0], pin));
    blob_path = sh_cache_blob_path(sha);
    CHECK(blob_path != NULL);
    if (!blob_path) return;
    SetFileAttributesA(blob_path, FILE_ATTRIBUTE_NORMAL);
    write_file(blob_path, second, 768);
    free(blob_path);
    check_report(&r, 1, 1, 1);
    CHECK(!r.tokens[0][0] && strstr(r.lines[0], "Some content is missing"));

    snprintf(local, sizeof local, "%s\\local-copy", mods);
    mt_write(local, "mod.json", "{\"name\":\"Local copy\"}");
    mt_write(local, "scripts\\second.lua", second);
    if (build(local, &built)) CHECK(sh_mb_write(&built, local, &why));
    sh_mb_free(&built);
    free(why); why = NULL;
    sh_cache_local_changed();
    check_report(&r, 1, 1, 1);
    CHECK(!strcmp(r.tokens[0], pin));
}

static void test_local_content_report(const char *top)
{
    char dir[MAX_PATH*2], mods[MAX_PATH*2], saves[MAX_PATH*2], saved[MAX_PATH*2], played[MAX_PATH*2];
    char blob[1024], digest[65], manifest[600], unit[65], empty_hash[65], pin[65];
    const char nil[] = "{\"format\":2,\"files\":[],\"mod\":{},\"game\":[]}";
    const char *hashes[2] = {unit, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"};
    size_t len;
    int damaged = 0;
    report_result r;
    snprintf(dir, sizeof dir, "%s\\report", top);
    snprintf(mods, sizeof mods, "%s\\mods", dir);
    snprintf(saves, sizeof saves, "%s\\saves", dir);
    snprintf(saved, sizeof saved, "%s\\kept", dir);
    snprintf(played, sizeof played, "%s\\played", dir);
    CreateDirectoryA(dir, NULL); CreateDirectoryA(mods, NULL); CreateDirectoryA(saves, NULL);
    CreateDirectoryA(saved, NULL); CreateDirectoryA(played, NULL);
    sh_cache_set_mods_root(mods);
    sh_cache_set_map_folders(saved, played);
    sh_saved_maps_set_root(saves);
    memset(blob, ' ', sizeof blob);
    memcpy(blob, "-- test script\n", 15);
    sh_mb_sha256_hex(blob, 181, digest);
    len = snprintf(manifest, sizeof manifest, "{\"format\":2,\"files\":["
                   "{\"path\":\"scripts/relay.lua\",\"sha256\":\"%s\",\"size\":181}],\"mod\":{},\"game\":[]}", digest);
    sh_mb_sha256_hex(manifest, len, unit);
    CHECK(sh_cache_put_manifest(unit, manifest, len) && sh_cache_import_blob(digest, blob, 181, &damaged));
    report_map(played, "aaaa_revision1_map.decl", hashes, 1, NULL);
    memset(&r, 0, sizeof r);
    CHECK(sh_cache_report(report_line, &r) == 2 && strstr(r.lines[0], "1 object, 181 B.") &&
          !strcmp(r.lines[1], "Map content: 181 B for 1 map."));
    sh_mb_sha256_hex(blob, sizeof blob, digest);
    len = snprintf(manifest, sizeof manifest, "{\"format\":2,\"files\":["
                   "{\"path\":\"scripts/first.lua\",\"sha256\":\"%s\",\"size\":1024},"
                   "{\"path\":\"scripts/second.lua\",\"sha256\":\"%s\",\"size\":1024}],\"mod\":{},\"game\":[]}", digest, digest);
    sh_mb_sha256_hex(manifest, len, unit);
    report_map(played, "aaaa_revision1_map.decl", hashes, 1, pin);
    check_report(&r, 0, 0, 0);
    CHECK(sh_cache_put_manifest(unit, manifest, len));
    check_report(&r, 0, 0, 0);

    CHECK(sh_cache_import_blob(digest, blob, sizeof blob, &damaged));
    test_partly_cached_unit(mods, played, digest);
    report_map(played, "aaaa_revision1_map.decl", hashes, 1, pin);
    report_map(played, "aaaa_revision2_map.decl", hashes, 1, NULL);
    check_report(&r, 1, 1, 1);
    CHECK(!strstr(r.lines[0], "shared") && strstr(r.lines[0], "1 object, 1 KB.") && !strcmp(r.tokens[0], pin));

    report_map(saved, "aaaa_revision3_map.decl", hashes, 2, pin);
    check_report(&r, 1, 2, 1);
    CHECK(!r.tokens[0][0] && strstr(r.lines[0], "Some content is missing") && !strstr(r.lines[0], "shared"));

    report_map(played, "bbbb_revision1_map.decl", hashes, 1, NULL);
    check_report(&r, 2, 3, 1);
    for (int i = 0; i < 3; i++) CHECK(strstr(r.lines[i], "1 KB (1 KB of it shared with other maps)"));

    sh_mb_sha256_hex(nil, sizeof nil - 1, empty_hash);
    CHECK(sh_cache_put_manifest(empty_hash, nil, sizeof nil - 1));
    hashes[0] = empty_hash;
    report_map(played, "cccc_revision1_map.decl", hashes, 1, pin);
    check_report(&r, 3, 4, 1);
    CHECK(strstr(r.lines[3], "no editable content") && !r.tokens[3][0]);
    hashes[0] = unit;
    report_map(saved, "source_revision1_map.decl", hashes, 1, NULL);
    check_report(&r, 4, 5, 1);
    CHECK(sh_mb_record_put(mods, "links", "{\"aaaa\":{\"cloud\":\"source\"}}"));
    check_report(&r, 3, 4, 1);
    CHECK(sh_mb_record_put(mods, "links", "{\"aaaa\":{\"cloud\":\"source\"},\"bbbb\":{\"cloud\":\"source\"}}"));
    check_report(&r, 4, 5, 1);
    /* The current signed slot has no pinned rows. Its older cloud copy no longer adds a map. */
    write_slot(saves, "0123456789ABCDEF0123", "source", "{\"entities\":[]}", 15);
    check_report(&r, 3, 4, 1);
    sh_saved_maps_set_root(NULL);
    sh_cache_set_map_folders(NULL, NULL);
    sh_cache_set_mods_root(NULL);
}


/* ---- a mod store that answers: each unit's state, batch manifests, and a held unit's archive (with Range) */
typedef struct store_unit {
    char hash[SH_MB_HASH_HEX + 1];
    const char *state;
    char zip[MAX_PATH * 2];
    char *manifest;
    size_t manifest_len;
} store_unit;
static store_unit g_store[4];
static int g_store_n, g_store_asked, g_store_archives;
static char g_store_log[1024];

static void store_note(const char *method, const char *path)
{
    /* the route without the unit's hash: what a row asks of the store, whoever asks it */
    char shape[128];
    const char *unit = strstr(path, "/mods/unit/");
    if (unit) _snprintf_s(shape, sizeof shape, _TRUNCATE, "%s /mods/unit/<hash>%s;", method, unit + 11 + SH_MB_HASH_HEX);
    else _snprintf_s(shape, sizeof shape, _TRUNCATE, "%s %s;", method, path);
    strcat_s(g_store_log, sizeof g_store_log, shape);
}

static void store_appendf(sh_text_buf *b, const char *fmt, ...)
{
    va_list ap;
    char *s;
    va_start(ap, fmt);
    s = sh_vtextf(fmt, ap);
    va_end(ap);
    if (s) { sh_text_append_str(b, s); free(s); }
    else b->oom = 1;
}

static void store_append_json_str(sh_text_buf *b, const char *s, size_t len)
{
    size_t i;
    sh_text_append(b, "\"", 1);
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"') sh_text_append(b, "\\\"", 2);
        else if (c == '\\') sh_text_append(b, "\\\\", 2);
        else if (c == '\n') sh_text_append(b, "\\n", 2);
        else if (c == '\r') sh_text_append(b, "\\r", 2);
        else if (c == '\t') sh_text_append(b, "\\t", 2);
        else if (c < 0x20) store_appendf(b, "\\u%04x", c);
        else sh_text_append(b, (const char *)&c, 1);
    }
    sh_text_append(b, "\"", 1);
}

static int store_route(SOCKET s, const char *method, const char *path, const char *body, size_t body_len)
{
    size_t i;
    int k, n = 0;
    if (strcmp(method, "POST") == 0 && strcmp(path, "/mods/units") == 0) {
        char out[1024] = "{";
        store_note(method, path);
        g_store_asked++;
        for (i = 0; i + SH_MB_HASH_HEX + 2 <= body_len; i++) {
            const char *state = "missing";
            char hash[SH_MB_HASH_HEX + 1];
            if (body[i] != '"' || body[i + SH_MB_HASH_HEX + 1] != '"' || strspn(body + i + 1, "0123456789abcdef") < SH_MB_HASH_HEX) continue;
            memcpy(hash, body + i + 1, SH_MB_HASH_HEX);
            hash[SH_MB_HASH_HEX] = 0;
            for (k = 0; k < g_store_n; k++) if (!strcmp(g_store[k].hash, hash)) state = g_store[k].state;
            _snprintf_s(out + strlen(out), sizeof out - strlen(out), _TRUNCATE, "%s\"%s\":\"%s\"", n++ ? "," : "", hash, state);
            i += SH_MB_HASH_HEX + 1;
        }
        strcat_s(out, sizeof out, "}");
        stub_json(s, 200, out);
        return 1;
    }
    if (strcmp(method, "POST") == 0 && strcmp(path, "/mods/download-plan") == 0) {
        store_note(method, path);
        stub_json(s, 404, "{}");
        return 1;
    }
    if (strcmp(method, "POST") == 0 && strcmp(path, "/mods/units/manifests") == 0) {
        sh_text_buf out = { 0 };
        store_note(method, path);
        g_store_asked++;
        sh_text_append_str(&out, "{\"manifests\":{");
        for (i = 0; i + SH_MB_HASH_HEX + 2 <= body_len; i++) {
            const store_unit *hit = NULL;
            char hash[SH_MB_HASH_HEX + 1];
            if (body[i] != '"' || body[i + SH_MB_HASH_HEX + 1] != '"' || strspn(body + i + 1, "0123456789abcdef") < SH_MB_HASH_HEX) continue;
            memcpy(hash, body + i + 1, SH_MB_HASH_HEX);
            hash[SH_MB_HASH_HEX] = 0;
            for (k = 0; k < g_store_n; k++) if (!strcmp(g_store[k].hash, hash)) hit = &g_store[k];
            store_appendf(&out, "%s\"%s\":{\"state\":\"%s\"", n++ ? "," : "", hash, hit ? hit->state : "missing");
            if (hit && !strcmp(hit->state, "held") && hit->manifest) {
                sh_text_append_str(&out, ",\"manifest\":");
                store_append_json_str(&out, hit->manifest, hit->manifest_len);
            }
            sh_text_append_str(&out, "}");
            i += SH_MB_HASH_HEX + 1;
        }
        sh_text_append_str(&out, "}}");
        stub_json(s, 200, out.p ? out.p : "{\"manifests\":{}}");
        free(out.p);
        return 1;
    }
    return 0;
}

static void store_send_zip_ranged(SOCKET s, const char *head, const unsigned char *zip, size_t len)
{
    const char *rng = head ? strstr(head, "Range: bytes=") : NULL;
    if (rng) {
        unsigned long long a = 0, b = len ? len - 1 : 0;
        const char *p = rng + 13;
        char *end = NULL;
        a = _strtoui64(p, &end, 10);
        if (end && *end == '-') {
            if (end[1] >= '0' && end[1] <= '9') b = _strtoui64(end + 1, NULL, 10);
            if (a < len) {
                char hdr[512];
                size_t slice;
                int hn;
                if (b >= len) b = len - 1;
                slice = (size_t)(b - a + 1);
                hn = _snprintf_s(hdr, sizeof hdr, _TRUNCATE,
                                 "HTTP/1.1 206 Partial Content\r\nContent-Type: application/zip\r\n"
                                 "Content-Range: bytes %llu-%llu/%zu\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
                                 a, b, len, slice);
                send(s, hdr, hn, 0);
                send(s, (const char *)(zip + a), (int)slice, 0);
                return;
            }
        }
    }
    stub_send_ex(s, 200, "application/zip", zip, len, 0);
}

static void store_stream(SOCKET s, const char *head)
{
    char method[8] = "", path[200] = "";
    int k;
    sscanf_s(head, "%7s %199s", method, (unsigned)sizeof method, path, (unsigned)sizeof path);
    store_note(method, path);
    for (k = 0; k < g_store_n; k++) {
        size_t len = 0;
        unsigned char *zip;
        if (strncmp(path, "/mods/unit/", 11) || strncmp(path + 11, g_store[k].hash, SH_MB_HASH_HEX) || strcmp(g_store[k].state, "held")) continue;
        zip = sh_mb_read_file(g_store[k].zip, 1u << 26, &len);
        if (!zip) break;
        g_store_archives++;
        store_send_zip_ranged(s, head, zip, len);
        free(zip);
        return;
    }
    stub_json(s, 404, "{\"error\":\"not found\"}");
}

static void store_clear(void)
{
    int k;
    for (k = 0; k < g_store_n; k++) { free(g_store[k].manifest); g_store[k].manifest = NULL; }
    g_store_n = 0;
}

/* Put `u` in the store as `state`: when held, its archive is written from the author's folder. */
static void store_put(const char *top, const sh_unit *u, const sh_mb_bundle *b, const char *folder, const char *state)
{
    store_unit *su = &g_store[g_store_n];
    sh_zip_writer w;
    wchar_t *wide;
    size_t i;
    int ok;
    CHECK(g_store_n < 4);
    if (g_store_n >= 4) return;
    memset(su, 0, sizeof *su);
    strcpy_s(su->hash, sizeof su->hash, u->hash);
    su->state = state;
    su->manifest = sh_textn(u->manifest, u->manifest_len);
    su->manifest_len = u->manifest_len;
    _snprintf_s(su->zip, sizeof su->zip, _TRUNCATE, "%s\\store-%.16s.zip", top, u->hash);
    wide = sh_mb_wpath(su->zip);
    memset(&w, 0, sizeof w);
    ok = wide && sh_zip_writer_open(&w, wide) && sh_zip_writer_add(&w, "unit.json", u->manifest, u->manifest_len);
    for (i = 0; ok && i < b->file_count; i++) {
        char from[MAX_PATH * 2], *p;
        unsigned char *bytes;
        size_t len = 0;
        if (!u->keep[i] || b->files[i].stock || b->files[i].absent) continue;
        _snprintf_s(from, sizeof from, _TRUNCATE, "%s\\%s", folder, b->files[i].path);
        for (p = from; *p; p++) if (*p == '/') *p = '\\';
        bytes = sh_mb_read_file(from, 1u << 26, &len);
        ok = bytes && sh_zip_writer_add(&w, b->files[i].path, bytes, len);
        free(bytes);
    }
    ok = ok && sh_zip_writer_finish(&w);
    sh_zip_writer_free(&w);
    free(wide);
    CHECK(ok);
    g_store_n++;
}

/* One resolver for every pinned row, whatever carries it: a unit this computer lacks is taken from the Mod Store by
 * its hash, through the same requests, for a map's row (sh_cache_prepare) and a prefab's (sh_cache_prepare_prefab).
 * What the store cannot give leaves a map with a stand-in and its one sentence, and a prefab refused with the cause. */
static void test_store_fetch(const char *top)
{
    char pack[MAX_PATH * 2], mods[MAX_PATH * 2], path[MAX_PATH * 2], url[64], map_log[sizeof g_store_log], *why = NULL, *t;
    const char *placed_crate[] = { "mods/" SALT "/crate" }, *placed_barrel[] = { "mods/" SALT "/barrel" };
    const sh_unit *one[1];
    sh_mb_bundle b;
    sh_unit crate, barrel, lever;
    sh_modmanifest_row prefab_row, map_row, gone_row;
    sh_modmanifest_list list;
    modnet_io io;
    int complete = 0;

    printf("-- one resolver: a pinned row's absent unit comes from the Mod Store by hash, for a map and for a prefab alike\n");
    _snprintf_s(pack, sizeof pack, _TRUNCATE, "%s\\fetch\\author", top);
    write_pack(pack);
    add_object(pack, "lever", 500, 21);
    if (!build(pack, &b)) return;
    if (!unit(&b, pack, "mods/" SALT "/crate", &crate) || !unit(&b, pack, "mods/" SALT "/barrel", &barrel) ||
        !unit(&b, pack, "mods/" SALT "/lever", &lever)) { sh_mb_free(&b); return; }
    g_store_n = 0;
    store_put(top, &crate, &b, pack, "held");
    store_put(top, &barrel, &b, pack, "held");
    store_put(top, &lever, &b, pack, "removed");
    CHECK(stub_start() > 0);
    g_stub.route = store_route;
    g_stub.stream = store_stream;
    stub_url(url, sizeof url);
    CHECK(modnet_set_base_url(url));
    memset(&io, 0, sizeof io);

    /* A prefab's pinned row on a computer with nothing of the mod: fetched, verified, composed whole. */
    _snprintf_s(mods, sizeof mods, _TRUNCATE, "%s\\fetch\\prefab\\mods", top);
    mt_mkdirs_for(mods);
    CreateDirectoryA(mods, NULL);
    sh_cache_set_mods_root(mods);
    one[0] = &crate;
    row_of(&prefab_row, SALT, one, 1);
    CHECK(sh_cache_unit_state(crate.hash, NULL, NULL, NULL) == -1);
    memset(&list, 0, sizeof list);
    CHECK(sh_modmanifest_list_add(&list, &prefab_row));
    sh_cache_note_rows(&list, (char *const *)placed_crate, 1);
    g_store_log[0] = 0;
    g_store_asked = g_store_archives = 0;
    CHECK(sh_cache_prepare_prefab(&list, &io, &why) == 1 && !why);
    if (why) fprintf(stderr, "  prefab: %s\n", why);
    free(why);
    why = NULL;
    CHECK(g_store_asked == 1 && g_store_archives == 1);
    CHECK(!strcmp(g_store_log, "POST /mods/download-plan;POST /mods/units/manifests;GET /mods/unit/<hash>/archive;"));
    CHECK(sh_cache_unit_state(crate.hash, NULL, NULL, NULL) == 1);
    CHECK(sh_cache_composed(prefab_row.build, &complete) && complete);
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s", mt_composed(mods, prefab_row.build, "images\\crate_d.bimage"));
    CHECK(mt_exists(path));
    /* It is here now: placing it again asks the store nothing. */
    CHECK(sh_cache_prepare_prefab(&list, &io, &why) == 1 && g_store_asked == 1 && g_store_archives == 1);
    free(why);
    why = NULL;
    sh_modmanifest_list_free(&list);

    /* A map's pinned row on another computer: the same requests, the same result. */
    _snprintf_s(mods, sizeof mods, _TRUNCATE, "%s\\fetch\\map\\mods", top);
    mt_mkdirs_for(mods);
    CreateDirectoryA(mods, NULL);
    sh_cache_set_mods_root(mods);
    one[0] = &barrel;
    row_of(&map_row, SALT, one, 1);
    CHECK(sh_cache_unit_state(barrel.hash, NULL, NULL, NULL) == -1);
    load_rows(&map_row, 1, placed_barrel, 1);
    (void)sh_cache_take_notice();
    CHECK(sh_cache_composed(map_row.build, &complete) && !complete);   /* a load asks nothing: the object stands in */
    strcpy_s(map_log, sizeof map_log, g_store_log);
    g_store_log[0] = 0;
    g_store_asked = g_store_archives = 0;
    CHECK(sh_cache_prepare(map_row.build, &io) == 0);
    CHECK(g_store_asked == 1 && g_store_archives == 1 && !strcmp(g_store_log, map_log));
    CHECK(sh_cache_unit_state(barrel.hash, NULL, NULL, NULL) == 1);
    CHECK(sh_cache_composed(map_row.build, &complete) && complete);
    CHECK(!sh_cache_take_notice());
    /* The prefab's row of that same unit on this computer is whole at once, with nothing asked: one cache. */
    memset(&list, 0, sizeof list);
    CHECK(sh_modmanifest_list_add(&list, &map_row));
    CHECK(sh_cache_prepare_prefab(&list, &io, &why) == 1 && g_store_asked == 1 && g_store_archives == 1);
    free(why);
    why = NULL;
    sh_modmanifest_list_free(&list);

    /* A unit the store removed: the map plays without it and says so; the prefab is refused with the same cause. */
    one[0] = &lever;
    row_of(&gone_row, SALT, one, 1);
    {
        const char *placed_lever[] = { "mods/" SALT "/lever" };
        load_rows(&gone_row, 1, placed_lever, 1);
        (void)sh_cache_take_notice();
        g_store_archives = 0;
        CHECK(sh_cache_prepare(gone_row.build, &io) == 0 && g_store_archives == 0);
        CHECK(sh_cache_composed(gone_row.build, &complete) && !complete);
        t = sh_cache_take_notice();
        CHECK(t && strstr(t, "which was removed from the mod store"));
        free(t);
        memset(&list, 0, sizeof list);
        CHECK(sh_modmanifest_list_add(&list, &gone_row));
        CHECK(!sh_cache_prepare_prefab(&list, &io, &why) && why && strstr(why, "was removed from the mod store"));
        if (why) printf("  prefab refused: %s\n", why);
        free(why);
        why = NULL;
        sh_modmanifest_list_free(&list);
    }

    /* A store that cannot be reached: each says so in its own way, and neither invents content. */
    stub_stop();
    CHECK(modnet_set_base_url("http://127.0.0.1:9/"));
    _snprintf_s(mods, sizeof mods, _TRUNCATE, "%s\\fetch\\away\\mods", top);
    mt_mkdirs_for(mods);
    CreateDirectoryA(mods, NULL);
    sh_cache_set_mods_root(mods);
    memset(&list, 0, sizeof list);
    CHECK(sh_modmanifest_list_add(&list, &prefab_row));
    sh_cache_note_rows(&list, (char *const *)placed_crate, 1);
    CHECK(!sh_cache_prepare_prefab(&list, &io, &why) && why && strstr(why, "the mod store could not be reached"));
    free(why);
    sh_modmanifest_list_free(&list);
    CHECK(sh_cache_unit_state(crate.hash, NULL, NULL, NULL) == -1);
    load_rows(&prefab_row, 1, placed_crate, 1);
    (void)sh_cache_take_notice();
    CHECK(sh_cache_prepare(prefab_row.build, &io) == 0 && sh_cache_composed(prefab_row.build, &complete) && !complete);
    t = sh_cache_take_notice();
    CHECK(t && strstr(t, "the mod store could not be reached"));
    free(t);
    CHECK(modnet_set_base_url(NULL));
    store_clear();

    sh_modmanifest_row_free(&prefab_row);
    sh_modmanifest_row_free(&map_row);
    sh_modmanifest_row_free(&gone_row);
    sh_unit_free(&crate);
    sh_unit_free(&barrel);
    sh_unit_free(&lever);
    sh_mb_free(&b);
}

/* One unit format is content: a manifest of any other, earlier or later, is on disk and is no unit, so a row that
 * names it composes without it. */
static void test_unit_format(const char *top)
{
    char pack[MAX_PATH * 2], mods[MAX_PATH * 2];
    sh_mb_bundle b;
    sh_unit crate;
    static const char other[] = { '1', '9' };
    size_t k;

    printf("-- a unit manifest of another format is not content\n");
    _snprintf_s(pack, sizeof pack, _TRUNCATE, "%s\\unit-format\\author", top);
    _snprintf_s(mods, sizeof mods, _TRUNCATE, "%s\\unit-format\\player\\mods", top);
    write_pack(pack);
    if (!build(pack, &b)) return;
    if (!unit(&b, pack, "mods/" SALT "/crate", &crate)) { sh_mb_free(&b); return; }
    mt_mkdirs_for(mods);
    CreateDirectoryA(mods, NULL);
    sh_cache_set_mods_root(mods);
    download(&crate, &b, pack, 1);
    CHECK(sh_cache_unit_state(crate.hash, NULL, NULL, NULL) == 1);
    for (k = 0; k < sizeof other; k++) {
        char hash[SH_MB_HASH_HEX + 1], *text = (char *)malloc(crate.manifest_len + 1), *at;
        CHECK(text != NULL);
        if (!text) break;
        memcpy(text, crate.manifest, crate.manifest_len + 1);
        at = strstr(text, "\"format\":2");
        CHECK(at != NULL);
        if (at) at[9] = other[k];
        sh_mb_sha256_hex(text, crate.manifest_len, hash);
        CHECK(sh_cache_put_manifest(hash, text, crate.manifest_len));
        CHECK(sh_cache_unit_state(hash, NULL, NULL, NULL) == -2);   /* every file of it is here; it is still no unit */
        free(text);
    }
    sh_unit_free(&crate);
    sh_mb_free(&b);
}

static char *folder_source(void *context, const char *path)
{
    char *from = sh_textf("%s\\%s", (const char *)context, path), *p;
    for (p = from; p && *p; p++) if (*p == '/') *p = '\\';
    return from;
}

/* A composition is its view and nothing else. A sidecar that names no view (what a cache before views left: a
 * folder of files beside it) is not the row's composition: nothing is served from the folder, the row is composed
 * from its units at its next load, and the folder goes at a sweep like anything else nothing names. */
static void test_view_only(const char *top)
{
    static const char gen[] = "0123456789abcdef0123456789abcdef";
    char pack[MAX_PATH * 2], mods[MAX_PATH * 2], path[MAX_PATH * 3], served[MAX_PATH * 2], folder[MAX_PATH * 3];
    char side[MAX_PATH * 3], text[512], chash[SH_CACHE_HASH_HEX + 1], files[MAX_PATH * 2];
    char game_cache[MAX_PATH * 2], saved[MAX_PATH * 2], played[MAX_PATH * 2], saves[MAX_PATH * 2], err[128];
    sh_mb_bundle b, composed;
    sh_unit crate;
    const sh_unit *one[1];
    sh_modmanifest_row row;
    sh_modmanifest_list list;
    sh_cache_sweep_stats st;
    const char *placed[] = { "mods/" SALT "/crate" }, *manifests[1], *body = "{\"entities\":[]}";
    size_t lens[1], len = 0;
    char *why = NULL, *map;
    int complete = 0;
    printf("-- a sidecar that names no view is no composition: the row is composed again, its folder goes at a sweep\n");
    _snprintf_s(pack, sizeof pack, _TRUNCATE, "%s\\view-only\\crates", top);
    _snprintf_s(mods, sizeof mods, _TRUNCATE, "%s\\view-only\\mods", top);
    write_pack(pack);
    if (!build(pack, &b)) return;
    if (!unit(&b, pack, "mods/" SALT "/crate", &crate)) { sh_mb_free(&b); return; }
    one[0] = &crate;
    mt_mkdirs_for(mods);
    CreateDirectoryA(mods, NULL);
    sh_cache_set_mods_root(mods);
    sh_cache_set_local(NULL, NULL);
    download(&crate, &b, pack, 1);
    row_of(&row, SALT, one, 1);
    strcpy_s(chash, sizeof chash, row.build);
    /* the map that keeps the row, so a sweep keeps its composition */
    _snprintf_s(game_cache, sizeof game_cache, _TRUNCATE, "%s\\view-only", top);
    _snprintf_s(saved, sizeof saved, _TRUNCATE, "%s\\base\\doomsnapmaps\\saved-maps", game_cache);
    _snprintf_s(played, sizeof played, _TRUNCATE, "%s\\base\\doomsnapmaps\\published-maps", game_cache);
    mt_mkdirs_for(saved);
    CreateDirectoryA(saved, NULL);
    CreateDirectoryA(played, NULL);
    sh_cache_set_map_folders(saved, played);
    _snprintf_s(saves, sizeof saves, _TRUNCATE, "%s\\view-only\\saves", top);
    CreateDirectoryA(saves, NULL);
    sh_saved_maps_set_root(saves);
    memset(&list, 0, sizeof list);
    CHECK(sh_modmanifest_list_add(&list, &row));
    map = sh_modmanifest_write(body, strlen(body), &list, &len, err, sizeof err);
    CHECK(map != NULL);
    if (map) {
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\kept.decl", saved);
        write_file(path, map, len);
        HeapFree(GetProcessHeap(), 0, map);
    }
    sh_modmanifest_list_free(&list);

    /* the unit's files laid out in served\<chash>.g-<gen>, an empty served\<chash>, a sidecar with no "virtual" */
    _snprintf_s(served, sizeof served, _TRUNCATE, "%s\\content\\served", mt_cache_dir(mods));
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\%s.g-%s", served, chash, gen);
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\%s\\x", served, chash);
    mt_mkdirs_for(path);
    manifests[0] = crate.manifest;
    lens[0] = crate.manifest_len;
    memset(&composed, 0, sizeof composed);
    CHECK(sh_unit_compose_ex(manifests, lens, 1, folder_source, pack, NULL, 0, 0, SALT, "Crates and barrels", &g_game, folder,
                             &composed, &why));
    if (why) fprintf(stderr, "  folder of files: %s\n", why);
    free(why);
    sh_mb_free(&composed);
    _snprintf_s(side, sizeof side, _TRUNCATE, "%s\\%s.json", served, chash);
    _snprintf_s(text, sizeof text, _TRUNCATE, "{\"complete\":true,\"salt\":\"" SALT "\",\"generation\":\"%s\",\"units\":[\"%s\"],\"absent\":[]}",
                gen, crate.hash);
    write_file(side, text, strlen(text));
    CHECK(!sh_cache_composed(chash, &complete));
    CHECK(!mt_view(mods, chash)[0]);

    /* the row's load composes it from its units: a view over the cache's own files */
    load_rows(&row, 1, placed, 1);
    CHECK(mt_view(mods, chash)[0] && sh_cache_composed(chash, &complete) && complete);
    _snprintf_s(files, sizeof files, _TRUNCATE, "%s\\content\\files\\", mt_cache_dir(mods));
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s", mt_composed(mods, chash, "meshes\\models\\crate.bmodel"));
    CHECK(mt_exists(path) && !_strnicmp(path, files, strlen(files)));
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s", mt_composed(mods, chash, "entities\\crate.decl"));
    CHECK(mt_exists(path) && !_strnicmp(path, files, strlen(files)));
    {
        sh_mb_bundle back;
        memset(&back, 0, sizeof back);
        CHECK(sh_mb_load_folder(mt_composition(mods, chash), &back) && back.validated && back.units_of_count == 1);
        sh_mb_free(&back);
    }

    /* a sweep leaves a folder something touched within the hour, and removes it after; the view and its files stay */
    CHECK(sh_cache_sweep(0, NULL, 0, &st) && mt_exists(folder) && st.served_removed == 0);
    age_path(folder);
    CHECK(sh_cache_sweep(0, NULL, 0, &st) && !mt_exists(folder) && st.served_removed == 0 && st.blobs_removed == 0);
    CHECK(sh_cache_composed(chash, &complete) && complete && mt_exists(mt_view(mods, chash)));
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s", mt_composed(mods, chash, "meshes\\models\\crate.bmodel"));
    CHECK(mt_exists(path));
    sh_modmanifest_row_free(&row);
    sh_unit_free(&crate);
    sh_mb_free(&b);
}

static void test_audit_regressions(const char *top)
{
    char root[MAX_PATH * 2], mods[MAX_PATH * 2], nested[MAX_PATH * 2], dup1[MAX_PATH * 2], dup2[MAX_PATH * 2];
    char path[MAX_PATH * 3], why_buf[256];
    sh_mb_bundle b1, b2;
    sh_unit u;

    printf("-- audit #109/#108/#103/#102 regressions\n");

    /* 1. #109 Part I: Stand-in decl safety across hazardous stock bases. */
    {
        static const struct { const char *cls; int er, vr; } cases[] = {
            { "idInteractable_Obstacle_SnapDoor", 0, 0 },
            { "idInteractable_WorldCache", 0, 0 },
            { "idInteractable_EliteGuard_Coop", 0, 0 },
            { "idInteractable", 1, 4 },
            { "idFuncRotate", 0, 0 },
            { "idSnapMapGameEntity_ComboStart", 0, 0 },
            { "idDynamicStampEntity_Coop", 0, 0 },
            { "idSnapMapGameEntity_WorldText", 0, 0 },
            { "idSnapMapGameEntity_Spawner_Ammo", 0, 0 },
            { "idAnimated_AnimWeb_Coop", 0, 0 },
        };
        size_t i;
        for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
            char *row = sh_cache_standin_row_text("entities/test_standin", cases[i].cls, cases[i].er, cases[i].vr);
            sh_dt *dt = row ? sh_dt_parse(row, strlen(row), why_buf, sizeof why_buf) : NULL;
            CHECK(row != NULL && dt != NULL);
            if (row) {
                CHECK(strstr(row, "isSWFObject = false;") != NULL);
                CHECK(strstr(row, "isPhysicsObject = false;") != NULL);
                CHECK(strstr(row, "isPlayer = false;") != NULL);
                CHECK(strstr(row, "isDecal = false;") != NULL);
                CHECK(strstr(row, "isWorldText = false;") != NULL);
                CHECK(strstr(row, "isLaser = false;") != NULL);
                CHECK(strstr(row, "isLight = false;") != NULL);
                CHECK(strstr(row, "isParticle = false;") != NULL);
                CHECK(strstr(row, "isFx = false;") != NULL);
                CHECK(strstr(row, "isLaunchPad = false;") != NULL);
                CHECK(strstr(row, "alwaysBillboard = false;") != NULL);
                CHECK(strstr(row, "renderModelName = \"\";") != NULL);
                CHECK(strstr(row, "interactRenderModel = \"\";") != NULL);
                CHECK(strstr(row, "renderModelAttachments = {") != NULL);
                CHECK(strstr(row, "fxInfo = {") != NULL && strstr(row, "fxDecl = NULL;") != NULL);
                CHECK(strstr(row, "propertySheets = {") != NULL);
                CHECK(strstr(row, "animWebDecl = NULL;") != NULL);
                CHECK(strstr(row, "idleEvent = {") != NULL);
                CHECK(strstr(row, "hoveredEvent = {") != NULL);
                CHECK(strstr(row, "selectedEvent = {") != NULL);
                CHECK(strstr(row, "placedEvent = {") != NULL);
                CHECK(strstr(row, "inspectedEvent = {") != NULL);
            }
            if (dt) {
                CHECK(sh_dt_child(sh_dt_at(sh_dt_root(dt), "edit/propertySheets"), "num") != NULL);
                CHECK(sh_dt_child(sh_dt_at(sh_dt_root(dt), "edit/eventInfo/idleEvent/animInfo"), "animHandle") != NULL);
                CHECK(sh_dt_child(sh_dt_at(sh_dt_root(dt), "edit/eventInfo/hoveredEvent/animInfo"), "animHandle") != NULL);
                CHECK(sh_dt_child(sh_dt_at(sh_dt_root(dt), "edit/eventInfo/selectedEvent/animInfo"), "animHandle") != NULL);
                CHECK(sh_dt_child(sh_dt_at(sh_dt_root(dt), "edit/eventInfo/placedEvent/animInfo"), "animHandle") != NULL);
                CHECK(sh_dt_child(sh_dt_at(sh_dt_root(dt), "edit/eventInfo/inspectedEvent/animInfo"), "animHandle") != NULL);
                sh_dt_free(dt);
            }
            free(row);
        }
    }

    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\audit-reg", top);
    _snprintf_s(mods, sizeof mods, _TRUNCATE, "%s\\mods", root);
    CreateDirectoryA(root, NULL);
    CreateDirectoryA(mods, NULL);
    sh_cache_set_mods_root(mods);
    sh_cache_set_local(NULL, NULL);

    /* 2. #102 #3 & #108 #15: recursive local mod discovery under organizing subfolders + duplicate SHA scan. */
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\Enemies", mods);
    CreateDirectoryA(path, NULL);
    _snprintf_s(nested, sizeof nested, _TRUNCATE, "%s\\Enemies\\NestedMod", mods);
    CreateDirectoryA(nested, NULL);
    mt_write(nested, "mod.json", "{\"name\":\"Nested\",\"snapmap-plus\":{\"format\":2,\"salt\":\"nest1234\"}}");
    mt_write(nested, "entities\\imp.decl", "{\n\tinherit = \"snapmaps/unknown\";\n}\n");
    memset(&b1, 0, sizeof b1);
    CHECK(sh_mb_build(nested, "nest1234", &g_game, &b1) && !b1.errors && sh_mb_write(&b1, nested, NULL));

    /* Two folders with an identical file SHA: modify copy 1 on disk; lookup must still find copy 2. */
    _snprintf_s(dup1, sizeof dup1, _TRUNCATE, "%s\\DupA", mods);
    _snprintf_s(dup2, sizeof dup2, _TRUNCATE, "%s\\DupB", mods);
    CreateDirectoryA(dup1, NULL);
    CreateDirectoryA(dup2, NULL);
    mt_write(dup1, "mod.json", "{\"name\":\"DupA\",\"snapmap-plus\":{\"format\":2,\"salt\":\"dupa1234\"}}");
    mt_write(dup2, "mod.json", "{\"name\":\"DupB\",\"snapmap-plus\":{\"format\":2,\"salt\":\"dupb1234\"}}");
    mt_write(dup1, "entities\\shared.decl", "{\n\tinherit = \"snapmaps/unknown\";\n\t// dup\n}\n");
    mt_write(dup2, "entities\\shared.decl", "{\n\tinherit = \"snapmaps/unknown\";\n\t// dup\n}\n");
    memset(&b2, 0, sizeof b2);
    CHECK(sh_mb_build(dup1, "dupa1234", &g_game, &b2) && !b2.errors && sh_mb_write(&b2, dup1, NULL));
    sh_mb_free(&b2);
    memset(&b2, 0, sizeof b2);
    CHECK(sh_mb_build(dup2, "dupb1234", &g_game, &b2) && !b2.errors && sh_mb_write(&b2, dup2, NULL));

    sh_cache_local_changed();
    /* Nested mod file found by sh_cache_file_source */
    {
        size_t i;
        const sh_mb_file *nf = NULL, *df = NULL;
        char *found;
        for (i = 0; i < b1.file_count && !nf; i++) if (b1.files[i].path && !strcmp(b1.files[i].path, "entities/imp.decl")) nf = &b1.files[i];
        CHECK(nf != NULL);
        found = nf ? sh_cache_file_source(nf->blob, nf->size) : NULL;
        CHECK(found != NULL && strstr(found, "NestedMod") != NULL);
        free(found);

        for (i = 0; i < b2.file_count && !df; i++) if (b2.files[i].path && !strcmp(b2.files[i].path, "entities/shared.decl")) df = &b2.files[i];
        CHECK(df != NULL);
        /* Corrupt DupA's copy on disk without rebuilding; DupB's copy must still be returned. */
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\entities\\shared.decl", dup1);
        write_file(path, "tampered", 8);
        found = df ? sh_cache_file_source(df->blob, df->size) : NULL;
        CHECK(found != NULL && strstr(found, "DupB") != NULL);
        free(found);
    }

    /* 3. #103 #3: wrong-size & same-size corrupt cached blobs are evicted / overwritten instead of livelocking. */
    {
        const char *good = "hello-valid-blob-bytes!";
        size_t glen = strlen(good);
        char sha[SH_MB_HASH_HEX + 1], *bp, *tmpf;
        int damaged = 0;
        sh_mb_sha256_hex(good, glen, sha);
        CHECK(sh_cache_import_blob(sha, good, glen, &damaged) && !damaged);
        bp = sh_cache_blob_path(sha);
        CHECK(bp != NULL);
        /* Truncate cached blob (wrong size) -> sh_cache_file_source evicts it and returns NULL. */
        if (bp) {
            SetFileAttributesA(bp, FILE_ATTRIBUTE_NORMAL);
            write_file(bp, "short", 5);
        }
        CHECK(sh_cache_file_source(sha, glen) == NULL);
        CHECK(sh_cache_blob_path(sha) == NULL);
        /* Re-import, then corrupt same-size bytes in place -> sh_cache_put_blob overwrites corrupt dest. */
        CHECK(sh_cache_import_blob(sha, good, glen, &damaged) && !damaged);
        if (bp) {
            SetFileAttributesA(bp, FILE_ATTRIBUTE_NORMAL);
            write_file(bp, "XXXXX-corrupt-same-len!", glen);
        }
        tmpf = sh_textf("%s\\good.tmp", root);
        write_file(tmpf, good, glen);
        CHECK(sh_cache_put_blob(tmpf, sha, glen));
        {
            char *check = bp ? read_text(bp) : NULL;
            CHECK(check != NULL && !strcmp(check, good));
            free(check);
        }
        /* #103 #4: mc_rmtree (via sweep of an unreferenced served composition) must NOT strip FILE_ATTRIBUTE_READONLY
         * from shared hardlinked cache blobs. */
        if (bp) {
            char sroot[MAX_PATH * 2], linkdir[MAX_PATH * 2], linkfile[MAX_PATH * 2];
            sh_cache_sweep_stats rst;
            _snprintf_s(sroot, sizeof sroot, _TRUNCATE, "%s\\cache\\content\\served", root);
            _snprintf_s(linkdir, sizeof linkdir, _TRUNCATE,
                        "%s\\eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee", sroot);
            _snprintf_s(linkfile, sizeof linkfile, _TRUNCATE, "%s\\linked.bin", linkdir);
            mt_mkdirs_for(linkfile);
            if (CreateHardLinkA(linkfile, bp, NULL)) {
                CHECK(sh_cache_sweep(1, NULL, 0, &rst));
                CHECK(!mt_exists(linkdir));
                CHECK((GetFileAttributesA(bp) & FILE_ATTRIBUTE_READONLY) != 0);
            }
        }
        free(tmpf);
        free(bp);
    }

    /* 4. #103 #2: sh_cache_hold_unit pins an unreferenced unit + its blobs against sh_cache_sweep. */
    {
        char saved[MAX_PATH * 2], played[MAX_PATH * 2], saves[MAX_PATH * 2];
        sh_cache_sweep_stats st;
        memset(&u, 0, sizeof u);
        CHECK(unit(&b1, nested, "entities/imp", &u));
        CHECK(sh_cache_put_manifest(u.hash, u.manifest, u.manifest_len));
        _snprintf_s(saved, sizeof saved, _TRUNCATE, "%s\\sw-saved", root);
        _snprintf_s(played, sizeof played, _TRUNCATE, "%s\\sw-played", root);
        _snprintf_s(saves, sizeof saves, _TRUNCATE, "%s\\sw-saves", root);
        CreateDirectoryA(saved, NULL);
        CreateDirectoryA(played, NULL);
        CreateDirectoryA(saves, NULL);
        sh_cache_set_map_folders(saved, played);
        sh_saved_maps_set_root(saves);
        sh_modmanifest_reset();

        sh_cache_hold_unit(u.hash);
        CHECK(sh_cache_sweep(0, NULL, 0, &st) && st.units_removed == 0 && sh_cache_manifest_exists(u.hash));
        sh_cache_release_unit(u.hash);
        CHECK(sh_cache_sweep(0, NULL, 0, &st) && st.units_removed == 1 && !sh_cache_manifest_exists(u.hash));

        sh_saved_maps_set_root(NULL);
        sh_cache_set_map_folders(NULL, NULL);
        sh_unit_free(&u);
    }

    /* 5. #108 #2, #3, #4, #5, #11: note_rows preservation, standin_modules_clear, MC_PUBLISHED_PROBE module marks,
     * non-unavailable moduleLayout invalidation, and sidecar JSON escaping + bogus edit string filtering. */
    {
        sh_modmanifest_list list = {0};
        sh_modmanifest_row r;
        char chash[SH_CACHE_HASH_HEX + 1], chash2[SH_CACHE_HASH_HEX + 1];
        const char *u1 = "1111111111111111111111111111111111111111111111111111111111111111";
        const char *u2 = "2222222222222222222222222222222222222222222222222222222222222222";
        const char *roots1[1] = { "entities/crate" };
        const char *units1[1] = { u1 };
        const char *roots2[2] = { "entities/crate", "map" };
        const char *units2[2] = { u1, u2 };
        const char *mod_a = "[{\"name\":\"maps/modules/mods/regmod01/room_a.decl\",\"bounds\":[0,0,0,512,512,256],\"portals\":[]}]";
        const char *mod_b = "[{\"name\":\"maps/modules/mods/regmod01/room_b.decl\",\"bounds\":[0,0,0,1024,1024,432],\"portals\":[]}]";
        static const char MAP_WITH_BAD_EDIT[] =
            "{\"entities\":[{\"entityDef\":{\"className\":\"idProp_Coop\",\"inherit\":\"mods/regmod01/crate\","
            "\"edit\":{\"weird\":\"mods/regmod01/bad\\\"quote\\\\path:..\"}},\"uniqueId\":0}]}";
        int complete = 0;

        memset(&r, 0, sizeof r);
        strcpy_s(r.salt, sizeof r.salt, "regmod01");
        CHECK(sh_modmanifest_row_set_name(&r, "RegMod") &&
              sh_modmanifest_row_pin(&r, roots1, units1, 1));
        r.modules = sh_text(mod_a);
        strcpy_s(chash, sizeof chash, r.build);
        CHECK(sh_modmanifest_list_add(&list, &r));

        /* Compose via content_for with map JSON containing both valid entity and ugly non-entity edit string (#108 #11). */
        sh_modmanifest_set_content(sh_cache_on_load);
        sh_modmanifest_content_for(MAP_WITH_BAD_EDIT, sizeof MAP_WITH_BAD_EDIT - 1, &list);
        sh_modmanifest_set_content(NULL);
        CHECK(sh_cache_composed(chash, &complete) && !complete);
        /* Sidecar must be valid JSON despite quotes/backslashes in placed[]. */
        {
            char *sp = sh_textf("%s\\content\\served\\%s.json", mt_cache_dir(mods), chash);
            size_t sl = 0;
            unsigned char *sb = sp ? sh_mb_read_file(sp, 1u << 20, &sl) : NULL;
            mpj *sj = sb ? mpj_parse((const char *)sb, sl) : NULL;
            CHECK(sj != NULL && mpj_get(sj, "moduleLayout") != NULL);
            mpj_free(sj);
            free(sb);
            free(sp);
        }
        /* #108 #3: room_a is marked standing in; clearing clears it. */
        CHECK(sh_cache_module_standin("mods/regmod01/room_a", NULL) == 1);
        sh_cache_standin_modules_clear();
        CHECK(sh_cache_module_standin("mods/regmod01/room_a", NULL) == 0);

        /* #108 #4: MC_PUBLISHED_PROBE on already-cached incomplete composition restores room_a stand-in mark! */
        sh_cache_published_probe(1);
        sh_cache_on_load(&list, NULL, 0);
        sh_cache_published_probe(0);
        CHECK(sh_cache_module_standin("mods/regmod01/room_a", NULL) == 1);

        /* #108 #2: calling sh_cache_on_load(&list, NULL, 0) preserves placed/pinfo (stand-in row still present). */
        CHECK(mt_exists(mt_composed(mods, chash, "decls\\snapeditorentitydef\\snapmapplus_standin\\crate.decl")));
        /* New chash for same salt with NULL placed/text inherits placed/pinfo too! */
        sh_modmanifest_list_free(&list);
        CHECK(sh_modmanifest_row_pin(&r, roots2, units2, 2));
        strcpy_s(chash2, sizeof chash2, r.build);
        CHECK(strcmp(chash, chash2) != 0);
        CHECK(sh_modmanifest_list_add(&list, &r));
        sh_cache_on_load(&list, NULL, 0);
        CHECK(sh_cache_composed(chash2, &complete) && !complete);
        CHECK(mt_exists(mt_composed(mods, chash2, "decls\\snapeditorentitydef\\snapmapplus_standin\\crate.decl")));

        /* #108 #5: changing moduleLayout on non-unavailable incomplete row rebuilds composition for room_b. */
        free(list.rows[0].modules);
        list.rows[0].modules = sh_text(mod_b);
        sh_cache_on_load(&list, NULL, 0);
        CHECK(sh_cache_module_standin("mods/regmod01/room_b", NULL) == 1);
        CHECK(sh_cache_module_standin("mods/regmod01/room_a", NULL) == 0);
        CHECK(mt_exists(mt_composed(mods, chash2, "map-modules\\room_b.decl")));

        /* #108 #3: empty load / map close clears g_standin_modules. */
        sh_modmanifest_set_content(sh_cache_on_load);
        sh_modmanifest_current_close();
        sh_modmanifest_set_content(NULL);
        CHECK(sh_cache_module_standin("mods/regmod01/room_b", NULL) == 0);

        sh_modmanifest_list_free(&list);
        sh_modmanifest_row_free(&r);
    }

    sh_mb_free(&b1);
    sh_mb_free(&b2);
    sh_cache_set_mods_root(NULL);
}

/* ---- Audit #129 tests: Workshop-to-map 0-byte dedup, cross-unit + intra-unit dedup, >16-unit monotonic progress,
 * batch manifest 404 fallback, cancel+resume, and truncated-stream (MODNET_E_PROTOCOL) HTTP 206 retry ---- */

#define DEDUP_NUNITS 24

typedef struct dedup_file {
    char *path;
    char sha[SH_MB_HASH_HEX + 1];
    unsigned char *bytes;
    size_t len;
} dedup_file;

typedef struct dedup_unit {
    char hash[SH_MB_HASH_HEX + 1];
    char *manifest;
    size_t manifest_len;
    dedup_file *files;
    size_t nfiles;
    unsigned char *full_zip;
    size_t full_zip_len;
} dedup_unit;

typedef struct dedup_sha_stat {
    char sha[SH_MB_HASH_HEX + 1];
    size_t size;
    int served;
} dedup_sha_stat;

typedef struct dedup_store {
    dedup_unit units[DEDUP_NUNITS + 4];
    size_t nunits;
    dedup_sha_stat *shas;
    size_t nshas;
    int use_plan, plan_count;
    int fail_batch_status;        /* nonzero: return this status for POST /mods/units/manifests */
    int truncate_next_archive;    /* >0: truncate next full archive response mid-stream once */
    int cancel_after_archives;    /* >0: set *cancel_flag after serving this many non-range archives */
    volatile long *cancel_flag;
    int manifest_batch_reqs;
    int last_manifest_batch_count;
    int manifest_range_reqs;
    int archive_reqs;
    int blob_reqs;
    int resumed_206_reqs;
    unsigned long long unit0_archive_bytes;
    unsigned long long wire_payload_bytes;
    char tmp_dir[MAX_PATH * 2];
} dedup_store;

static dedup_store g_dstore;

static int dedup_b64val(char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '-') return 62;
    if (c == '_') return 63;
    return -1;
}

static size_t dedup_decode_b64url(const char *s, unsigned char *out, size_t cap)
{
    size_t n = 0;
    unsigned buf = 0;
    int bits = 0;
    for (; *s && *s != '&' && *s != ' '; s++) {
        int v = dedup_b64val(*s);
        if (v < 0) break;
        buf = (buf << 6) | (unsigned)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (n < cap) out[n++] = (unsigned char)((buf >> bits) & 0xffu);
        }
    }
    return n;
}

static void dedup_record_sha(const char *sha, size_t size, int served_delta)
{
    size_t i;
    for (i = 0; i < g_dstore.nshas; i++) {
        if (!strcmp(g_dstore.shas[i].sha, sha)) {
            g_dstore.shas[i].served += served_delta;
            return;
        }
    }
    {
        dedup_sha_stat *g = (dedup_sha_stat *)realloc(g_dstore.shas, (g_dstore.nshas + 1) * sizeof *g);
        if (!g) return;
        g_dstore.shas = g;
        strcpy_s(g_dstore.shas[g_dstore.nshas].sha, sizeof g_dstore.shas[0].sha, sha);
        g_dstore.shas[g_dstore.nshas].size = size;
        g_dstore.shas[g_dstore.nshas].served = served_delta;
        g_dstore.nshas++;
    }
}

static int dedup_sha_served(const char *sha)
{
    size_t i;
    for (i = 0; i < g_dstore.nshas; i++)
        if (!strcmp(g_dstore.shas[i].sha, sha)) return g_dstore.shas[i].served;
    return 0;
}

static void dedup_reset_counters(void)
{
    size_t i;
    for (i = 0; i < g_dstore.nshas; i++) g_dstore.shas[i].served = 0;
    g_dstore.manifest_batch_reqs = 0;
    g_dstore.last_manifest_batch_count = 0;
    g_dstore.manifest_range_reqs = 0;
    g_dstore.archive_reqs = 0;
    g_dstore.blob_reqs = 0;
    g_dstore.resumed_206_reqs = 0;
    g_dstore.unit0_archive_bytes = 0;
    g_dstore.wire_payload_bytes = 0;
    g_dstore.fail_batch_status = 0;
    g_dstore.truncate_next_archive = 0;
    g_dstore.cancel_after_archives = 0;
    g_dstore.cancel_flag = NULL;
}

static unsigned char *dedup_build_zip(const dedup_unit *u, const unsigned char *mask, size_t mask_len,
                                      size_t *out_len, int count_wire)
{
    char path[MAX_PATH * 3];
    wchar_t *w;
    sh_zip_writer zw;
    size_t f;
    unsigned char *bytes = NULL;
    int ok;
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\tmp-%.16s-%lu.zip", g_dstore.tmp_dir, u->hash, GetCurrentThreadId());
    w = sh_mb_wpath(path);
    memset(&zw, 0, sizeof zw);
    ok = w && sh_zip_writer_open(&zw, w) && sh_zip_writer_add(&zw, "unit.json", u->manifest, u->manifest_len);
    for (f = 0; ok && f < u->nfiles; f++) {
        if (mask && ((f >> 3) >= mask_len || !(mask[f >> 3] & (unsigned char)(1u << (f & 7))))) continue;
        ok = sh_zip_writer_add(&zw, u->files[f].path, u->files[f].bytes, u->files[f].len);
        if (ok && count_wire) {
            g_dstore.wire_payload_bytes += u->files[f].len;
            dedup_record_sha(u->files[f].sha, u->files[f].len, 1);
        }
    }
    ok = ok && sh_zip_writer_finish(&zw);
    sh_zip_writer_free(&zw);
    free(w);
    if (ok) bytes = sh_mb_read_file(path, 1u << 26, out_len);
    DeleteFileA(path);
    return bytes;
}

static int dedup_route(SOCKET s, const char *method, const char *path, const char *body, size_t body_len)
{
    size_t i, k;
    int n = 0;
    if (g_dstore.use_plan && !strcmp(method, "POST") && !strcmp(path, "/mods/download-plan")) {
        sh_text_buf out = {0};
        mpj *request = mpj_parse(body, body_len);
        const mpj *units = mpj_get(request, "units");
        CHECK(units && units->n == DEDUP_NUNITS);
        g_dstore.plan_count++;
        sh_text_append_str(&out, "{\"ranges\":[],\"units\":[");
        for (int j = 0; units && j < units->n; j++) {
            for (k = 0; k < g_dstore.nunits; k++) {
                const dedup_unit *u = &g_dstore.units[k];
                if (!mpj_str_is(units->items[j], u->hash)) continue;
                store_appendf(&out, "%s{\"hash\":\"%s\",\"state\":\"held\",\"manifest\":", j ? "," : "", u->hash);
                store_append_json_str(&out, u->manifest, u->manifest_len);
                sh_text_append_str(&out, "}");
                break;
            }
        }
        sh_text_append_str(&out, "]}");
        stub_json(s, 200, out.p);
        mpj_free(request);
        free(out.p);
        return 1;
    }
    if (!strcmp(method, "POST") && !strcmp(path, "/mods/units")) {
        sh_text_buf out = { 0 };
        sh_text_append_str(&out, "{");
        for (i = 0; i + SH_MB_HASH_HEX + 2 <= body_len; i++) {
            const char *state = "missing";
            char hash[SH_MB_HASH_HEX + 1];
            if (body[i] != '"' || body[i + SH_MB_HASH_HEX + 1] != '"' || strspn(body + i + 1, "0123456789abcdef") < SH_MB_HASH_HEX) continue;
            memcpy(hash, body + i + 1, SH_MB_HASH_HEX);
            hash[SH_MB_HASH_HEX] = 0;
            for (k = 0; k < g_dstore.nunits; k++) if (!strcmp(g_dstore.units[k].hash, hash)) state = "held";
            store_appendf(&out, "%s\"%s\":\"%s\"", n++ ? "," : "", hash, state);
            i += SH_MB_HASH_HEX + 1;
        }
        sh_text_append_str(&out, "}");
        stub_json(s, 200, out.p ? out.p : "{}");
        free(out.p);
        return 1;
    }
    if (!strcmp(method, "POST") && !strcmp(path, "/mods/units/manifests")) {
        sh_text_buf out = { 0 };
        g_dstore.manifest_batch_reqs++;
        if (g_dstore.fail_batch_status) {
            stub_json(s, g_dstore.fail_batch_status, "{\"error\":\"not implemented\"}");
            return 1;
        }
        sh_text_append_str(&out, "{\"manifests\":{");
        for (i = 0; i + SH_MB_HASH_HEX + 2 <= body_len; i++) {
            const dedup_unit *hit = NULL;
            char hash[SH_MB_HASH_HEX + 1];
            if (body[i] != '"' || body[i + SH_MB_HASH_HEX + 1] != '"' || strspn(body + i + 1, "0123456789abcdef") < SH_MB_HASH_HEX) continue;
            memcpy(hash, body + i + 1, SH_MB_HASH_HEX);
            hash[SH_MB_HASH_HEX] = 0;
            for (k = 0; k < g_dstore.nunits; k++) if (!strcmp(g_dstore.units[k].hash, hash)) hit = &g_dstore.units[k];
            store_appendf(&out, "%s\"%s\":{\"state\":\"%s\"", n++ ? "," : "", hash, hit ? "held" : "missing");
            if (hit) {
                sh_text_append_str(&out, ",\"manifest\":");
                store_append_json_str(&out, hit->manifest, hit->manifest_len);
            }
            sh_text_append_str(&out, "}");
            i += SH_MB_HASH_HEX + 1;
        }
        sh_text_append_str(&out, "}}");
        g_dstore.last_manifest_batch_count = n;
        stub_json(s, 200, out.p ? out.p : "{\"manifests\":{}}");
        free(out.p);
        return 1;
    }
    if (!strcmp(method, "GET") && !strncmp(path, "/mods/unit/", 11) && strstr(path, "/archive")) {
        const dedup_unit *hit = NULL;
        const char *qwant = strstr(path, "?want=");
        const char *rng = g_stub.head ? strstr(g_stub.head, "Range: bytes=") : NULL;
        int is_manifest_range = 0;
        for (k = 0; k < g_dstore.nunits; k++)
            if (!strncmp(path + 11, g_dstore.units[k].hash, SH_MB_HASH_HEX)) { hit = &g_dstore.units[k]; break; }
        if (!hit) { stub_json(s, 404, "{\"error\":\"not found\"}"); return 1; }
        /* A closed Range: bytes=A-B without ?want= is a manifest range read (modnet_get_unit_manifest). */
        if (rng && !qwant) {
            const char *dash = strchr(rng + 13, '-');
            if (dash && dash[1] >= '0' && dash[1] <= '9') is_manifest_range = 1;
        }
        if (is_manifest_range) {
            g_dstore.manifest_range_reqs++;
            store_send_zip_ranged(s, g_stub.head, hit->full_zip, hit->full_zip_len);
            return 1;
        }
        {
            unsigned char mask_buf[256];
            size_t mask_len = 0, zlen = 0;
            unsigned char *zip;
            int is_resume = rng != NULL;
            if (qwant) mask_len = dedup_decode_b64url(qwant + 6, mask_buf, sizeof mask_buf);
            /* Only count wire payload bytes on the initial (non-resumed) download of each archive. */
            zip = dedup_build_zip(hit, qwant ? mask_buf : NULL, mask_len, &zlen, !is_resume);
            if (!zip) { stub_json(s, 500, "{\"error\":\"zip\"}"); return 1; }
            g_dstore.archive_reqs++;
            if (!is_resume && hit == &g_dstore.units[0]) g_dstore.unit0_archive_bytes += zlen;
            if (is_resume) g_dstore.resumed_206_reqs++;
            if (!is_resume && g_dstore.truncate_next_archive > 0 && zlen > 64) {
                char hdr[512];
                size_t cut = zlen / 2;
                int hn = _snprintf_s(hdr, sizeof hdr, _TRUNCATE,
                                     "HTTP/1.1 200 OK\r\nContent-Type: application/zip\r\n"
                                     "Content-Length: %zu\r\nConnection: close\r\n\r\n", zlen);
                g_dstore.truncate_next_archive--;
                send(s, hdr, hn, 0);
                send(s, (const char *)zip, (int)cut, 0);
                free(zip);
                return 1;
            }
            store_send_zip_ranged(s, g_stub.head, zip, zlen);
            free(zip);
            if (g_dstore.cancel_after_archives > 0 && g_dstore.cancel_flag &&
                g_dstore.archive_reqs >= g_dstore.cancel_after_archives) {
                InterlockedExchange(g_dstore.cancel_flag, 1);
            }
            return 1;
        }
    }
    if (!strcmp(method, "GET") && !strncmp(path, "/mods/blob/", 11)) {
        char sha[SH_MB_HASH_HEX + 1];
        if (strlen(path + 11) >= SH_MB_HASH_HEX) {
            memcpy(sha, path + 11, SH_MB_HASH_HEX);
            sha[SH_MB_HASH_HEX] = 0;
            g_dstore.blob_reqs++;
            for (k = 0; k < g_dstore.nunits; k++) {
                size_t f;
                for (f = 0; f < g_dstore.units[k].nfiles; f++) {
                    if (!strcmp(g_dstore.units[k].files[f].sha, sha)) {
                        g_dstore.wire_payload_bytes += g_dstore.units[k].files[f].len;
                        dedup_record_sha(sha, g_dstore.units[k].files[f].len, 1);
                        stub_send_ex(s, 200, "application/octet-stream",
                                     g_dstore.units[k].files[f].bytes, g_dstore.units[k].files[f].len, 0);
                        return 1;
                    }
                }
            }
        }
        stub_json(s, 404, "{\"error\":\"not found\"}");
        return 1;
    }
    return 0;
}

static void dedup_store_free(void)
{
    size_t k, f;
    for (k = 0; k < g_dstore.nunits; k++) {
        free(g_dstore.units[k].manifest);
        free(g_dstore.units[k].full_zip);
        for (f = 0; f < g_dstore.units[k].nfiles; f++) {
            free(g_dstore.units[k].files[f].path);
            free(g_dstore.units[k].files[f].bytes);
        }
        free(g_dstore.units[k].files);
    }
    free(g_dstore.shas);
    memset(&g_dstore, 0, sizeof g_dstore);
}

typedef struct prog_trace {
    unsigned long long prev_done, prev_total;
    unsigned prev_pct;
    int samples, regressed_done, regressed_total, regressed_pct, exceeded_total;
} prog_trace;

static void trace_progress(void *ctx, unsigned long long done, unsigned long long total)
{
    prog_trace *t = (prog_trace *)ctx;
    unsigned pct = total > 0 ? (unsigned)(done * 100ull / total) : 0;
    if (total > 0 && done > total) t->exceeded_total = 1;
    if (t->samples) {
        if (done < t->prev_done) t->regressed_done = 1;
        if (total < t->prev_total) t->regressed_total = 1;
        if (pct < t->prev_pct) t->regressed_pct = 1;
    }
    t->prev_done = done;
    t->prev_total = total;
    t->prev_pct = pct;
    t->samples++;
}

static void test_dedup_and_resilience(const char *top)
{
    char pack[MAX_PATH * 2], mods[MAX_PATH * 2], ws_root[MAX_PATH * 2], ws_rel[MAX_PATH * 3], url[64];
    sh_mb_bundle b;
    sh_unit rel_unit;
    sh_unit map_units[DEDUP_NUNITS];
    const char *roots[DEDUP_NUNITS], *hashes[DEDUP_NUNITS], *placed[DEDUP_NUNITS];
    char placed_buf[DEDUP_NUNITS][64], obj_name[32];
    sh_modmanifest_row row;
    sh_modmanifest_list list;
    modnet_io io;
    size_t i, f;
    unsigned long long unique_total_bytes = 0;
    char shared_big_sha[SH_MB_HASH_HEX + 1] = "", dup_sha[SH_MB_HASH_HEX + 1] = "";
    unsigned long long shared_big_size = 0;
    int complete = 0;

    printf("-- audit #129: Workshop-to-map 0-byte dedup, cross-unit dedup, >16-unit monotonic progress, 404 fallback, cancel+resume, truncated-stream retry\n");
    memset(&g_dstore, 0, sizeof g_dstore);
    memset(&rel_unit, 0, sizeof rel_unit);
    memset(map_units, 0, sizeof map_units);
    _snprintf_s(pack, sizeof pack, _TRUNCATE, "%s\\dedup\\author", top);
    _snprintf_s(g_dstore.tmp_dir, sizeof g_dstore.tmp_dir, _TRUNCATE, "%s\\dedup\\tmp", top);
    mt_mkdirs_for(g_dstore.tmp_dir);
    CreateDirectoryA(g_dstore.tmp_dir, NULL);

    /* Build a mod with 24 placed objects all referencing one large 64 KB shared blob, plus obj00 referencing two
     * distinct paths with identical content (intra-unit duplicate SHA-256). */
    mt_write(pack, "mod.json", "{\"name\":\"Dedup Pack\"}\n");
    put_binary(pack, "images\\shared_big.bimage", NULL, 65536, 99);
    put_binary(pack, "images\\dup_a.bimage", NULL, 4096, 77);
    put_binary(pack, "images\\dup_b.bimage", NULL, 4096, 77);   /* exact same bytes/SHA-256 as dup_a */
    for (i = 0; i < DEDUP_NUNITS; i++) {
        char rel[MAX_PATH], text[1024], spell[128];
        _snprintf_s(obj_name, sizeof obj_name, _TRUNCATE, "obj%02zu", i);
        _snprintf_s(rel, sizeof rel, _TRUNCATE, "entities\\%s.decl", obj_name);
        _snprintf_s(text, sizeof text, _TRUNCATE,
                    "{\n\tinherit = \"snapmaps/props/crate\";\n\tedit = {\n\t\trenderModelInfo = {\n"
                    "\t\t\tmodel = \"mods/" SALT "/models/%s.lwo\";\n\t\t}\n\t}\n}\n", obj_name);
        mt_write(pack, rel, text);
        _snprintf_s(rel, sizeof rel, _TRUNCATE, "meshes\\models\\%s.bmodel", obj_name);
        _snprintf_s(spell, sizeof spell, _TRUNCATE, "mods/" SALT "/%s_skin", obj_name);
        put_binary(pack, rel, spell, 1024 + i * 64, (unsigned)(i + 1));
        _snprintf_s(rel, sizeof rel, _TRUNCATE, "materials\\%s_skin.decl", obj_name);
        if (i == 0) {
            _snprintf_s(text, sizeof text, _TRUNCATE,
                        "{\ndiffusemap\t\"mods/" SALT "/shared_big.tga\"\n"
                        "bumpmap\t\"mods/" SALT "/dup_a.tga\"\n"
                        "specularmap\t\"mods/" SALT "/dup_b.tga\"\n}\n");
        } else {
            _snprintf_s(text, sizeof text, _TRUNCATE,
                        "{\ndiffusemap\t\"mods/" SALT "/shared_big.tga\"\n"
                        "bumpmap\t\"mods/" SALT "/%s_d.tga\"\n}\n", obj_name);
            {
                char irel[MAX_PATH];
                _snprintf_s(irel, sizeof irel, _TRUNCATE, "images\\%s_d.bimage", obj_name);
                put_binary(pack, irel, NULL, 2048 + i * 32, (unsigned)(i + 50));
            }
        }
        mt_write(pack, rel, text);
    }
    if (!build(pack, &b)) return;
    {
        sh_unit_env env;
        char *why = NULL;
        memset(&env, 0, sizeof env);
        env.game = game_where;
        CHECK(sh_unit_release(&b, pack, &env, &rel_unit, &why));
        free(why);
    }
    for (i = 0; i < b.file_count; i++) {
        if (!b.files[i].path) continue;
        if (!strcmp(b.files[i].path, "images/shared_big.bimage")) {
            strcpy_s(shared_big_sha, sizeof shared_big_sha, b.files[i].blob);
            shared_big_size = b.files[i].size;
        } else if (!strcmp(b.files[i].path, "images/dup_a.bimage")) {
            strcpy_s(dup_sha, sizeof dup_sha, b.files[i].blob);
        }
    }
    CHECK(shared_big_sha[0] != 0 && dup_sha[0] != 0);

    for (i = 0; i < DEDUP_NUNITS; i++) {
        dedup_unit *du = &g_dstore.units[i];
        mpj *doc;
        const mpj *files;
        int fi;
        _snprintf_s(placed_buf[i], sizeof placed_buf[i], _TRUNCATE, "mods/" SALT "/obj%02zu", i);
        placed[i] = placed_buf[i];
        if (!unit(&b, pack, placed_buf[i], &map_units[i])) { sh_mb_free(&b); dedup_store_free(); return; }
        roots[i] = map_units[i].root;
        hashes[i] = map_units[i].hash;
        strcpy_s(du->hash, sizeof du->hash, map_units[i].hash);
        du->manifest = sh_textn(map_units[i].manifest, map_units[i].manifest_len);
        du->manifest_len = map_units[i].manifest_len;
        doc = mpj_parse(du->manifest, du->manifest_len);
        files = doc ? mpj_get(doc, "files") : NULL;
        CHECK(files && files->type == MPJ_ARR && files->n > 0);
        du->nfiles = files ? (size_t)files->n : 0;
        du->files = du->nfiles ? (dedup_file *)calloc(du->nfiles, sizeof *du->files) : NULL;
        for (fi = 0; files && fi < files->n; fi++) {
            const mpj *p = mpj_get(files->items[fi], "path"), *s = mpj_get(files->items[fi], "sha256");
            char full[MAX_PATH * 3], *sl;
            du->files[fi].path = sh_text(p->text);
            strcpy_s(du->files[fi].sha, sizeof du->files[fi].sha, s->text);
            _snprintf_s(full, sizeof full, _TRUNCATE, "%s\\%s", pack, p->text);
            for (sl = full; *sl; sl++) if (*sl == '/') *sl = '\\';
            du->files[fi].bytes = sh_mb_read_file(full, 1u << 24, &du->files[fi].len);
            CHECK(du->files[fi].bytes != NULL);
            dedup_record_sha(du->files[fi].sha, du->files[fi].len, 0);
        }
        mpj_free(doc);
        du->full_zip = dedup_build_zip(du, NULL, 0, &du->full_zip_len, 0);
        CHECK(du->full_zip != NULL);
    }
    g_dstore.nunits = DEDUP_NUNITS;
    /* Also register the whole-mod Workshop release unit so sh_cache_fetch_unit can test 4-way parallel ?want= splits. */
    {
        dedup_unit *ru = &g_dstore.units[g_dstore.nunits++];
        mpj *doc;
        const mpj *files;
        int fi;
        strcpy_s(ru->hash, sizeof ru->hash, rel_unit.hash);
        ru->manifest = sh_textn(rel_unit.manifest, rel_unit.manifest_len);
        ru->manifest_len = rel_unit.manifest_len;
        doc = mpj_parse(ru->manifest, ru->manifest_len);
        files = doc ? mpj_get(doc, "files") : NULL;
        CHECK(files && files->type == MPJ_ARR && files->n > 24);
        ru->nfiles = files ? (size_t)files->n : 0;
        ru->files = ru->nfiles ? (dedup_file *)calloc(ru->nfiles, sizeof *ru->files) : NULL;
        for (fi = 0; files && fi < files->n; fi++) {
            const mpj *p = mpj_get(files->items[fi], "path"), *s = mpj_get(files->items[fi], "sha256");
            char full[MAX_PATH * 3], *sl;
            ru->files[fi].path = sh_text(p->text);
            strcpy_s(ru->files[fi].sha, sizeof ru->files[fi].sha, s->text);
            _snprintf_s(full, sizeof full, _TRUNCATE, "%s\\%s", pack, p->text);
            for (sl = full; *sl; sl++) if (*sl == '/') *sl = '\\';
            ru->files[fi].bytes = sh_mb_read_file(full, 1u << 24, &ru->files[fi].len);
            CHECK(ru->files[fi].bytes != NULL);
            dedup_record_sha(ru->files[fi].sha, ru->files[fi].len, 0);
        }
        mpj_free(doc);
        ru->full_zip = dedup_build_zip(ru, NULL, 0, &ru->full_zip_len, 0);
        CHECK(ru->full_zip != NULL);
    }
    for (i = 0; i < g_dstore.nshas; i++) unique_total_bytes += g_dstore.shas[i].size;
    CHECK(unique_total_bytes > 65536);

    memset(&row, 0, sizeof row);
    strcpy_s(row.salt, sizeof row.salt, SALT);
    CHECK(sh_modmanifest_row_pin(&row, roots, hashes, DEDUP_NUNITS));
    CHECK(sh_modmanifest_row_set_name(&row, "Dedup Pack"));

    CHECK(stub_start() > 0);
    g_stub.route = dedup_route;
    g_stub.stream = NULL;
    stub_url(url, sizeof url);
    CHECK(modnet_set_base_url(url));
    memset(&io, 0, sizeof io);

    /* 1. Workshop-to-map 0-byte dedup (cached blobs from 1-unit Workshop release -> 0 archive/blob downloads on 24-unit map). */
    _snprintf_s(mods, sizeof mods, _TRUNCATE, "%s\\dedup\\ws-cached\\mods", top);
    mt_mkdirs_for(mods);
    CreateDirectoryA(mods, NULL);
    sh_cache_set_mods_root(mods);
    sh_cache_set_local(NULL, NULL);
    download(&rel_unit, &b, pack, 1);   /* stage ONLY the 1 Workshop release unit + its blobs */
    CHECK(sh_cache_unit_state(map_units[0].hash, NULL, NULL, NULL) == -1);
    dedup_reset_counters();
    memset(&list, 0, sizeof list);
    CHECK(sh_modmanifest_list_add(&list, &row));
    sh_cache_note_rows(&list, (char *const *)placed, DEDUP_NUNITS);
    CHECK(sh_cache_prepare(row.build, &io) == 0);
    CHECK(g_dstore.manifest_batch_reqs == 1);
    CHECK(g_dstore.archive_reqs == 0 && g_dstore.blob_reqs == 0 && g_dstore.wire_payload_bytes == 0);
    CHECK(sh_cache_composed(row.build, &complete) && complete == 1);
    sh_modmanifest_list_free(&list);

    /* Two pinned views share one root. Fetch both with a single plan for the
     * union, reuse the physical Workshop cache, and compose each view. */
    {
        char builds[2][65];
        _snprintf_s(mods, sizeof mods, _TRUNCATE, "%s\\dedup\\map-batch\\mods", top);
        mt_mkdirs_for(mods);
        CreateDirectoryA(mods, NULL);
        sh_cache_set_mods_root(mods);
        sh_cache_set_local(NULL, NULL);
        download(&rel_unit, &b, pack, 1);
        for (int j = 0; j < 2; j++) {
            sh_modmanifest_row view = {0};
            size_t off = j ? DEDUP_NUNITS / 2 : 0;
            strcpy_s(view.salt, sizeof view.salt, SALT);
            CHECK(sh_modmanifest_row_pin(&view, roots + off, hashes + off, DEDUP_NUNITS / 2 + (j ? 0 : 1)));
            CHECK(sh_modmanifest_row_set_name(&view, "Shared pack"));
            strcpy_s(builds[j], 65, view.build);
            memset(&list, 0, sizeof list);
            CHECK(sh_modmanifest_list_add(&list, &view));
            sh_cache_note_rows(&list, (char *const *)placed, DEDUP_NUNITS);
            sh_modmanifest_list_free(&list);
            sh_modmanifest_row_free(&view);
        }
        g_dstore.use_plan = 1;
        CHECK(sh_cache_prepare_rows(builds, 2, &io) == 0);
        CHECK(g_dstore.plan_count == 1 && !g_dstore.archive_reqs && !g_dstore.blob_reqs);
        CHECK(sh_cache_composed(builds[0], &complete) && complete);
        CHECK(sh_cache_composed(builds[1], &complete) && complete);
        g_dstore.use_plan = 0;
    }

    /* 1b. Active workshop\ release folder read-only local fallback (empty cache\content\files\, blobs in workshop\<id>\r-<16hex>\). */
    _snprintf_s(mods, sizeof mods, _TRUNCATE, "%s\\dedup\\ws-local\\mods", top);
    _snprintf_s(ws_root, sizeof ws_root, _TRUNCATE, "%s\\dedup\\ws-local\\workshop", top);
    _snprintf_s(ws_rel, sizeof ws_rel, _TRUNCATE, "%s\\" SALT "\\r-%.16s", ws_root, rel_unit.hash);
    mt_mkdirs_for(mods);
    CreateDirectoryA(mods, NULL);
    mt_mkdirs_for(ws_rel);
    {
        sh_mb_bundle ws_b;
        char *why = NULL, *sub_json, *found;
        memset(&ws_b, 0, sizeof ws_b);
        CHECK(sh_unit_materialize_release(rel_unit.manifest, rel_unit.manifest_len, folder_source, pack, &g_game, ws_rel, &ws_b, &why));
        free(why);
        sh_mb_free(&ws_b);
        sub_json = sh_textf("{\"" SALT "\":{\"state\":\"subscribed\",\"active\":{\"seq\":1,\"unit\":\"%s\"}}}", rel_unit.hash);
        CHECK(sub_json && sh_mb_record_put(mods, "subscriptions", sub_json));
        free(sub_json);
        sh_cache_set_mods_root(mods);
        sh_cache_local_changed();
        found = sh_cache_file_source(shared_big_sha, shared_big_size);
        CHECK(found != NULL && strstr(found, "workshop\\" SALT "\\r-") != NULL);
        free(found);
        dedup_reset_counters();
        memset(&list, 0, sizeof list);
        CHECK(sh_modmanifest_list_add(&list, &row));
        sh_cache_note_rows(&list, (char *const *)placed, DEDUP_NUNITS);
        CHECK(sh_cache_prepare(row.build, &io) == 0);
        CHECK(g_dstore.manifest_batch_reqs == 0 && g_dstore.archive_reqs == 0 && g_dstore.blob_reqs == 0 && g_dstore.wire_payload_bytes == 0);
        CHECK(sh_cache_composed(row.build, &complete) && complete == 1);
        sh_modmanifest_list_free(&list);
    }

    {
        char files[MAX_PATH * 3];
        _snprintf_s(files, sizeof files, _TRUNCATE, "%s\\content\\files", mt_cache_dir(mods));
        CHECK(count_files(files) == 0);
    }

    /* 1c. A publisher serialized a unit differently, so this subscriber needs its manifest
     * even though the active release has every file. Only metadata crosses the wire. */
    {
        sh_modmanifest_row remote = {0};
        dedup_unit *du = &g_dstore.units[0];
        char *original = du->manifest;
        const char *hash = du->hash;
        char files[MAX_PATH * 3];
        du->manifest = sh_textf("%s\n", original);
        du->manifest_len = strlen(du->manifest);
        sh_mb_sha256_hex(du->manifest, du->manifest_len, du->hash);
        strcpy_s(remote.salt, sizeof remote.salt, SALT);
        CHECK(sh_modmanifest_row_pin(&remote, roots, &hash, 1));
        CHECK(sh_modmanifest_list_add(&list, &remote));
        sh_cache_note_rows(&list, (char *const *)placed, 1);
        dedup_reset_counters();
        CHECK(sh_cache_prepare(remote.build, &io) == 0);
        CHECK(sh_cache_composed(remote.build, &complete) && complete);
        CHECK(g_dstore.manifest_batch_reqs == 1 && !g_dstore.archive_reqs && !g_dstore.blob_reqs && !g_dstore.wire_payload_bytes);
        _snprintf_s(files, sizeof files, _TRUNCATE, "%s\\content\\files", mt_cache_dir(mods));
        CHECK(count_files(files) == 0);
        sh_modmanifest_list_free(&list);
        sh_modmanifest_row_free(&remote);
        free(du->manifest);
        du->manifest = original;
        du->manifest_len = map_units[0].manifest_len;
        strcpy_s(du->hash, sizeof du->hash, map_units[0].hash);
    }

    /* 2. Cross-unit + intra-unit blob dedup (cold cache) + >16-unit monotonic progress (24 units). */
    _snprintf_s(mods, sizeof mods, _TRUNCATE, "%s\\dedup\\cold\\mods", top);
    mt_mkdirs_for(mods);
    CreateDirectoryA(mods, NULL);
    sh_cache_set_mods_root(mods);
    sh_cache_local_changed();
    dedup_reset_counters();
    {
        prog_trace pt;
        memset(&pt, 0, sizeof pt);
        io.progress = trace_progress;
        io.context = &pt;
        memset(&list, 0, sizeof list);
        CHECK(sh_modmanifest_list_add(&list, &row));
        sh_cache_note_rows(&list, (char *const *)placed, DEDUP_NUNITS);
        CHECK(sh_cache_prepare(row.build, &io) == 0);
        CHECK(sh_cache_composed(row.build, &complete) && complete == 1);
        CHECK(g_dstore.manifest_batch_reqs == 1);
        CHECK(dedup_sha_served(shared_big_sha) == 1);   /* shared across 24 units -> downloaded ONCE */
        CHECK(dedup_sha_served(dup_sha) == 1);          /* duplicated at 2 paths in obj00 -> downloaded ONCE */
        for (i = 0; i < g_dstore.nshas; i++) CHECK(g_dstore.shas[i].served == 1);
        CHECK(g_dstore.wire_payload_bytes == unique_total_bytes);
        /* Balanced LPT carrier assignment: 64 KB shared_big is NOT dumped onto unit 0 (which already carries 4 KB dup_a). */
        CHECK(g_dstore.unit0_archive_bytes > 0 && g_dstore.unit0_archive_bytes < 20000ull);
        CHECK(pt.samples > 1 && !pt.regressed_done && !pt.regressed_total && !pt.regressed_pct && !pt.exceeded_total);
        CHECK(pt.prev_done == unique_total_bytes && pt.prev_total == unique_total_bytes);
        sh_modmanifest_list_free(&list);
        io.progress = NULL;
        io.context = NULL;
    }

    /* 3. Backward compatibility fallback: POST /mods/units/manifests returns 404 -> parallel modnet_get_unit_manifest. */
    _snprintf_s(mods, sizeof mods, _TRUNCATE, "%s\\dedup\\fallback404\\mods", top);
    mt_mkdirs_for(mods);
    CreateDirectoryA(mods, NULL);
    sh_cache_set_mods_root(mods);
    sh_cache_local_changed();
    dedup_reset_counters();
    g_dstore.fail_batch_status = 404;
    memset(&list, 0, sizeof list);
    CHECK(sh_modmanifest_list_add(&list, &row));
    sh_cache_note_rows(&list, (char *const *)placed, DEDUP_NUNITS);
    CHECK(sh_cache_prepare(row.build, &io) == 0);
    CHECK(sh_cache_composed(row.build, &complete) && complete == 1);
    CHECK(g_dstore.manifest_batch_reqs == 1 && g_dstore.manifest_range_reqs >= DEDUP_NUNITS * 2);
    CHECK(dedup_sha_served(shared_big_sha) == 1 && dedup_sha_served(dup_sha) == 1);
    CHECK(g_dstore.wire_payload_bytes == unique_total_bytes);
    sh_modmanifest_list_free(&list);

    /* 4. Cancel + resume: cancel mid-download -> manifests already persisted, resume skips committed manifests & blobs. */
    _snprintf_s(mods, sizeof mods, _TRUNCATE, "%s\\dedup\\cancel\\mods", top);
    mt_mkdirs_for(mods);
    CreateDirectoryA(mods, NULL);
    sh_cache_set_mods_root(mods);
    sh_cache_local_changed();
    dedup_reset_counters();
    {
        volatile long cancel = 0;
        unsigned long long run1_bytes = 0, run2_bytes = 0;
        g_dstore.cancel_after_archives = 6;
        g_dstore.cancel_flag = &cancel;
        io.cancel = &cancel;
        memset(&list, 0, sizeof list);
        CHECK(sh_modmanifest_list_add(&list, &row));
        sh_cache_note_rows(&list, (char *const *)placed, DEDUP_NUNITS);
        CHECK(sh_cache_prepare(row.build, &io) == MODNET_E_CANCELLED);
        run1_bytes = g_dstore.wire_payload_bytes;
        /* Phase A persisted every manifest before archive downloads began. */
        for (i = 0; i < DEDUP_NUNITS; i++) CHECK(sh_cache_manifest_exists(map_units[i].hash) == 1);
        /* Resume: 0 manifest requests and only remaining blobs downloaded. */
        dedup_reset_counters();
        cancel = 0;
        CHECK(sh_cache_prepare(row.build, &io) == 0);
        run2_bytes = g_dstore.wire_payload_bytes;
        CHECK(g_dstore.manifest_batch_reqs == 0 && g_dstore.manifest_range_reqs == 0);
        CHECK(run1_bytes > 0 && run2_bytes > 0 && run2_bytes < unique_total_bytes);
        CHECK(sh_cache_composed(row.build, &complete) && complete == 1);
        sh_modmanifest_list_free(&list);
        io.cancel = NULL;
    }

    /* 5. Truncated stream (MODNET_E_PROTOCOL) retry + HTTP 206 resume recovery. */
    _snprintf_s(mods, sizeof mods, _TRUNCATE, "%s\\dedup\\trunc\\mods", top);
    mt_mkdirs_for(mods);
    CreateDirectoryA(mods, NULL);
    sh_cache_set_mods_root(mods);
    sh_cache_local_changed();
    dedup_reset_counters();
    {
        sh_modmanifest_row one_row;
        const char *one_roots[1] = { roots[0] }, *one_hashes[1] = { hashes[0] }, *one_placed[1] = { placed[0] };
        memset(&one_row, 0, sizeof one_row);
        strcpy_s(one_row.salt, sizeof one_row.salt, SALT);
        CHECK(sh_modmanifest_row_pin(&one_row, one_roots, one_hashes, 1));
        CHECK(sh_modmanifest_row_set_name(&one_row, "Dedup Pack"));
        g_dstore.truncate_next_archive = 1;
        memset(&list, 0, sizeof list);
        CHECK(sh_modmanifest_list_add(&list, &one_row));
        sh_cache_note_rows(&list, (char *const *)one_placed, 1);
        CHECK(sh_cache_prepare(one_row.build, &io) == 0);
        CHECK(g_dstore.resumed_206_reqs >= 1);
        CHECK(sh_cache_composed(one_row.build, &complete) && complete == 1);
        sh_modmanifest_list_free(&list);
        sh_modmanifest_row_free(&one_row);
    }

    /* 6. Tier 0B offline local cryptographic derivation from author mods\ folder (even with unreachable HTTP store)
     *    + fail-safe Tier 1 fallback when one local object drifted after publish! */
    {
        char author_mods[MAX_PATH * 2], author_mod_dir[MAX_PATH * 2];
        sh_mb_bundle local_b;
        char *why = NULL;
        size_t u;
        _snprintf_s(author_mods, sizeof author_mods, _TRUNCATE, "%s\\dedup\\tier0b\\mods", top);
        _snprintf_s(author_mod_dir, sizeof author_mod_dir, _TRUNCATE, "%s\\dedup_pack", author_mods);
        mt_mkdirs_for(author_mod_dir);
        /* Materialize an identical built mod folder inside mods\dedup_pack using sh_unit_materialize_release. */
        memset(&local_b, 0, sizeof local_b);
        CHECK(sh_unit_materialize_release(rel_unit.manifest, rel_unit.manifest_len, folder_source, pack, &g_game,
                                          author_mod_dir, &local_b, &why));
        free(why); why = NULL;
        sh_mb_free(&local_b);

        /* 6a. Completely unreachable store (127.0.0.1:9): Tier 0B derives all 24 unit manifests locally (0 HTTP)! */
        CHECK(modnet_set_base_url("http://127.0.0.1:9/"));
        sh_cache_set_mods_root(author_mods);
        sh_cache_local_changed();
        dedup_reset_counters();
        for (u = 0; u < DEDUP_NUNITS; u++) CHECK(sh_cache_unit_state(map_units[u].hash, NULL, NULL, NULL) == -1);
        memset(&list, 0, sizeof list);
        CHECK(sh_modmanifest_list_add(&list, &row));
        sh_cache_note_rows(&list, (char *const *)placed, DEDUP_NUNITS);
        CHECK(sh_cache_prepare(row.build, &io) == 0);
        CHECK(sh_cache_composed(row.build, &complete) && complete == 1);
        for (u = 0; u < DEDUP_NUNITS; u++) CHECK(sh_cache_unit_state(map_units[u].hash, NULL, NULL, NULL) == 1);
        CHECK(g_dstore.manifest_batch_reqs == 0 && g_dstore.archive_reqs == 0 && g_dstore.blob_reqs == 0);
        sh_modmanifest_list_free(&list);

        /* A same-size edit invalidates the existing complete view. Repair only that file, then
         * remove cache duplicates without orphaning the repaired pin. */
        {
            char files[MAX_PATH * 3], target[MAX_PATH * 3], *found;
            sh_cache_sweep_stats preview, swept;
            dedup_unit *du = &g_dstore.units[3];
            dedup_file *decl = NULL;
            size_t k;
            _snprintf_s(files, sizeof files, _TRUNCATE, "%s\\content\\files", mt_cache_dir(author_mods));
            CHECK(count_files(files) == 0);
            _snprintf_s(target, sizeof target, _TRUNCATE, "%s\\entities\\obj03.decl", author_mod_dir);
            for (k = 0; k < du->nfiles; k++)
                if (!strcmp(du->files[k].path, "entities/obj03.decl")) decl = &du->files[k];
            CHECK(decl && decl->len);
            if (decl && decl->len) {
                char *edit = sh_textn((const char *)decl->bytes, decl->len);
                edit[0] ^= 1;
                CHECK(SetFileAttributesA(target, FILE_ATTRIBUTE_NORMAL) && DeleteFileA(target));
                CHECK(sh_cache_composed(row.build, &complete) && !complete);
                mt_put_file(target, edit, decl->len);
                free(edit);
                CHECK(sh_cache_composed(row.build, &complete) && !complete);
                CHECK(modnet_set_base_url(url));
                dedup_reset_counters();
                CHECK(sh_cache_prepare(row.build, &io) == 0);
                CHECK(sh_cache_composed(row.build, &complete) && complete);
                CHECK(g_dstore.wire_payload_bytes == decl->len && dedup_sha_served(decl->sha) == 1);
                CHECK(count_files(files) == 1);
                found = sh_cache_file_source(shared_big_sha, shared_big_size);
                CHECK(found && strstr(found, author_mod_dir));
                free(found);

                download(&map_units[0], &b, pack, 1);
                CHECK(count_files(files) > 1);
                sh_cache_set_map_folders(author_mods, author_mods);
                sh_modmanifest_reset();
                CHECK(sh_modmanifest_current_add_row(&row) == 1);
                sh_cache_preview_clear(&preview);
                CHECK(preview.bytes_kept == decl->len && preview.bytes_removed > 0 && !preview.unreadable);
                CHECK(sh_cache_sweep_kept(1, &swept) && swept.bytes_kept == decl->len &&
                      swept.bytes_removed == preview.bytes_removed && count_files(files) == 1);
                CHECK(sh_cache_composed(row.build, &complete) && complete);
                mt_put_file(target, decl->bytes, decl->len);
                sh_cache_local_changed();
                CHECK(sh_cache_sweep_kept(1, &swept) && !swept.bytes_kept && swept.bytes_removed == decl->len);
                CHECK(count_files(files) == 0 && sh_cache_composed(row.build, &complete) && complete);
                sh_modmanifest_reset();
                sh_cache_set_map_folders(NULL, NULL);
            }
        }

        /* 6b. Drift obj03 in a fresh mods\ folder: 23 unchanged units derive locally via Tier 0B, and ONLY the 1 drifted
         *     unit (obj03) falls through to Tier 1 HTTP manifest fetch + 1 masked archive download! */
        _snprintf_s(author_mods, sizeof author_mods, _TRUNCATE, "%s\\dedup\\tier0b-drift\\mods", top);
        _snprintf_s(author_mod_dir, sizeof author_mod_dir, _TRUNCATE, "%s\\dedup_pack", author_mods);
        mt_mkdirs_for(author_mod_dir);
        memset(&local_b, 0, sizeof local_b);
        CHECK(sh_unit_materialize_release(rel_unit.manifest, rel_unit.manifest_len, folder_source, pack, &g_game,
                                          author_mod_dir, &local_b, &why));
        free(why); why = NULL;
        sh_mb_free(&local_b);
        /* Edit obj03.decl on disk and rebuild + write manifest so obj03's local unit hash differs from row's pinned hash. */
        mt_write(author_mod_dir, "entities\\obj03.decl",
                 "{\n\tinherit = \"snapmaps/props/barrel\";\n\tedit = {\n\t\trenderModelInfo = {\n"
                 "\t\t\tmodel = \"mods/" SALT "/models/obj03.lwo\";\n\t\t}\n\t}\n}\n");
        CHECK(build(author_mod_dir, &local_b));
        CHECK(sh_mb_write(&local_b, author_mod_dir, &why));
        free(why); why = NULL;
        sh_mb_free(&local_b);

        CHECK(modnet_set_base_url(url));
        sh_cache_set_mods_root(author_mods);
        sh_cache_local_changed();
        dedup_reset_counters();
        memset(&list, 0, sizeof list);
        CHECK(sh_modmanifest_list_add(&list, &row));
        sh_cache_note_rows(&list, (char *const *)placed, DEDUP_NUNITS);
        CHECK(sh_cache_prepare(row.build, &io) == 0);
        CHECK(sh_cache_composed(row.build, &complete) && complete == 1);
        /* 23 units derived locally (0 network); ONLY the 1 drifted unit (obj03) asked in POST /mods/units/manifests! */
        CHECK(g_dstore.manifest_batch_reqs == 1 && g_dstore.last_manifest_batch_count == 1);
        CHECK(g_dstore.archive_reqs == 1 && g_dstore.blob_reqs == 0);
        sh_modmanifest_list_free(&list);
    }

    /* 7. 4-way parallel disjoint ?want= archive split for large single-unit sh_cache_fetch_unit (Workshop subscribe). */
    _snprintf_s(mods, sizeof mods, _TRUNCATE, "%s\\dedup\\split4\\mods", top);
    mt_mkdirs_for(mods);
    CreateDirectoryA(mods, NULL);
    sh_cache_set_mods_root(mods);
    sh_cache_local_changed();
    sh_cache_set_parallel_archive_threshold(1024);
    dedup_reset_counters();
    {
        sh_cache_fetch_stats fst;
        prog_trace pt;
        memset(&fst, 0, sizeof fst);
        memset(&pt, 0, sizeof pt);
        io.progress = trace_progress;
        io.context = &pt;
        CHECK(sh_cache_fetch_unit(rel_unit.hash, &io, &fst) == 0);
        io.progress = NULL;
        io.context = NULL;
        sh_cache_set_parallel_archive_threshold(0);
        CHECK(fst.archive == 1 && g_dstore.archive_reqs == 4);
        for (i = 0; i < g_dstore.nshas; i++) CHECK(g_dstore.shas[i].served == 1);
        CHECK(sh_cache_unit_state(rel_unit.hash, NULL, NULL, NULL) == 1);
        CHECK(!pt.regressed_done && !pt.regressed_total && !pt.exceeded_total);
    }

    stub_stop();
    CHECK(modnet_set_base_url(NULL));
    sh_cache_set_mods_root(NULL);
    sh_modmanifest_row_free(&row);
    sh_unit_free(&rel_unit);
    for (i = 0; i < DEDUP_NUNITS; i++) sh_unit_free(&map_units[i]);
    sh_mb_free(&b);
    dedup_store_free();
    (void)f;
}

static void rawmap_paths(void *ctx, const char *path, const char *json, size_t len)
{
    int *found = (int *)ctx;
    sh_modmanifest_list rows = {0};
    if (sh_modmanifest_read(json, len, &rows, NULL)) {
        if (!strcmp(path, "rawmaps\\Updated saves\\Migrated Alpha.json")) *found |= 1;
        else if (!strcmp(path, "maps\\.local\\76561198000000002\\1\\direct.json")) *found |= 2;
        else if (!strcmp(path, "rawmaps\\work_with_comment.json")) *found |= 4;
        else *found |= 8;
    }
    sh_modmanifest_list_free(&rows);
}

typedef struct mig_report_ctx {
    int lines;
    int crate_rows, barrel_rows, support_rows;
    char storage[256];
} mig_report_ctx;

static void mig_report_line(void *context, const char *line, const char *row)
{
    mig_report_ctx *c = (mig_report_ctx *)context;
    if (!row) {
        strcpy_s(c->storage, sizeof c->storage, line ? line : "");
        return;
    }
    c->lines++;
    if (line && strstr(line, "Pack Alpha")) c->crate_rows++;
    if (line && strstr(line, "Pack Beta")) c->barrel_rows++;
    if (line && strstr(line, "Pack Support")) c->support_rows++;
}

static void test_migration_sweep_recovery_and_empty_view(const char *top)
{
    char pack[MAX_PATH * 2], user_root[MAX_PATH * 2], mods[MAX_PATH * 2];
    char saved[MAX_PATH * 2], played[MAX_PATH * 2], saves[MAX_PATH * 2];
    char path[MAX_PATH * 3], zip_path[MAX_PATH * 3], err[128];
    sh_mb_bundle b;
    sh_unit u_crate = {0}, u_barrel = {0}, u_support = {0}, u_map = {0}, u_rule = {0}, u_orphan = {0};
    sh_modmanifest_row r_crate = {0}, r_barrel = {0}, r_support = {0};
    sh_modmanifest_list list = {0};
    sh_cache_sweep_stats st;
    const char *body = "{\"entities\":[]}";
    char *map_json = NULL, *why = NULL;
    size_t len = 0, i;
    int complete = 0;

    printf("-- migrated .local redirects & rawmaps/*.json kept by sweep/report, Tier 0B/0C recovery, minimal empty view\n");
    _snprintf_s(pack, sizeof pack, _TRUNCATE, "%s\\mig-fix\\author", top);
    _snprintf_s(user_root, sizeof user_root, _TRUNCATE, "%s\\mig-fix\\user", top);
    _snprintf_s(mods, sizeof mods, _TRUNCATE, "%s\\mods", user_root);
    _snprintf_s(saved, sizeof saved, _TRUNCATE, "%s\\mig-fix\\saved-maps", top);
    _snprintf_s(played, sizeof played, _TRUNCATE, "%s\\mig-fix\\published-maps", top);
    _snprintf_s(saves, sizeof saves, _TRUNCATE, "%s\\mig-fix\\steam-saves", top);

    write_pack(pack);
    mt_write(pack, "mod.json",
             "{\n  \"name\": \"Migrated Pack\",\n"
             "  \"requirements\": { \"cvars\": { \"g_fov\": \"95\" } },\n"
             "  \"strings\": { \"en\": { \"crate_name\": \"Crate\", \"barrel_name\": \"Barrel\" } }\n}\n");
    mt_write(pack, "scripts\\global.lua", "return {}\n");
    mt_write(pack, "rules\\hard\\rule.json", "{\"name\":\"Hard Mode\",\"description\":\"Tougher\"}\n");
    mt_write(pack, "rules\\hard\\scripts\\hard.lua", "return {}\n");
    if (!build(pack, &b)) return;

    CHECK(unit(&b, pack, "entities/crate", &u_crate));
    CHECK(unit(&b, pack, "entities/barrel", &u_barrel));
    CHECK(unit(&b, pack, "support", &u_support));
    CHECK(unit(&b, pack, "map", &u_map));
    CHECK(unit(&b, pack, "rule/hard", &u_rule));

    /* Build an extra unreferenced unit to prove sweep still prunes genuine orphans. */
    {
        char opack[MAX_PATH * 2];
        sh_mb_bundle ob;
        _snprintf_s(opack, sizeof opack, _TRUNCATE, "%s\\mig-fix\\orphan-author", top);
        mt_write(opack, "mod.json", "{\"name\":\"Orphan\"}\n");
        add_object(opack, "orphan_box", 128, 99);
        CHECK(build(opack, &ob));
        CHECK(unit(&ob, opack, "entities/orphan_box", &u_orphan));
        mt_mkdirs_for(mods);
        CreateDirectoryA(mods, NULL);
        sh_cache_set_mods_root(mods);
        sh_cache_set_local(NULL, NULL);
        sh_cache_local_changed();
        download(&u_orphan, &ob, opack, 1);
        sh_mb_free(&ob);
    }

    download(&u_crate, &b, pack, 1);
    download(&u_barrel, &b, pack, 1);
    download(&u_support, &b, pack, 1);
    download(&u_map, &b, pack, 1);
    download(&u_rule, &b, pack, 1);

    /* Create 3 distinct pinned rows referenced ONLY via migrated rawmaps / .local JSON files. */
    {
        const char *rc_roots[1] = { u_crate.root }, *rc_hashes[1] = { u_crate.hash };
        const char *rb_roots[1] = { u_barrel.root }, *rb_hashes[1] = { u_barrel.hash };
        const char *rs_roots[3] = { u_support.root, u_map.root, u_rule.root };
        const char *rs_hashes[3] = { u_support.hash, u_map.hash, u_rule.hash };
        const char *placed_crate[1] = { "mods/" SALT "/crate" };
        const char *placed_barrel[1] = { "mods/" SALT "/barrel" };

        strcpy_s(r_crate.salt, sizeof r_crate.salt, SALT);
        CHECK(sh_modmanifest_row_pin(&r_crate, rc_roots, rc_hashes, 1));
        CHECK(sh_modmanifest_row_set_name(&r_crate, "Pack Alpha"));

        strcpy_s(r_barrel.salt, sizeof r_barrel.salt, SALT);
        CHECK(sh_modmanifest_row_pin(&r_barrel, rb_roots, rb_hashes, 1));
        CHECK(sh_modmanifest_row_set_name(&r_barrel, "Pack Beta"));

        strcpy_s(r_support.salt, sizeof r_support.salt, SALT);
        CHECK(sh_modmanifest_row_pin(&r_support, rs_roots, rs_hashes, 3));
        CHECK(sh_modmanifest_row_set_name(&r_support, "Pack Support"));

        load_rows(&r_crate, 1, placed_crate, 1);
        load_rows(&r_barrel, 1, placed_barrel, 1);
        load_rows(&r_support, 1, NULL, 0);
        CHECK(sh_cache_composed(r_crate.build, &complete) && complete);
        CHECK(sh_cache_composed(r_barrel.build, &complete) && complete);
        CHECK(sh_cache_composed(r_support.build, &complete) && complete);
    }

    /* Untouched pre-1.0 Steam slot SNAPMAPS0/map.decl has NO snapmap-plus carrier; saved-maps & published-maps empty. */
    CreateDirectoryA(saved, NULL);
    CreateDirectoryA(played, NULL);
    CreateDirectoryA(saves, NULL);
    mt_write(saves, "SNAPMAPS0\\map.decl", "{\"entities\":[],\"instances\":[]}");
    sh_cache_set_map_folders(saved, played);
    sh_saved_maps_set_root(saves);
    sh_modmanifest_reset();

    /* 1a. Write rawmaps/Updated saves/Migrated Alpha.json + its 4-field .local pointer JSON + companion .zip + .git + .meta.json */
    memset(&list, 0, sizeof list);
    CHECK(sh_modmanifest_list_add(&list, &r_crate));
    map_json = sh_modmanifest_write(body, strlen(body), &list, &len, err, sizeof err);
    CHECK(map_json != NULL);
    if (map_json) {
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\rawmaps\\Updated saves\\Migrated Alpha.json", user_root);
        mt_mkdirs_for(path);
        mt_put_file(path, map_json, len);
        HeapFree(GetProcessHeap(), 0, map_json);
    }
    sh_modmanifest_list_free(&list);
    mt_write(user_root, "rawmaps\\Updated saves\\.local\\76561198000000001\\0\\0123456789abcdef.json",
             "{\n  \"format\": 1,\n  \"source\": \"C:\\\\saves\\\\SNAPMAPS0\\\\map.decl\",\n"
             "  \"sha256\": \"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\",\n"
             "  \"map\": \"Migrated Alpha.json\"\n}\n");
    mt_write(user_root, "rawmaps\\Updated saves\\Migrated Alpha.meta.json", "{\"note\":\"sidecar\"}");
    mt_write(user_root, "rawmaps\\.git\\ignored.json", "not even valid json {{{");

    /* 1b. Write maps/.local/<account>/<slot>/direct.json referencing r_barrel */
    memset(&list, 0, sizeof list);
    CHECK(sh_modmanifest_list_add(&list, &r_barrel));
    map_json = sh_modmanifest_write(body, strlen(body), &list, &len, err, sizeof err);
    CHECK(map_json != NULL);
    if (map_json) {
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\maps\\.local\\76561198000000002\\1\\direct.json", user_root);
        mt_mkdirs_for(path);
        mt_put_file(path, map_json, len);
        HeapFree(GetProcessHeap(), 0, map_json);
    }
    sh_modmanifest_list_free(&list);

    /* 1c. Write loose rawmaps/work_with_comment.json (with UTF-8 BOM and // header comment) referencing r_support */
    memset(&list, 0, sizeof list);
    CHECK(sh_modmanifest_list_add(&list, &r_support));
    map_json = sh_modmanifest_write(body, strlen(body), &list, &len, err, sizeof err);
    CHECK(map_json != NULL);
    if (map_json) {
        sh_text_buf decorated = {0};
        sh_text_append(&decorated, "\xef\xbb\xbf// migrated loose rawmap\n", 28);
        sh_text_append(&decorated, map_json, len);
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\rawmaps\\work_with_comment.json", user_root);
        mt_mkdirs_for(path);
        mt_put_file(path, decorated.p, decorated.n);
        free(decorated.p);
        HeapFree(GetProcessHeap(), 0, map_json);
    }
    sh_modmanifest_list_free(&list);

    /* 1d. Write companion rawmaps/Updated saves/Migrated Alpha.zip carrying all 5 units and their blobs */
    _snprintf_s(zip_path, sizeof zip_path, _TRUNCATE, "%s\\rawmaps\\Updated saves\\Migrated Alpha.zip", user_root);
    {
        wchar_t *wz = sh_mb_wpath(zip_path);
        sh_zip_writer zw = {0};
        const sh_unit *all_u[5] = { &u_crate, &u_barrel, &u_support, &u_map, &u_rule };
        int zok = wz && sh_zip_writer_open(&zw, wz);
        for (i = 0; zok && i < 5; i++) {
            char entry[128];
            size_t k;
            int dup = 0;
            for (k = 0; k < i && !dup; k++) dup = !strcmp(all_u[k]->hash, all_u[i]->hash);
            if (dup) continue;
            _snprintf_s(entry, sizeof entry, _TRUNCATE, "units/%s.json", all_u[i]->hash);
            zok = sh_zip_writer_add(&zw, entry, all_u[i]->manifest, all_u[i]->manifest_len);
        }
        for (i = 0; zok && i < b.file_count; i++) {
            char fpath[MAX_PATH * 2], entry[128], *p;
            size_t flen = 0, k;
            int dup = 0;
            unsigned char *fbytes;
            if (b.files[i].stock || b.files[i].absent) continue;
            for (k = 0; k < i && !dup; k++)
                if (!b.files[k].stock && !b.files[k].absent && !strcmp(b.files[k].blob, b.files[i].blob)) dup = 1;
            if (dup) continue;
            _snprintf_s(fpath, sizeof fpath, _TRUNCATE, "%s\\%s", pack, b.files[i].path);
            for (p = fpath; *p; p++) if (*p == '/') *p = '\\';
            fbytes = sh_mb_read_file(fpath, 1u << 24, &flen);
            _snprintf_s(entry, sizeof entry, _TRUNCATE, "files/%s", b.files[i].blob);
            zok = fbytes && sh_zip_writer_add(&zw, entry, fbytes, flen);
            free(fbytes);
        }
        CHECK(zok && sh_zip_writer_finish(&zw));
        sh_zip_writer_free(&zw);
        free(wz);
    }

    /* Boot sweep: must keep all 5 migrated units + all 3 compositions, prune ONLY u_orphan, with 0 unreadable! */
    memset(&st, 0, sizeof st);
    CHECK(sh_cache_sweep_kept(0, &st));
    CHECK(st.unreadable == 0);
    CHECK(st.units_removed == 1 && !sh_cache_manifest_exists(u_orphan.hash));
    CHECK(st.units_kept == 5 && st.served_removed == 0 && st.blobs_removed > 0);
    CHECK(sh_cache_unit_state(u_crate.hash, NULL, NULL, NULL) == 1);
    CHECK(sh_cache_unit_state(u_barrel.hash, NULL, NULL, NULL) == 1);
    CHECK(sh_cache_unit_state(u_support.hash, NULL, NULL, NULL) == 1);
    CHECK(sh_cache_unit_state(u_map.hash, NULL, NULL, NULL) == 1);
    CHECK(sh_cache_unit_state(u_rule.hash, NULL, NULL, NULL) == 1);
    CHECK(sh_cache_composed(r_crate.build, &complete) && complete);
    CHECK(sh_cache_composed(r_barrel.build, &complete) && complete);
    CHECK(sh_cache_composed(r_support.build, &complete) && complete);

    /* sh_cache_report sees all 3 migrated maps without double-counting .local pointer JSON. */
    {
        mig_report_ctx rc = {0};
        int found = 0;
        CHECK(!sh_cache_each_rawmap(rawmap_paths, &found) && found == 7);
        CHECK(sh_cache_report(mig_report_line, &rc) >= 3);
        CHECK(rc.crate_rows == 1 && rc.barrel_rows == 1 && rc.support_rows == 1);
        CHECK(strstr(rc.storage, "for 3 maps.") != NULL);
    }

    /* 2a. Tier 0B derives support + map + rule/hard + object manifests offline from built mods\ folder (0 HTTP). */
    {
        char t0b_user[MAX_PATH * 2], t0b_mods[MAX_PATH * 2], t0b_mod_dir[MAX_PATH * 2];
        sh_mb_bundle lb = {0};
        modnet_io io = {0};
        _snprintf_s(t0b_user, sizeof t0b_user, _TRUNCATE, "%s\\mig-fix\\tier0b-user", top);
        _snprintf_s(t0b_mods, sizeof t0b_mods, _TRUNCATE, "%s\\mods", t0b_user);
        _snprintf_s(t0b_mod_dir, sizeof t0b_mod_dir, _TRUNCATE, "%s\\migrated_pack", t0b_mods);
        mt_mkdirs_for(t0b_mod_dir);
        CHECK(mt_copy_tree(pack, t0b_mod_dir));
        CHECK(build(t0b_mod_dir, &lb) && sh_mb_write(&lb, t0b_mod_dir, &why));
        free(why);
        why = NULL;
        sh_mb_free(&lb);

        CHECK(modnet_set_base_url("http://127.0.0.1:9/"));
        sh_cache_set_mods_root(t0b_mods);
        sh_cache_local_changed();
        CHECK(sh_cache_unit_state(u_support.hash, NULL, NULL, NULL) == -1);
        CHECK(sh_cache_unit_state(u_map.hash, NULL, NULL, NULL) == -1);
        CHECK(sh_cache_unit_state(u_rule.hash, NULL, NULL, NULL) == -1);
        memset(&list, 0, sizeof list);
        CHECK(sh_modmanifest_list_add(&list, &r_support));
        sh_cache_note_rows(&list, NULL, 0);
        CHECK(sh_cache_prepare(r_support.build, &io) == 0);
        CHECK(sh_cache_composed(r_support.build, &complete) && complete == 1);
        CHECK(sh_cache_unit_state(u_support.hash, NULL, NULL, NULL) == 1);
        CHECK(sh_cache_unit_state(u_map.hash, NULL, NULL, NULL) == 1);
        CHECK(sh_cache_unit_state(u_rule.hash, NULL, NULL, NULL) == 1);
        sh_modmanifest_list_free(&list);
    }

    /* 2b. Tier 0C archive self-healing: wipe cache\content completely, leave mods\ empty, keep HTTP unreachable,
     *     and heal all units + blobs directly from rawmaps\Updated saves\Migrated Alpha.zip! */
    {
        modnet_io io = {0};
        const char *placed_crate[1] = { "mods/" SALT "/crate" };
        sh_cache_set_mods_root(mods);
        sh_cache_local_changed();
        mt_remove_tree(mt_cache_dir(mods));
        CHECK(sh_cache_unit_state(u_crate.hash, NULL, NULL, NULL) == -1);
        CHECK(sh_cache_unit_state(u_support.hash, NULL, NULL, NULL) == -1);

        CHECK(modnet_set_base_url("http://127.0.0.1:9/"));
        memset(&list, 0, sizeof list);
        CHECK(sh_modmanifest_list_add(&list, &r_crate));
        CHECK(sh_modmanifest_list_add(&list, &r_support));
        sh_cache_note_rows(&list, (char *const *)placed_crate, 1);
        CHECK(sh_cache_prepare(r_crate.build, &io) == 0);
        CHECK(sh_cache_prepare(r_support.build, &io) == 0);
        CHECK(sh_cache_composed(r_crate.build, &complete) && complete == 1);
        CHECK(sh_cache_composed(r_support.build, &complete) && complete == 1);
        CHECK(sh_cache_unit_state(u_crate.hash, NULL, NULL, NULL) == 1);
        CHECK(sh_cache_unit_state(u_support.hash, NULL, NULL, NULL) == 1);
        CHECK(sh_cache_unit_state(u_map.hash, NULL, NULL, NULL) == 1);
        CHECK(sh_cache_unit_state(u_rule.hash, NULL, NULL, NULL) == 1);
        sh_modmanifest_list_free(&list);
        CHECK(modnet_set_base_url(NULL));
    }

    /* 3. Fix 3: Empty stand-in composition (!nm && !extras.n) writes valid minimal M + B 0-file view with complete=0,
     *    validates cleanly via sh_mb_load_folder, and auto-upgrades any legacy 20-byte bundle-less stub on disk. */
    {
        char ev_mods[MAX_PATH * 2];
        sh_modmanifest_row r_unavail = {0}, r_sup_miss = {0};
        const char *sup_roots[1] = { "support" };
        const char *sup_hashes[1] = { "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff" };
        sh_mb_bundle loaded = {0};
        sh_composition_view cv = {0};
        unsigned mask = 0;

        _snprintf_s(ev_mods, sizeof ev_mods, _TRUNCATE, "%s\\mig-fix\\empty-view\\mods", top);
        mt_mkdirs_for(ev_mods);
        CreateDirectoryA(ev_mods, NULL);
        sh_cache_set_mods_root(ev_mods);
        sh_cache_local_changed();

        /* (i) Unavailable 0-unit migration row carrying a legacy stock path in missing[]. */
        strcpy_s(r_unavail.salt, sizeof r_unavail.salt, "n8wq03lp");
        CHECK(sh_modmanifest_row_add_missing(&r_unavail, "zion/objects/props_set/crates/ammo_crate_b.md6"));
        CHECK(sh_modmanifest_row_pin(&r_unavail, NULL, NULL, 0));
        CHECK(sh_modmanifest_row_set_name(&r_unavail, "Industrial \"Props\""));

        /* (ii) Pinned support-only row whose unit is not on disk (0 placed objects -> !nm && !extras.n). */
        strcpy_s(r_sup_miss.salt, sizeof r_sup_miss.salt, "k1c8k1hx");
        CHECK(sh_modmanifest_row_pin(&r_sup_miss, sup_roots, sup_hashes, 1));
        CHECK(sh_modmanifest_row_set_name(&r_sup_miss, "SP SWF"));

        load_rows(&r_unavail, 1, NULL, 0);
        load_rows(&r_sup_miss, 1, NULL, 0);

        CHECK(sh_cache_composed(r_unavail.build, &complete) && complete == 0);
        CHECK(sh_cache_absent_causes(r_unavail.build, &mask) && mask == (1u << SH_CACHE_ABSENT_UNPUBLISHED));
        CHECK(sh_composition_view_read(mt_view(ev_mods, r_unavail.build), &cv) && cv.mod != NULL && cv.build != NULL);
        sh_composition_view_free(&cv);
        memset(&loaded, 0, sizeof loaded);
        CHECK(sh_mb_load_folder(mt_composition(ev_mods, r_unavail.build), &loaded) &&
              loaded.validated && loaded.file_count == 0 && !strcmp(loaded.id, "n8wq03lp"));
        sh_mb_free(&loaded);

        CHECK(sh_cache_composed(r_sup_miss.build, &complete) && complete == 0);
        CHECK(sh_cache_absent_causes(r_sup_miss.build, &mask) && mask == (1u << SH_CACHE_ABSENT_OFFLINE));
        CHECK(sh_composition_view_read(mt_view(ev_mods, r_sup_miss.build), &cv) && cv.mod != NULL && cv.build != NULL);
        sh_composition_view_free(&cv);
        memset(&loaded, 0, sizeof loaded);
        CHECK(sh_mb_load_folder(mt_composition(ev_mods, r_sup_miss.build), &loaded) &&
              loaded.validated && loaded.file_count == 0 && !strcmp(loaded.id, "k1c8k1hx"));
        sh_mb_free(&loaded);

        /* Overwrite view with legacy 20-byte bundle-less stub: next load auto-upgrades it to valid M + B view! */
        mt_put_file(mt_view(ev_mods, r_sup_miss.build), "snapmap-plus view 1\n", 20);
        CHECK(sh_composition_view_read(mt_view(ev_mods, r_sup_miss.build), &cv) && cv.mod == NULL && cv.build == NULL);
        sh_composition_view_free(&cv);
        load_rows(&r_sup_miss, 1, NULL, 0);
        CHECK(sh_composition_view_read(mt_view(ev_mods, r_sup_miss.build), &cv) && cv.mod != NULL && cv.build != NULL);
        sh_composition_view_free(&cv);

        sh_modmanifest_row_free(&r_unavail);
        sh_modmanifest_row_free(&r_sup_miss);
    }

    sh_saved_maps_set_root(NULL);
    sh_cache_set_map_folders(NULL, NULL);
    sh_cache_set_mods_root(NULL);
    sh_modmanifest_row_free(&r_crate);
    sh_modmanifest_row_free(&r_barrel);
    sh_modmanifest_row_free(&r_support);
    sh_unit_free(&u_crate);
    sh_unit_free(&u_barrel);
    sh_unit_free(&u_support);
    sh_unit_free(&u_map);
    sh_unit_free(&u_rule);
    sh_unit_free(&u_orphan);
    sh_mb_free(&b);
}

static void test_sweep_format2_and_slot_precedence(const char *top)
{
    char dir[MAX_PATH * 2], mods[MAX_PATH * 2], saves[MAX_PATH * 2], saved[MAX_PATH * 2], played[MAX_PATH * 2];
    char f2_unit[65], orphan_unit[65], staged_unit[65], f2_map[512], bad_path[MAX_PATH * 2];
    static const char m_f2[] = "{\"format\":2,\"files\":[],\"mod\":{},\"game\":[],\"root\":{\"kind\":\"entity\",\"name\":\"entities/a\"}}";
    static const char m_orphan[] = "{\"format\":2,\"files\":[],\"mod\":{},\"game\":[],\"root\":{\"kind\":\"entity\",\"name\":\"entities/b\"}}";
    static const char m_staged[] = "{\"format\":2,\"files\":[],\"mod\":{},\"game\":[],\"root\":{\"kind\":\"entity\",\"name\":\"entities/c\"}}";
    const char *staged_hashes[1] = { staged_unit };
    sh_cache_sweep_stats st;

    printf("-- sweep: format-2 maps do not block sweeps while keeping quoted units, and local slots supersede saved-maps staging\n");
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\f2_sweep", top);
    _snprintf_s(mods, sizeof mods, _TRUNCATE, "%s\\mods", dir);
    _snprintf_s(saves, sizeof saves, _TRUNCATE, "%s\\saves", dir);
    _snprintf_s(saved, sizeof saved, _TRUNCATE, "%s\\saved", dir);
    _snprintf_s(played, sizeof played, _TRUNCATE, "%s\\played", dir);
    CreateDirectoryA(dir, NULL);
    CreateDirectoryA(mods, NULL);
    CreateDirectoryA(saves, NULL);
    CreateDirectoryA(saved, NULL);
    CreateDirectoryA(played, NULL);

    sh_cache_set_mods_root(mods);
    sh_cache_set_map_folders(saved, played);
    sh_saved_maps_set_root(saves);
    sh_modmanifest_reset();

    sh_mb_sha256_hex(m_f2, sizeof m_f2 - 1, f2_unit);
    sh_mb_sha256_hex(m_orphan, sizeof m_orphan - 1, orphan_unit);
    sh_mb_sha256_hex(m_staged, sizeof m_staged - 1, staged_unit);
    CHECK(sh_cache_put_manifest(f2_unit, m_f2, sizeof m_f2 - 1));
    CHECK(sh_cache_put_manifest(orphan_unit, m_orphan, sizeof m_orphan - 1));
    CHECK(sh_cache_put_manifest(staged_unit, m_staged, sizeof m_staged - 1));

    /* Format-2 map in saved-maps referencing f2_unit, plus a format-2 settings-only map in savegame.user. */
    {
        static const char f2_slot[] = "{\"entities\":[],\"snapmap-plus\":{\"format\":2,\"settings\":{\"render\":\"1;0\"}}}";
        _snprintf_s(f2_map, sizeof f2_map, _TRUNCATE,
                    "{\"entities\":[],\"snapmap-plus\":{\"format\":2,\"mods\":[{\"mod\":\"abcd1234@x\",\"units\":[\"%s\"]}]}}",
                    f2_unit);
        mt_write(saved, "f2item_1_map.decl", f2_map);
        write_slot(saves, "11112222333344445555", "", f2_slot, sizeof f2_slot - 1);
    }

    /* Publish-upload staging copy in saved-maps pinned to staged_unit, superseded by unpinned signed local slot. */
    report_map(saved, "6b117e7a04debf3997ee6f86_1_map.decl", staged_hashes, 1, NULL);
    write_slot(saves, "7955B7A4309C41F3818A", "6b117e7a04debf3997ee6f86", "{\"entities\":[]}", 15);

    memset(&st, 0, sizeof st);
    CHECK(sh_cache_sweep(1, NULL, 0, &st));
    CHECK(st.unreadable == 0);
    CHECK(sh_cache_unit_state(f2_unit, NULL, NULL, NULL) == 1);
    CHECK(sh_cache_unit_state(orphan_unit, NULL, NULL, NULL) == -1);
    CHECK(sh_cache_unit_state(staged_unit, NULL, NULL, NULL) == -1);

    /* Genuine structural corruption in snapmap-plus still counts as unreadable and blocks removal. */
    CHECK(sh_cache_put_manifest(orphan_unit, m_orphan, sizeof m_orphan - 1));
    _snprintf_s(bad_path, sizeof bad_path, _TRUNCATE, "%s\\corrupt_1_map.decl", saved);
    mt_write(saved, "corrupt_1_map.decl", "{\"entities\":[],\"snapmap-plus\":\"not-an-object\"}");
    memset(&st, 0, sizeof st);
    CHECK(sh_cache_sweep(1, NULL, 0, &st) && st.unreadable == 1 && st.units_removed == 0);
    CHECK(sh_cache_unit_state(orphan_unit, NULL, NULL, NULL) == 1);
    DeleteFileA(bad_path);

    sh_saved_maps_set_root(NULL);
    sh_cache_set_map_folders(NULL, NULL);
    sh_cache_set_mods_root(NULL);
}

#include "modtransfer_fixture.h"

int main(void)
{
    char top[MAX_PATH];
    if (!mt_temp_dir("modcache", top, sizeof top)) { fprintf(stderr, "no temp folder\n"); return 1; }
    sh_mb_set_script_check(script_ok);
    sh_cache_set_resolver(&g_game);
    sh_cache_set_unit_game(game_where, NULL);
    printf("-- composition hash\n");
    test_pointer_sources();
    test_net_retry();
    test_composition_hash();
    printf("-- row values: units by root\n");
    test_rows();
    printf("-- notices\n");
    test_notices();
    printf("-- the cache: compose, one copy, determinism, stand-ins, local mods, sweep\n");
    test_cache(top);
    test_local_content_report(top);
    test_product_pointer(top);
    test_sweep_held(top);
    printf("-- a local row whose mod is not here stands in (Q8)\n");
    test_local_standins(top);
    test_store_fetch(top);
    test_mip_arrival(top);
    test_fast_batch(top, FAST_RAW);
    test_fast_batch(top, FAST_ZSTD);
    test_fast_batch(top, FAST_SPK1);
    test_fast_batch(top, FAST_SAVINGS_FALLBACK);
    test_unit_format(top);
    test_view_only(top);
    test_stock_content(top);
    printf("-- the publishing key\n");
    test_key(top);
    {
        char *row = sh_cache_standin_row_text("entities/eldritch_altar", "idAnimated_AnimWeb_Coop", 0, 0);
        CHECK(row != NULL && strstr(row, "allowsDecals = false;") != NULL &&
              strstr(row, "isEchoModel = false;") != NULL && strstr(row, "animWebDecl = NULL;") != NULL);
        free(row);
    }
    test_audit_regressions(top);
    test_dedup_and_resilience(top);
    test_migration_sweep_recovery_and_empty_view(top);
    test_sweep_format2_and_slot_precedence(top);
    (void)g_current_rows;
    mt_remove_tree(top);
    if (failures) { fprintf(stderr, "modcache_test: %d check(s) failed\n", failures); return 1; }
    printf("modcache_test: all checks passed\n");
    return 0;
}
