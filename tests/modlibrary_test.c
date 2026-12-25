/* modlibrary_test.c -- the mods\ store: install, enumeration, verification, the salt, add to my mods, New mod,
 * the store lock, the boot scan, crash leftovers, nested folders and removal through the Recycle Bin.
 *
 *   modlibrary_test.exe <tests\fixtures\mods\alex.r2-imp>
 */
#include "heap_out.h"
#include <windows.h>
#include <shellapi.h>
#include <process.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "modlibrary.h"
#include "modmanifest.h"
#include "mod_test_util.h"
#include "store_lock.h"

static int failures;
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); failures++; } } while (0)

static unsigned g_logged;
static char g_log[64][600];
static HANDLE waiting_for_index;
void backend_log(const char *message)
{
    strncpy_s(g_log[g_logged % 64], sizeof g_log[0], message, _TRUNCATE);
    g_logged++;
    if (waiting_for_index && strstr(message, "map open is waiting")) SetEvent(waiting_for_index);
}
static int log_has(const char *needle)
{
    unsigned i, n = g_logged < 64 ? g_logged : 64;
    for (i = 0; i < n; i++) if (strstr(g_log[i], needle)) return 1;
    return 0;
}
static int log_count(const char *needle)
{
    unsigned i, n = g_logged < 64 ? g_logged : 64;
    int c = 0;
    for (i = 0; i < n; i++) if (strstr(g_log[i], needle)) c++;
    return c;
}
static void log_dump(const char *what)
{
    unsigned i, n = g_logged < 64 ? g_logged : 64;
    fprintf(stderr, "  log (%s):\n", what);
    for (i = 0; i < n; i++) fprintf(stderr, "    %s\n", g_log[i]);
}

static const char *const STOCK[] = {
    "generated/decls/material/textures/guis/snapmaps/entity_icons/demons/imp_enc.decl",
    "generated/decls/entitydef/ai/demon/imp_coop.decl",
    "generated/decls/renderprog/skinvmtr.decl",
    "cooked/anim/md6/characters/monsters/imp/base/motion/combat/rage_taunt.bmd6anim",
    "cooked/anim/md6/characters/monsters/imp/base/motion/combat/meleeforward01.bmd6anim",
    "cooked/anim/md6/characters/monsters/imp/base/motion/combat/meleeforward02.bmd6anim",
    "cooked/anim/md6/characters/monsters/imp/base/motion/combat/idle.bmd6anim",
    "generated/decls/entitydef/monster/imp.decl",
    "generated/decls/entitydef/prop/prop_base.decl",
    "generated/decls/snapeditorentitydef/prop/prop_base.decl",
    "models/snapmaps/props/new/crate01.lwo",
    NULL
};
static int stock_exists(void *ctx, const char *request)
{
    int i;
    (void)ctx;
    for (i = 0; STOCK[i]; i++) if (!strcmp(STOCK[i], request)) return 1;
    return 0;
}
static const sh_mb_resolver RESOLVER = { stock_exists, NULL };
static int game_has(void *ctx, const char *request) { (void)ctx; (void)request; return 1; }
static const sh_mb_resolver GAME = { game_has, NULL };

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

static const sh_ms_entry *find_entry(const sh_ms_list *l, const char *name)
{
    size_t i;
    for (i = 0; i < l->count; i++) if (!strcmp(l->items[i].name, name)) return &l->items[i];
    return NULL;
}

static char *slurp(const char *folder, const char *rel, size_t *len)
{
    char path[MAX_PATH * 2];
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\%s", folder, rel);
    return (char *)sh_mb_read_file(path, 16u << 20, len);
}

static int same_text(const char *a, const char *b) { return a && b && !strcmp(a, b); }

/* The entry of `name` after a fresh enumeration: its salt and build hash. */
static int entry_of(const char *name, char salt[SH_SALT_LEN + 1], char hash[65], int *usable)
{
    sh_ms_list l;
    const sh_ms_entry *e;
    int found = 0;
    if (salt) salt[0] = 0;
    if (hash) hash[0] = 0;
    if (usable) *usable = 0;
    if (!sh_ms_enumerate(&l)) return 0;
    e = find_entry(&l, name);
    if (e) {
        found = 1;
        if (salt) strcpy_s(salt, SH_SALT_LEN + 1, e->salt);
        if (hash) strcpy_s(hash, 65, e->loaded ? e->bundle.hash : "");
        if (usable) *usable = sh_ms_entry_usable(e);
        if (!sh_ms_entry_usable(e)) fprintf(stderr, "  entry %s: %s\n", name, e->cause);
    }
    sh_ms_list_free(&l);
    return found;
}

/* A new mod by hand: an author part only, one image. */
static void make_small_mod(const char *dir, const char *leaf)
{
    char text[256], rel[MAX_PATH];
    _snprintf_s(text, sizeof text, _TRUNCATE, "{\"name\":\"%s\",\"version\":\"1.0.0\",\"author\":\"tester\"}", leaf);
    mt_write(dir, "mod.json", text);
    _snprintf_s(text, sizeof text, _TRUNCATE, "bytes of %s for the store test", leaf);
    mt_write(dir, "images\\a.bimage", text);
}

#define FB_BASE "entities\\probe_base.decl"
#define FB_ROW  "entities\\probe.decl"

/* A new mod named `leaf`: two entity decls, one inheriting the other by the
 * mod's own name (entities/probe_base), and a mod.json value naming mods/<leaf>/. Its strings are not keyed,
 * since a key is <salt>_<name> and the mod has no salt yet. */
static void fb_make(const char *dir, const char *leaf)
{
    char rel[MAX_PATH], text[600];
    _snprintf_s(text, sizeof text, _TRUNCATE,
                "{\r\n  \"name\": \"Cyber probe\",\r\n  \"version\": \"1.0.0\",\r\n"
                "  \"description\": \"A probe (mods/%s/probe).\"\r\n}\r\n", leaf);
    mt_write(dir, "mod.json", text);
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "%s", FB_BASE);
    mt_write(dir, rel, "{\r\n\tinherit = \"monster/imp\";\r\n}");
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "%s", FB_ROW);
    mt_write(dir, rel, "{\r\n\tinherit = \"entities/probe_base\";\r\n}");
}

/* Every entry of `parent` (files and folders, names only) as one line. */
static void dir_names(const char *parent, char *out, size_t cap)
{
    WIN32_FIND_DATAA fd;
    char pattern[MAX_PATH * 2];
    HANDLE h;
    size_t w = 0;
    out[0] = 0;
    _snprintf_s(pattern, sizeof pattern, _TRUNCATE, "%s\\*", parent);
    h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        w += (size_t)_snprintf_s(out + w, cap - w, _TRUNCATE, "%s;", fd.cFileName);
    } while (FindNextFileA(h, &fd) && w < cap);
    FindClose(h);
}

static void test_install(const char *fixture, const char *tmp)
{
    char root[MAX_PATH], src[MAX_PATH], path[MAX_PATH * 2], name[HO_TEXT + 1], cause[600] = "";
    char h1[65], salt[SH_SALT_LEN + 1];
    sh_ms_install_stats st;
    sh_ms_verify_stats vs;
    sh_ms_list list;
    sh_ms_hit hit;
    sh_mb_bundle b;
    const sh_ms_entry *e;
    char *before;
    printf("-- install: real copies under the folder's own name, by salt and build\n");
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\install\\mods", tmp);
    _snprintf_s(src, sizeof src, _TRUNCATE, "%s\\install\\authoring\\alex.r2-imp", tmp);
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\install\\authoring", tmp);
    mt_mkdirs_for(src);
    CreateDirectoryA(path, NULL);
    CHECK(mt_copy_tree(fixture, src));
    mt_write(src, "player\\skins\\test.decl", "{ type player_skin, name Test, first_person \"meshes/imp_copy.md6\" }");
    CHECK(sh_ms_set_root(root));
    CHECK(sh_ms_enumerate(&list) && list.count == 0);
    sh_ms_list_free(&list);
    before = slurp(src, "mod.json", NULL);

    CHECK(HO2(name, cause, sh_ms_install_from_folder(src, &RESOLVER, HO_P(0), &st, &b, HO_P(1))));
    if (cause[0]) fprintf(stderr, "  install: %s\n", cause);
    CHECK(!strcmp(name, "alex.r2-imp") && !strcmp(b.id, "alexrimp"));
    CHECK(st.copied == 13 && !st.in_place && !st.replaced && !st.present && !st.resalted);
    { char *after = slurp(src, "mod.json", NULL); CHECK(same_text(before, after)); free(after); }   /* the source is not written */
    _snprintf_s(path, sizeof path, _TRUNCATE,
                "%s\\alex.r2-imp\\meshes\\imp_copy.md6.decl", root);
    CHECK(links_of(path) == 1 && !(GetFileAttributesA(path) & FILE_ATTRIBUTE_READONLY));
    CHECK(b.extra && strstr(b.extra, "player_skins"));
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\alex.r2-imp\\player\\skins\\test.decl", root);
    CHECK(GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES);
    strcpy_s(h1, sizeof h1, b.hash);
    sh_mb_free(&b);

    CHECK(sh_ms_enumerate(&list) && list.count == 1);
    e = find_entry(&list, "alex.r2-imp");
    CHECK(e && sh_ms_entry_usable(e) && e->installed_at > 0 && !strcmp(e->salt, "alexrimp"));
    CHECK(e && e->state == SH_MB_DESC_BUILT && !strcmp(e->key, "alexrimp") && e->bundle.file_count == 13);
    CHECK(e && sh_ms_entry_matches(e, "alex.r2-imp") && sh_ms_entry_matches(e, "ALEXRIMP") && !sh_ms_entry_matches(e, "alex"));
    CHECK(sh_ms_resolve(&list, h1) == e && sh_ms_find_salt(&list, "alexrimp", NULL) == e);
    CHECK(sh_ms_find_salt(&list, "alexrimp", h1) == e &&
          !sh_ms_find_salt(&list, "alexrimp", "0000000000000000000000000000000000000000000000000000000000000000"));
    CHECK(!sh_ms_resolve(&list, "0000000000000000000000000000000000000000000000000000000000000000"));
    CHECK(sh_ms_resolve_need(&list, "md6Def", "mods/alexrimp/imp_copy.md6", &hit) == SH_MS_HIT && hit.providers == 1);
    CHECK(sh_ms_resolve_need(&list, "MD6DEF", "Mods/AlexRimp/Imp_Copy.md6", &hit) == SH_MS_HIT);
    CHECK(sh_ms_resolve_need(&list, "md6Def", "mods/nobody/x.md6", &hit) == SH_MS_MISS);
    sh_ms_list_free(&list);

    CHECK(HO(cause, sh_ms_verify("alexrimp", &vs, HO_P(0))) && vs.entries == 1 && vs.files == 13);
    CHECK(!HO(cause, sh_ms_verify("nobody", &vs, HO_P(0))) && strstr(cause, "no installed mod"));

    /* The same build again: present, nothing copied. */
    g_logged = 0;
    CHECK(HO2(name, cause, sh_ms_install_from_folder(src, &RESOLVER, HO_P(0), &st, NULL, HO_P(1))));
    CHECK(!strcmp(name, "alex.r2-imp") && st.present && st.copied == 0);
    CHECK(log_has("is already installed as mods\\alex.r2-imp; nothing was copied"));

    /* Another build of the salt from elsewhere is the newer copy (R9): it
     * lands beside the first under its own name and gets a new salt. */
    mt_append(src, "entities\\imp_copy.decl", "\r\n// edited\r\n");
    g_logged = 0;
    cause[0] = 0;
    CHECK(HO2(name, cause, sh_ms_install_from_folder(src, &RESOLVER, HO_P(0), &st, &b, HO_P(1))));
    if (cause[0]) fprintf(stderr, "  copy install: %s\n", cause);
    CHECK(!strcmp(name, "alex.r2-imp (2)") && st.resalted && strcmp(b.id, "alexrimp") && sh_salt_valid(b.id, strlen(b.id)));
    CHECK(log_has("mods\\alex.r2-imp (2) is a copy of mods\\alex.r2-imp; it is a new mod now"));
    strcpy_s(salt, sizeof salt, b.id);
    sh_mb_free(&b);
    {
        char rel[MAX_PATH];
        char *t;
        _snprintf_s(rel, sizeof rel, _TRUNCATE, "alex.r2-imp (2)\\entities\\imp_copy.decl");
        t = slurp(root, rel, NULL);
        CHECK(t && strstr(t, "// edited") && !strstr(t, "mods/alexrimp/"));
        free(t);
    }
    CHECK(entry_of("alex.r2-imp", NULL, NULL, &st.present) && st.present);   /* the first is untouched */

    /* Corruption: detected, recorded in mod.json, and that folder stops serving. */
    _snprintf_s(path, sizeof path, _TRUNCATE,
                "%s\\alex.r2-imp\\meshes\\imp_copy\\assets\\mesh\\imp_copy.bmd6model", root);
    { FILE *f = NULL; if (fopen_s(&f, path, "r+b") == 0 && f) { fputc('X', f); fclose(f); } }
    CHECK(!HO(cause, sh_ms_verify("alex.r2-imp", &vs, HO_P(0))) && strstr(cause, "imp_copy.bmd6model does not match its build"));
    CHECK(sh_ms_enumerate(&list));
    e = find_entry(&list, "alex.r2-imp");
    CHECK(e && e->loaded && e->sizes_ok && !e->validated && !sh_ms_entry_usable(e) && strstr(e->cause, "does not match"));
    sh_ms_list_free(&list);
    { char *t = slurp(root, "alex.r2-imp\\" SH_MB_BUILD_MANIFEST, NULL); CHECK(t && strstr(t, "\"cause\": \"meshes/")); free(t); }
    /* A missing file shows at enumeration without hashing. */
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\alex.r2-imp\\images\\imp_icon.bimage", root);
    DeleteFileA(path);
    CHECK(sh_ms_enumerate(&list));
    e = find_entry(&list, "alex.r2-imp");
    CHECK(e && !e->sizes_ok && strstr(e->cause, "missing"));
    sh_ms_list_free(&list);
}

static void test_fresh_folder_salted(const char *tmp)
{
    char root[MAX_PATH], dir[MAX_PATH], salt[SH_SALT_LEN + 1], hash[65], rel[MAX_PATH], *t;
    sh_ms_sync_stats ss;
    int usable = 0;
    printf("-- salt: a new folder gets its salt at the scan, keeps its name, its references follow\n");
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\fresh\\mods", tmp);
    CHECK(sh_ms_set_root(root));
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\cyberprobe", root);
    fb_make(dir, "cyberprobe");
    CHECK(entry_of("cyberprobe", salt, hash, &usable) && !salt[0] && !usable);
    CHECK(sh_ms_sync_pending() == 1);
    g_logged = 0;
    CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.salted == 1 && ss.rebuilt == 1 && ss.failed == 0);
    if (ss.failed || !ss.rebuilt) log_dump("fresh");
    CHECK(log_has("mods\\cyberprobe is a new mod: salt "));
    CHECK(entry_of("cyberprobe", salt, hash, &usable) && sh_salt_valid(salt, strlen(salt)) && usable);
    t = slurp(dir, "mod.json", NULL);
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "(mods/%s/probe)", salt);
    CHECK(t && strstr(t, rel) && !strstr(t, "mods/cyberprobe/") && strstr(t, "\"salt\""));
    free(t);
    /* The author's files stay where and as written: the product names them with the salt when it builds. */
    t = slurp(dir, FB_ROW, NULL);
    CHECK(t && strstr(t, "inherit = \"entities/probe_base\""));
    free(t);
    CHECK(mt_has(dir, FB_BASE));
    /* Unchanged: the next scan builds nothing. */
    CHECK(sh_ms_sync_pending() == 0 && sh_ms_sync(&RESOLVER, &ss) && ss.rebuilt == 0 && ss.salted == 0);
    /* An edit of a file is a new tree: built again, the same salt. */
    {
        char h2[65], s2[SH_SALT_LEN + 1];
        mt_append(dir, FB_BASE, "\r\n// edited\r\n");
        CHECK(sh_ms_sync_pending() == 1);
        CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.rebuilt == 1);
        CHECK(entry_of("cyberprobe", s2, h2, &usable) && usable && !strcmp(s2, salt) && strcmp(h2, hash));
        strcpy_s(hash, sizeof hash, h2);
    }
    /* A switch is a profile update only. Boot leaves a disabled folder
     * untouched. An explicit Refresh repairs it without activating it. */
    {
        char s2[SH_SALT_LEN + 1], h2[65], before[65], after[65];
        CHECK(sh_mb_tree_hash(dir, before) && sh_ms_set_disabled(salt, 1));
        CHECK(sh_mb_tree_hash(dir, after) && !strcmp(before, after));
        mt_delete(dir, SH_MB_BUILD_MANIFEST);
        CHECK(sh_ms_boot_sync(&RESOLVER, NULL, 0) == 0 && !mt_has(dir, SH_MB_BUILD_MANIFEST));
        CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.rebuilt == 1 && sh_ms_disabled(salt));
        CHECK(sh_ms_set_disabled(salt, 0));
        CHECK(sh_mb_tree_hash(dir, after) && !strcmp(before, after));
        CHECK(entry_of("cyberprobe", s2, h2, &usable) && usable && !strcmp(s2, salt) && !strcmp(h2, hash));
    }
    /* Discarding or mixing the local build cache never changes the source's identity. */
    {
        char s2[SH_SALT_LEN + 1], h2[65];
        char *source = slurp(dir, "mod.json", NULL), *again;
        mt_delete(dir, SH_MB_BUILD_MANIFEST);
        CHECK(sh_ms_sync_pending() == 1 && sh_ms_sync(&RESOLVER, &ss) && ss.rebuilt == 1 && ss.salted == 0);
        CHECK(entry_of("cyberprobe", s2, h2, &usable) && usable && !strcmp(s2, salt) && !strcmp(h2, hash));
        mt_write(dir, SH_MB_BUILD_MANIFEST, "{\"format\":2,\"salt\":\"othermod\",\"build\":\"invalid\"}");
        CHECK(sh_ms_sync_pending() == 1 && sh_ms_sync(&RESOLVER, &ss) && ss.rebuilt == 1 && ss.salted == 0);
        again = slurp(dir, "mod.json", NULL);
        CHECK(same_text(source, again) && entry_of("cyberprobe", s2, h2, &usable) && usable &&
              !strcmp(s2, salt) && !strcmp(h2, hash));
        free(source);
        free(again);
    }
    /* Renaming the folder changes nothing: same salt, same build. */
    {
        char moved[MAX_PATH], h2[65], s2[SH_SALT_LEN + 1];
        _snprintf_s(moved, sizeof moved, _TRUNCATE, "%s\\Cyber Probe (renamed)", root);
        CHECK(MoveFileA(dir, moved));
        CHECK(sh_ms_sync_pending() == 0 && sh_ms_sync(&RESOLVER, &ss) && ss.rebuilt == 0 && ss.salted == 0);
        CHECK(entry_of("Cyber Probe (renamed)", s2, h2, &usable) && usable && !strcmp(s2, salt) && !strcmp(h2, hash));
        CHECK(MoveFileA(moved, dir));
    }
    /* A failed build serves nothing and records its cause in the block. */
    {
        char *mj;
        mt_write(dir, FB_ROW, "{\r\n\tinherit = \"mods/nobody/missing\";\r\n}");
        g_logged = 0;
        CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.failed == 1 && ss.rebuilt == 0);
        CHECK(entry_of("cyberprobe", NULL, NULL, &usable) && !usable);
        mj = slurp(dir, SH_MB_BUILD_MANIFEST, NULL);
        CHECK(mj && strstr(mj, "\"cause\"") && !strstr(mj, "\"build\"") && strstr(mj, salt));
        free(mj);
        CHECK(sh_ms_sync_pending() == 1);   /* tried again at every scan */
        /* Fixed: it builds again under the same salt. */
        mt_write(dir, FB_ROW, "{\r\n\tinherit = \"entities/probe_base\";\r\n}");
        CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.rebuilt == 1 && ss.failed == 0);
        CHECK(entry_of("cyberprobe", NULL, NULL, &usable) && usable);
    }
}

/* A mod's strings keys and the #str_ references in its texts are written without the salt; the build names
 * each <salt>_<key>, so a new folder's and a copy's keys follow its salt and the files stay as written. */
static void test_fresh_folder_strings(const char *tmp)
{
    char root[MAX_PATH], dir[MAX_PATH], copy[MAX_PATH], salt[SH_SALT_LEN + 1], s2[SH_SALT_LEN + 1], rel[MAX_PATH];
    char want[256], *t;
    sh_ms_sync_stats ss;
    int usable = 0;
    printf("-- salt: a new folder's strings keys are served as <salt>_<key> and its #str_ references follow; a copy's follow its salt\n");
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\strings\\mods", tmp);
    CHECK(sh_ms_set_root(root));
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\talker", root);
    fb_make(dir, "talker");
    mt_write(dir, "mod.json",
             "{\r\n  \"name\": \"Talker\",\r\n  \"version\": \"1.0.0\",\r\n  \"strings\": {\r\n    \"en\": {\r\n"
             "      \"probe_name\": \"Probe\",\r\n      \"probe_desc\": \"Says #str_probe_name.\",\r\n"
             "      \"snapentity_demon_baron\": \"Big Baron\",\r\n      \"sh_bv_navigation_desc\": \"Mine\"\r\n"
             "    }\r\n  }\r\n}\r\n");
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "%s", FB_ROW);
    mt_write(dir, rel, "{\r\n\tinherit = \"entities/probe_base\";\r\n\tdisplayName = \"#str_probe_name\";\r\n"
                       "\tdescription = \"#str_probe_desc\";\r\n\tother = \"#str_probe_names\";\r\n"
                       "\tbaron = \"#str_snapentity_demon_baron\";\r\n}");
    g_logged = 0;
    CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.salted == 1 && ss.rebuilt == 1 && ss.failed == 0);
    if (ss.failed || !ss.salted) log_dump("strings");
    CHECK(entry_of("talker", salt, NULL, &usable) && usable && sh_salt_valid(salt, strlen(salt)));
    /* The author's keys stay as written on disk; the build serves them with the salt, once. */
    t = slurp(dir, "mod.json", NULL);
    CHECK(t && strstr(t, "\"probe_name\": \"Probe\"") && strstr(t, "Says #str_probe_name.") && strstr(t, "\"probe_desc\""));
    {
        sh_ms_list l;
        const sh_ms_entry *e;
        CHECK(sh_ms_enumerate(&l));
        e = find_entry(&l, "talker");
        _snprintf_s(want, sizeof want, _TRUNCATE, "\"strings\":[\"%s_probe_desc\",\"%s_probe_name\"]", salt, salt);
        CHECK(e && e->bundle.registries && strstr(e->bundle.registries, want));
        sh_ms_list_free(&l);
    }
    /* A key the game (snapentity_demon_baron) or Snapmap+ (sh_bv_navigation_desc) defines is a string edit and
     * keeps its name. */
    CHECK(t && strstr(t, "\"snapentity_demon_baron\": \"Big Baron\"") && strstr(t, "\"sh_bv_navigation_desc\": \"Mine\""));
    free(t);
    t = slurp(dir, FB_ROW, NULL);
    CHECK(t && strstr(t, "displayName = \"#str_probe_name\"") && strstr(t, "description = \"#str_probe_desc\""));
    CHECK(t && strstr(t, "other = \"#str_probe_names\""));   /* not one of its keys: a name boundary */
    CHECK(t && strstr(t, "baron = \"#str_snapentity_demon_baron\""));   /* a string edit's reference stays */
    free(t);
    /* A copy: its keys and references follow its new salt. */
    _snprintf_s(copy, sizeof copy, _TRUNCATE, "%s\\talker - Copy", root);
    CHECK(mt_copy_tree(dir, copy));
    CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.resalted == 1 && ss.failed == 0);
    CHECK(entry_of("talker - Copy", s2, NULL, &usable) && usable && strcmp(s2, salt));
    t = slurp(copy, "mod.json", NULL);
    CHECK(t && strstr(t, "\"probe_name\": \"Probe\"") && !strstr(t, salt));
    free(t);
    t = slurp(copy, FB_ROW, NULL);
    CHECK(t && strstr(t, "#str_probe_desc"));
    free(t);
    {
        sh_ms_list l;
        const sh_ms_entry *e;
        CHECK(sh_ms_enumerate(&l));
        e = find_entry(&l, "talker - Copy");
        _snprintf_s(want, sizeof want, _TRUNCATE, "\"%s_probe_name\"", s2);
        CHECK(e && e->bundle.registries && strstr(e->bundle.registries, want));
        sh_ms_list_free(&l);
    }
    /* A key added later builds as <salt>_<key> at the next scan; the file keeps it as written. */
    t = slurp(dir, "mod.json", NULL);
    if (t) {
        char *at = strstr(t, "\"en\": {");
        if (at) {
            size_t n = strlen(t) + 64;
            char *edited = (char *)malloc(n);
            if (edited) {
                _snprintf_s(edited, n, _TRUNCATE, "%.*s\"en\": {\r\n      \"late_key\": \"Late\",%s", (int)(at - t), t, at + 7);
                mt_write(dir, "mod.json", edited);
                free(edited);
            }
        }
        free(t);
    }
    CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.failed == 0);
    t = slurp(dir, "mod.json", NULL);
    CHECK(t && strstr(t, "\"late_key\": \"Late\"") && !strstr(t, "\"build\""));
    free(t);
}

static void test_fresh_folder_refusals(const char *tmp)
{
    char root[MAX_PATH], bin[MAX_PATH], foreign[MAX_PATH], good[MAX_PATH], before[2048], after[2048], cause[600];
    char *mj0, *mj1, salt[SH_SALT_LEN + 1];
    sh_ms_sync_stats ss;
    sh_ms_list list;
    const sh_ms_entry *e;
    int usable;
    printf("-- salt: a binary naming the folder, or files under another mod, refuse that folder alone, untouched\n");
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\refusals\\mods", tmp);
    CHECK(sh_ms_set_root(root));
    _snprintf_s(bin, sizeof bin, _TRUNCATE, "%s\\binprobe", root);
    fb_make(bin, "binprobe");
    {
        /* A cooked binary (NUL bytes) that names mods/binprobe/. */
        char path[MAX_PATH * 2];
        FILE *f = NULL;
        static const char bytes[] = "MD6\0\0\0material mods/binprobe/skin\0";
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\meshes\\m.bmd6model", bin);
        mt_mkdirs_for(path);
        if (fopen_s(&f, path, "wb") == 0 && f) { fwrite(bytes, 1, sizeof bytes, f); fclose(f); }
    }
    _snprintf_s(foreign, sizeof foreign, _TRUNCATE, "%s\\foreignprobe", root);
    fb_make(foreign, "someoneelse");
    mt_write(foreign, "mod.json", "{\"name\":\"Foreign\"}");
    /* another mod's name cannot be spelled in a mod folder: native/ refuses mods/ */
    mt_write(foreign, "native\\generated\\decls\\entitydef\\mods\\someoneelse\\x.decl", "{\r\n}");
    _snprintf_s(good, sizeof good, _TRUNCATE, "%s\\goodprobe", root);
    fb_make(good, "goodprobe");
    dir_names(bin, before, sizeof before);
    mj0 = slurp(bin, "mod.json", NULL);
    g_logged = 0;
    /* the foreign folder is salted (nothing in the salting reads a file) and then refused by its build */
    CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.salted == 2 && ss.rebuilt == 1 && ss.failed == 2);
    dir_names(bin, after, sizeof after);
    mj1 = slurp(bin, "mod.json", NULL);
    CHECK(!strcmp(before, after) && same_text(mj0, mj1));   /* byte for byte */
    free(mj0);
    free(mj1);
    CHECK(sh_ms_enumerate(&list));
    e = find_entry(&list, "binprobe");
    CHECK(e && !sh_ms_entry_usable(e) &&
          strstr(e->cause, "m.bmd6model names mods/binprobe/ inside a binary file, which Snapmap+ cannot rename") &&
          strstr(e->cause, "New mod"));
    if (e) printf("   %s\n", e->cause);
    e = find_entry(&list, "foreignprobe");
    CHECK(e && !sh_ms_entry_usable(e) && strstr(e->cause, "native/ holds DOOM's own files the mod changes, at DOOM's own paths") &&
          strstr(e->cause, "mods/someoneelse/"));
    sh_ms_list_free(&list);
    CHECK(entry_of("goodprobe", salt, NULL, &usable) && usable && salt[0]);
    /* Called directly: refused with the cause; an already salted folder answers 0. */
    CHECK(HO(cause, sh_ms_assign_salt(bin, "binprobe", salt, HO_P(0))) == -1 && strstr(cause, "binary file"));
    CHECK(HO(cause, sh_ms_assign_salt(good, "goodprobe", salt, HO_P(0))) == 0 && sh_salt_valid(salt, strlen(salt)));
    {
        /* W15: a folder named like another mod's ID whose files sit under that mod: the sentence names no salt. */
        char other[MAX_PATH * 2], rel[MAX_PATH], got[SH_SALT_LEN + 1];
        _snprintf_s(other, sizeof other, _TRUNCATE, "%s\\%s", root, salt);
        fb_make(other, salt);
        _snprintf_s(rel, sizeof rel, _TRUNCATE, "assets\\gen\\mods\\%s\\x.decl", salt);
        mt_write(other, rel, "{\r\n}");
        CHECK(HO(cause, sh_ms_assign_salt(other, salt, got, HO_P(0))) == -1 &&
              strstr(cause, "is another mod's ID, so its files belong to that mod; rename this folder and press Refresh") &&
              !strstr(cause, salt) && !strstr(cause, "salt"));
    }
    /* A swap the system refuses: a file held open without delete sharing
     * makes the rename of the folder fail; nothing changes. */
    {
        char path[MAX_PATH * 2], rel[MAX_PATH * 2], *t;
        HANDLE h;
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\heldprobe", root);
        fb_make(path, "heldprobe");
        _snprintf_s(rel, sizeof rel, _TRUNCATE, "%s\\entities\\probe_base.decl", path);
        h = CreateFileA(rel, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        CHECK(h != INVALID_HANDLE_VALUE);
        dir_names(path, before, sizeof before);
        CHECK(HO(cause, sh_ms_assign_salt(path, "heldprobe", salt, HO_P(0))) == -1);
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        dir_names(path, after, sizeof after);
        t = slurp(path, "mod.json", NULL);
        CHECK(!strcmp(before, after) && t && !strstr(t, "salt"));
        free(t);
        _snprintf_s(rel, sizeof rel, _TRUNCATE, "heldprobe.staging-%lu", GetCurrentProcessId());
        CHECK(!mt_has(root, rel));
        mt_remove_tree(path);
    }
    /* A read failure: a file no one may read leaves the folder as it was. */
    {
        char path[MAX_PATH * 2], rel[MAX_PATH * 2], *t;
        HANDLE h;
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\lockedprobe", root);
        fb_make(path, "lockedprobe");
        _snprintf_s(rel, sizeof rel, _TRUNCATE, "%s\\entities\\probe.decl", path);
        h = CreateFileA(rel, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
        CHECK(h != INVALID_HANDLE_VALUE);
        CHECK(HO(cause, sh_ms_assign_salt(path, "lockedprobe", salt, HO_P(0))) == -1 && strstr(cause, "could not be read"));
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        t = slurp(path, "mod.json", NULL);
        CHECK(t && !strstr(t, "salt"));
        free(t);
        mt_remove_tree(path);
    }
}

/* An outside converter (Doomforge) writes a folder already salted, with only {"salt":"<salt>"}
 * and binaries naming that salt. The first scan keeps the salt; a second folder of the same salt is a copy
 * and gets a new one, with its build recording the binaries' salt as "spelled" for serving to map. */
static void conv_make(const char *dir, const char *salt)
{
    char rel[MAX_PATH * 2], text[600], path[MAX_PATH * 2];
    FILE *f = NULL;
    static const char bytes[] = "MD6\0\0\0material mods/cvsalt00/skin\0";
    _snprintf_s(text, sizeof text, _TRUNCATE,
                "{\r\n  \"name\": \"Converted demon\",\r\n  \"snapmap-plus\": {\"salt\": \"%s\"}\r\n}\r\n", salt);
    mt_write(dir, "mod.json", text);
    mt_write(dir, FB_BASE, "{\r\n\tinherit = \"monster/imp\";\r\n}");
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\meshes\\m.bmd6model", dir);
    mt_mkdirs_for(path);
    if (fopen_s(&f, path, "wb") == 0 && f) { fwrite(bytes, 1, sizeof bytes, f); fclose(f); }
}

static void test_converter_salt(const char *tmp)
{
    char root[MAX_PATH], a[MAX_PATH], b[MAX_PATH], salt[SH_SALT_LEN + 1], before[2048], after[2048], *mj0, *mj1;
    sh_ms_sync_stats ss;
    sh_ms_list list;
    const sh_ms_entry *e;
    int usable;
    printf("-- salt: a new folder an outside converter salted keeps its salt; a second one of that salt is a new mod whose binaries serving maps\n");
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\converted\\mods", tmp);
    CHECK(sh_ms_set_root(root));
    _snprintf_s(a, sizeof a, _TRUNCATE, "%s\\Converted demon", root);
    conv_make(a, "cvsalt00");
    mj0 = slurp(a, "mod.json", NULL);
    CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.rebuilt == 1 && ss.failed == 0 && ss.resalted == 0);
    CHECK(entry_of("Converted demon", salt, NULL, &usable) && usable && !strcmp(salt, "cvsalt00"));
    mj1 = slurp(a, "mod.json", NULL);
    CHECK(mj0 && mj1 && !strcmp(mj0, mj1));
    free(mj0);
    free(mj1);
    /* The same converter output again, in another folder. */
    _snprintf_s(b, sizeof b, _TRUNCATE, "%s\\Converted demon again", root);
    conv_make(b, "cvsalt00");
    dir_names(b, before, sizeof before);
    mj0 = slurp(b, "meshes\\m.bmd6model", NULL);
    CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.resalted == 1);
    CHECK(sh_ms_enumerate(&list));
    e = find_entry(&list, "Converted demon again");
    CHECK(e && sh_ms_entry_usable(e) && strcmp(e->salt, "cvsalt00") && !strcmp(e->bundle.spelled, "cvsalt00"));
    CHECK(sh_ms_entry_usable(find_entry(&list, "Converted demon")));
    sh_ms_list_free(&list);
    dir_names(b, after, sizeof after);
    mj1 = slurp(b, "meshes\\m.bmd6model", NULL);
    CHECK(mj0 && mj1 && !memcmp(mj0, mj1, 30));   /* the binary as the converter wrote it */
    (void)after;
    free(mj0);
    free(mj1);
    CHECK(entry_of("Converted demon", salt, NULL, &usable) && usable && !strcmp(salt, "cvsalt00"));
}

/* The baker for a speech decl (modbundle.h sh_mb_set_speech_baker): the line is its name, spoken back. */
static int spoken_baker(const char *salt, const char *name, const char *path, const char *text, size_t len,
                        const char *cache_dir, unsigned char **wav, size_t *wav_len, char *why, size_t why_len)
{
    (void)salt; (void)path; (void)cache_dir; (void)why; (void)why_len;
    if (!name || len < 13 || strncmp(text, "{ type speech", 13)) return 0;   /* SH_LOOK_SAME */
    *wav_len = 5 + strlen(name);
    if (!(*wav = (unsigned char *)malloc(*wav_len + 1))) return 3;           /* SH_LOOK_OOM */
    memcpy(*wav, "RIFF-", 5);
    memcpy(*wav + 5, name, strlen(name) + 1);
    return 1;                                                                /* SH_LOOK_CHANGED */
}

static int bundle_holds(const sh_mb_bundle *b, const char *path)
{
    size_t i;
    for (i = 0; i < b->file_count; i++) if (!strcmp(b->files[i].path, path)) return 1;
    return 0;
}

/* A speech decl is a source of the mod's folder: the line it speaks is the mod's file. A new mod arrives whole and
 * is built where it lands; a built mod from elsewhere arrives as the files of its build, so with the recorded line
 * and without the decl, and speaks nothing. */
static void test_install_spoken(const char *tmp)
{
    char root[MAX_PATH], src[MAX_PATH], built[MAX_PATH], from[MAX_PATH * 2], name[HO_TEXT + 1], cause[600] = "", *wav;
    sh_ms_install_stats st;
    sh_mb_bundle b;
    printf("-- install: a line a speech decl spoke arrives as the recorded file\n");
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\spoken\\mods", tmp);
    _snprintf_s(src, sizeof src, _TRUNCATE, "%s\\spoken\\authoring\\talker", tmp);
    fb_make(src, "talker");
    mt_write(src, "sounds\\hello.decl", "{ type speech\r\n  text \"Welcome.\"\r\n}\r\n");
    CHECK(sh_ms_set_root(root));
    sh_mb_set_speech_baker(spoken_baker);
    memset(&b, 0, sizeof b);
    CHECK(HO2(name, cause, sh_ms_install_from_folder(src, &RESOLVER, HO_P(0), &st, &b, HO_P(1))));
    if (cause[0]) fprintf(stderr, "  install: %s\n", cause);
    CHECK(bundle_holds(&b, "audio/hello.wav") && !bundle_holds(&b, "sounds/hello.decl"));
    _snprintf_s(from, sizeof from, _TRUNCATE, "%s\\%s", root, name);
    CHECK(mt_has(from, "sounds\\hello.decl") && !mt_has(from, "audio\\hello.wav"));   /* the author's folder: the decl */
    sh_mb_free(&b);
    /* that built folder, taken elsewhere and installed into another store */
    _snprintf_s(built, sizeof built, _TRUNCATE, "%s\\spoken\\elsewhere\\talker", tmp);
    mt_mkdirs_for(built);
    CHECK(mt_copy_tree(from, built));
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\spoken2\\mods", tmp);
    CHECK(sh_ms_set_root(root));
    memset(&b, 0, sizeof b);
    cause[0] = 0;
    CHECK(HO2(name, cause, sh_ms_install_from_folder(built, &RESOLVER, HO_P(0), &st, &b, HO_P(1))));
    if (cause[0]) fprintf(stderr, "  install: %s\n", cause);
    CHECK(bundle_holds(&b, "audio/hello.wav") && !bundle_holds(&b, "sounds/hello.decl"));
    _snprintf_s(from, sizeof from, _TRUNCATE, "%s\\%s", root, name);
    CHECK(mt_has(from, "audio\\hello.wav") && !mt_has(from, "sounds\\hello.decl"));
    wav = slurp(from, "audio\\hello.wav", NULL);
    CHECK(wav && !strcmp(wav, "RIFF-hello"));
    free(wav);
    sh_mb_free(&b);
    sh_mb_set_speech_baker(NULL);
}

static void test_copy_gets_new_salt(const char *tmp)
{
    char root[MAX_PATH], a[MAX_PATH], b[MAX_PATH], c[MAX_PATH], sa[SH_SALT_LEN + 1], sb[SH_SALT_LEN + 1], sc[SH_SALT_LEN + 1];
    char ha[65], hb[65], rel[MAX_PATH], *mj0, *mj1, *t;
    sh_ms_sync_stats ss;
    sh_ms_list list;
    const sh_ms_entry *e;
    int usable;
    printf("-- copy: two root folders of one salt; the one built first keeps it, ties by path\n");
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\copies\\mods", tmp);
    CHECK(sh_ms_set_root(root));
    _snprintf_s(a, sizeof a, _TRUNCATE, "%s\\guards", root);
    fb_make(a, "guards");
    CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.rebuilt == 1);
    CHECK(entry_of("guards", sa, ha, &usable) && usable);
    /* Copied in Explorer: same block, same built, same files. */
    _snprintf_s(b, sizeof b, _TRUNCATE, "%s\\guards - Copy", root);
    CHECK(mt_copy_tree(a, b));
    CHECK(sh_ms_enumerate(&list));
    e = find_entry(&list, "guards - Copy");
    CHECK(e && e->refused && strstr(e->cause, "is a copy of your folder guards"));
    CHECK(sh_ms_entry_usable(find_entry(&list, "guards")));
    sh_ms_list_free(&list);
    CHECK(sh_ms_sync_pending() == 1);
    mj0 = slurp(a, "mod.json", NULL);
    g_logged = 0;
    CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.resalted == 1 && ss.rebuilt == 1 && ss.failed == 0);
    if (ss.failed) log_dump("copy");
    CHECK(log_has("MODS: store: mods\\guards - Copy is a copy of mods\\guards; it is a new mod now"));
    mj1 = slurp(a, "mod.json", NULL);
    CHECK(same_text(mj0, mj1));   /* the original is untouched */
    free(mj0);
    free(mj1);
    CHECK(entry_of("guards", sb, hb, &usable) && usable && !strcmp(sb, sa) && !strcmp(hb, ha));
    CHECK(entry_of("guards - Copy", sb, hb, &usable) && usable && strcmp(sb, sa) && strcmp(hb, ha));
    t = slurp(b, FB_ROW, NULL);   /* the copy's files name their neighbours by the mod's own names, so they follow its salt */
    CHECK(t && strstr(t, "inherit = \"entities/probe_base\""));
    free(t);
    /* A copy whose name sorts first, with the same "built": the folder the record names keeps the salt. */
    _snprintf_s(c, sizeof c, _TRUNCATE, "%s\\a copy", root);
    CHECK(mt_copy_tree(a, c));
    CHECK(sh_ms_enumerate(&list));
    e = find_entry(&list, "a copy");
    CHECK(e && e->refused && strstr(e->cause, "is a copy of your folder guards"));
    sh_ms_list_free(&list);
    CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.resalted == 1);
    CHECK(entry_of("guards", sb, NULL, &usable) && usable && !strcmp(sb, sa));
    CHECK(entry_of("a copy", sc, NULL, &usable) && usable && strcmp(sc, sa));
    /* Renamed and copied before a scan, so the record names neither: the
     * folder created first keeps the salt. */
    _snprintf_s(b, sizeof b, _TRUNCATE, "%s\\zz guards", root);
    CHECK(MoveFileA(a, b));
    Sleep(20);
    _snprintf_s(c, sizeof c, _TRUNCATE, "%s\\aa guards", root);
    CHECK(mt_copy_tree(b, c));
    CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.resalted == 1);
    CHECK(entry_of("zz guards", sb, NULL, &usable) && usable && !strcmp(sb, sa));
    CHECK(entry_of("aa guards", sc, NULL, &usable) && usable && strcmp(sc, sa));
    /* The record decides before the creation time: the folder at the path that held the salt keeps it. */
    _snprintf_s(c, sizeof c, _TRUNCATE, "%s\\older elsewhere", root);
    CHECK(MoveFileA(b, c));
    Sleep(20);
    CHECK(mt_copy_tree(c, b));
    CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.resalted == 1);
    CHECK(entry_of("zz guards", sb, NULL, &usable) && usable && !strcmp(sb, sa));
    CHECK(entry_of("older elsewhere", sc, NULL, &usable) && usable && strcmp(sc, sa));
}

static void test_earlier_shapes(const char *tmp)
{
    static const struct { const char *leaf, *file, *text, *cause; } cases[] = {
        { "format1", "mod.json", "{\"name\":\"Old\",\"snapmap-plus\":{\"format\":1,\"key\":\"alex.old\",\"build\":3}}",
          SH_MB_EARLIER },
        { "pkg", "package.json", "{\"id\":\"alex.pkg\",\"name\":\"Pkg\"}",
          SH_MB_EARLIER },
        { "withid", "mod.json", "{\"id\":\"alex.withid\",\"name\":\"With id\"}", SH_MB_EARLIER },
        { "withkey", "mod.json", "{\"key\":\"x\",\"name\":\"With key\"}", SH_MB_EARLIER },
        { "withscope", "mod.json", "{\"scope\":\"map\",\"name\":\"Scope\"}", SH_MB_EARLIER },
        { "hudschema", "mod.json", "{\"name\":\"Hud\",\"hud\":{\"schema\":1}}", SH_MB_EARLIER },
        { "notjson", "mod.json", "{\"name\": oops", "mod.json is not a valid JSON object" },
        { NULL, NULL, NULL, NULL } };
    char root[MAX_PATH], dir[MAX_PATH], *before[16], *after;
    sh_ms_sync_stats ss;
    sh_ms_list list;
    int i, n = 0;
    printf("-- earlier shapes: refused with their reason; nothing written\n");
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\earlier\\mods", tmp);
    CHECK(sh_ms_set_root(root));
    for (i = 0; cases[i].leaf; i++, n++) {
        _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\%s", root, cases[i].leaf);
        mt_write(dir, cases[i].file, cases[i].text);
        mt_write(dir, "images\\a.bimage", "bytes");
        before[i] = slurp(dir, cases[i].file, NULL);
    }
    CHECK(sh_ms_sync_pending() == 0);   /* nothing the scan can change */
    CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.failed == (unsigned)n && ss.rebuilt == 0 && ss.salted == 0);
    CHECK(sh_ms_enumerate(&list) && list.count == (size_t)n);
    for (i = 0; cases[i].leaf; i++) {
        const sh_ms_entry *e = find_entry(&list, cases[i].leaf);
        _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\%s", root, cases[i].leaf);
        after = slurp(dir, cases[i].file, NULL);
        CHECK(same_text(before[i], after));
        CHECK(e && e->refused && !sh_ms_entry_usable(e) && strstr(e->cause, cases[i].cause));
        if (e && !strstr(e->cause, cases[i].cause)) fprintf(stderr, "  %s: %s\n", cases[i].leaf, e->cause);
        free(after);
        free(before[i]);
    }
    {
        const sh_ms_entry *e = find_entry(&list, "format1");
        CHECK(e && !strcmp(e->cause, SH_MB_EARLIER));
    }
    sh_ms_list_free(&list);
}

typedef struct walk_seen { unsigned count; int saw_top, saw_maps; } walk_seen;
static int walk_note(void *context, const char *folder, const char *name)
{
    walk_seen *w = (walk_seen *)context;
    (void)folder;
    w->count++;
    if (!strcmp(name, "top")) w->saw_top = 1;
    if (!_strnicmp(name, "maps", 4)) w->saw_maps = 1;
    return 0;
}

#define RETIRED_WORDS "where earlier versions kept the mods of downloaded maps"

static void test_retired_places(const char *fixture, const char *tmp)
{
    char root[MAX_PATH], dir[MAX_PATH * 2], dir2[MAX_PATH * 2], src[MAX_PATH], name[HO_TEXT + 1], cause[HO_TEXT + 1] = "";
    char *before, *after;
    sh_ms_install_stats st;
    sh_ms_sync_stats ss;
    sh_ms_list list;
    walk_seen seen;
    char **mods = NULL;
    size_t count = 0;
    printf("-- mods\\maps\\ is retired: never walked, listed, built or written; named explicitly it is refused\n");
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\retired\\mods", tmp);
    _snprintf_s(src, sizeof src, _TRUNCATE, "%s\\retired\\in\\one", tmp);
    mt_mkdirs_for(src);
    CHECK(mt_copy_tree(fixture, src));
    CHECK(sh_ms_set_root(root));
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\top", root);
    make_small_mod(dir, "top");
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\maps\\X", root);
    make_small_mod(dir, "x");
    _snprintf_s(dir2, sizeof dir2, _TRUNCATE, "%s\\maps\\Hell Arena\\Y", root);
    make_small_mod(dir2, "y");
    before = slurp(dir, "mod.json", NULL);
    memset(&seen, 0, sizeof seen);
    CHECK(sh_ms_walk(walk_note, &seen) && seen.count == 1 && seen.saw_top && !seen.saw_maps);
    CHECK(sh_ms_find_mods(root, &mods, &count) && count == 1);
    sh_ms_find_free(mods, count);
    CHECK(sh_ms_enumerate(&list) && list.count == 1 && find_entry(&list, "top") && !find_entry(&list, "maps\\X") &&
          !find_entry(&list, "maps\\Hell Arena\\Y"));
    sh_ms_list_free(&list);
    CHECK(sh_ms_inspect("maps\\X", 0, &list) && !list.count);
    sh_ms_list_free(&list);
    /* The scan builds the root's mod and leaves mods\maps\ untouched. */
    CHECK(sh_ms_sync_pending() == 1);
    CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.salted == 1 && ss.rebuilt == 1 && ss.folders == 1 && ss.failed == 0);
    CHECK(sh_ms_sync_pending() == 0);
    after = slurp(dir, "mod.json", NULL);
    CHECK(same_text(before, after) && after && !strstr(after, "salt"));
    free(before);
    free(after);
    CHECK(sh_ms_enumerate(&list) && list.count == 1 && !find_entry(&list, "maps\\X"));
    sh_ms_list_free(&list);
    /* Named explicitly, a folder of mods\maps\ is refused with the sentence and nothing is written. */
    cause[0] = 0;
    CHECK(HO(cause, sh_ms_assign_salt(dir, "x", NULL, HO_P(0))) == -1 && strstr(cause, "This folder is in the \"maps\" folder of your mods") &&
          strstr(cause, RETIRED_WORDS));
    cause[0] = 0;
    CHECK(!HO2(name, cause, sh_ms_install_from_folder(dir, &RESOLVER, HO_P(0), &st, NULL, HO_P(1))) &&
          strstr(cause, "This folder is in the \"maps\" folder of your mods") && strstr(cause, RETIRED_WORDS));
    cause[0] = 0;
    CHECK(!HO2(name, cause, sh_ms_install_from_folder(dir2, &RESOLVER, HO_P(0), &st, NULL, HO_P(1))) &&
          strstr(cause, RETIRED_WORDS));
    cause[0] = 0;
    CHECK(!HO2(name, cause, sh_ms_install_to_root(dir, NULL, HO_P(0), &st, NULL, HO_P(1))) && strstr(cause, RETIRED_WORDS));
    after = slurp(dir, "mod.json", NULL);
    CHECK(after && !strstr(after, "salt") && mt_exists(dir2));
    free(after);
    {
        char dest[MAX_PATH * 2];
        _snprintf_s(dest, sizeof dest, _TRUNCATE, "%s\\X", root);
        CHECK(!mt_exists(dest));   /* nothing landed at the root */
    }
    CHECK(sh_ms_enumerate(&list) && list.count == 1);
    sh_ms_list_free(&list);
}

#define AC_SALT "stagedsl"
#define AC_FILE "assets\\data\\mods\\" AC_SALT "\\thing.txt"
#define AC_REF  "entities\\ref.decl"

static void test_add_copy(const char *tmp)
{
    char root[MAX_PATH], staged[MAX_PATH], path[MAX_PATH * 2], name[HO_TEXT + 1], cause[HO_TEXT + 1] = "", s1[SH_SALT_LEN + 1],
        s2[SH_SALT_LEN + 1], rel[MAX_PATH * 2], names0[512], names1[512], *t, *mj0, *mj1;
    static const char MODJSON[] = "{\"name\":\"Staged thing\",\"version\":\"1.0.0\",\"author\":\"tester\"}";
    sh_ms_sync_stats ss;
    printf("-- add to my mods: a staged folder becomes mods\\<name> under a new salt, its files and references moved\n");
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\addcopy\\mods", tmp);
    _snprintf_s(staged, sizeof staged, _TRUNCATE, "%s\\addcopy\\staged\\one", tmp);
    mt_mkdirs_for(staged);
    CHECK(sh_ms_set_root(root));
    mt_write(staged, "mod.json", MODJSON);
    mt_write(staged, AC_FILE, "{\r\n\tinherit = \"mods/" AC_SALT "/base\";\r\n}");
    mt_write(staged, AC_REF, "{\r\n\tinherit = \"mods/" AC_SALT "/thing\";\r\n}");
    mt_write(staged, "images\\a.bimage", "bytes of the staged image");
    dir_names(staged, names0, sizeof names0);
    mj0 = slurp(staged, "mod.json", NULL);

    CHECK(HO2(name, cause, sh_ms_add_copy(staged, MODJSON, strlen(MODJSON), AC_SALT, "My Copy", HO_P(0), HO_P(1))));
    if (cause[0]) fprintf(stderr, "  add_copy: %s\n", cause);
    CHECK(!strcmp(name, "My Copy"));
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\My Copy", root);
    CHECK(mt_has(path, "mod.json") && mt_has(path, "images\\a.bimage"));
    CHECK(entry_of("My Copy", s1, NULL, NULL) && sh_salt_valid(s1, strlen(s1)) && strcmp(s1, AC_SALT));
    /* The file is under the new salt's folder; the old salt's path is gone. */
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "assets\\data\\mods\\%s\\thing.txt", s1);
    CHECK(mt_has(path, rel) && !mt_has(path, AC_FILE));
    t = slurp(path, rel, NULL);
    CHECK(t && strstr(t, s1) && !strstr(t, AC_SALT));
    free(t);
    t = slurp(path, AC_REF, NULL);
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "mods/%s/thing", s1);
    CHECK(t && strstr(t, rel) && !strstr(t, "mods/" AC_SALT "/"));
    free(t);
    /* The staged folder is only read. */
    dir_names(staged, names1, sizeof names1);
    mj1 = slurp(staged, "mod.json", NULL);
    CHECK(!strcmp(names0, names1) && same_text(mj0, mj1) && mt_has(staged, AC_FILE));
    t = slurp(staged, AC_REF, NULL);
    CHECK(t && strstr(t, "mods/" AC_SALT "/thing"));
    free(t);
    free(mj0);
    free(mj1);
    /* The scan keeps the new salt (the folder's block holds it: it is not a copy). */
    CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.resalted == 0);
    CHECK(entry_of("My Copy", s2, NULL, NULL) && !strcmp(s1, s2));

    /* A second copy with the same name is "(2)" with a salt of its own. */
    cause[0] = 0;
    CHECK(HO2(name, cause, sh_ms_add_copy(staged, MODJSON, strlen(MODJSON), AC_SALT, "My Copy", HO_P(0), HO_P(1))));
    if (cause[0]) fprintf(stderr, "  add_copy 2: %s\n", cause);
    CHECK(!strcmp(name, "My Copy (2)"));
    CHECK(entry_of("My Copy (2)", s2, NULL, NULL) && sh_salt_valid(s2, strlen(s2)) && strcmp(s2, s1) && strcmp(s2, AC_SALT));
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\My Copy (2)", root);
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "assets\\data\\mods\\%s\\thing.txt", s2);
    CHECK(mt_has(path, rel));
    /* Nothing to copy: refused with a cause. */
    CHECK(!HO2(name, cause, sh_ms_add_copy(staged, MODJSON, strlen(MODJSON), "bad", "x", HO_P(0), HO_P(1))) && cause[0]);
}

static void test_new_mod(const char *tmp)
{
    char root[MAX_PATH], salt[SH_MB_ID_MAX + 1], folder[MAX_PATH * 2], example[MAX_PATH], cause[600] = "", want[200], *t;
    char s2[SH_MB_ID_MAX + 1];
    sh_ms_sync_stats ss;
    size_t fl;
    int usable;
    printf("-- new mod: a folder named after it, its salt in the block, an example in the mod's folders\n");
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\newmod\\mods", tmp);
    CHECK(sh_ms_set_root(root));
    CHECK(HO3(folder, example, cause, sh_ms_new_mod_example("Hell Guards", salt, HO_P(0), HO_P(1), HO_P(2))));
    if (cause[0]) fprintf(stderr, "  new mod: %s\n", cause);
    fl = strlen(folder);
    CHECK(sh_salt_valid(salt, strlen(salt)) && fl > 11 && !strcmp(folder + fl - 12, "\\Hell Guards"));
    CHECK(!strcmp(example, "entities/example_crate.decl"));
    t = slurp(folder, "mod.json", NULL);
    CHECK(t && !strstr(t, "\"strings\"") && strstr(t, "\"format\": 2") && strstr(t, salt));
    free(t);
    CHECK(!mt_has(folder, "editor\\toybox.json") && !mt_has(folder, "editor\\strings.json"));
    t = slurp(folder, example, NULL);
    CHECK(t && strstr(t, "type prop") && strstr(t, "name \"Example crate\"") &&
          strstr(t, "models/snapmaps/props/new/crate01.lwo") && !strstr(t, salt));
    free(t);
    CHECK(sh_mb_descriptor_state(folder) == SH_MB_DESC_BUILT);
    CHECK(HO2(folder, cause, sh_ms_new_mod("Hell Guards", s2, HO_P(0), HO_P(1))) && strstr(folder, "Hell Guards (2)") && strcmp(s2, salt));
    CHECK(HO2(folder, cause, sh_ms_new_mod("maps", s2, HO_P(0), HO_P(1))) && strstr(folder, "\\maps mod"));
    CHECK(!HO2(folder, cause, sh_ms_new_mod("   ", s2, HO_P(0), HO_P(1))) && strstr(cause, "needs a name"));
    g_logged = 0;
    /* The example names the game's crate model and prop rows: a resolver
     * that has the whole game. */
    CHECK(sh_ms_sync(&GAME, &ss) && ss.salted == 0);
    if (ss.failed) log_dump("new mod");
    CHECK(entry_of("Hell Guards", s2, NULL, &usable) && !strcmp(s2, salt) && usable);
    {
        char second[MAX_PATH * 2], src[MAX_PATH * 2], dest[MAX_PATH * 2], imported[MAX_PATH];
        sh_ms_install_stats st;
        _snprintf_s(src, sizeof src, _TRUNCATE, "%s\\Hell Guards", root);
        _snprintf_s(second, sizeof second, _TRUNCATE, "%s\\newmod-import\\mods", tmp);
        mt_write(src, "map-modules\\hall.decl", "{ type module, title Hall, source room, size { 2048, 2048, 512 } }");
        mt_write(src, "map-modules\\hall.source.json", "{\"source\":\"doom2016-stock\",\"recipe\":{\"map\":\"maps/game/test\"},"
                 "\"resources\":[],\"files\":{\"map-modules/hall.decl\":{\"mode\":\"derived\"}}}");
        mt_write(src, "gameplay\\requirements.json", "{\"cvars\":{\"g_test\":2}}");
        mt_write(src, "gameplay\\carriers.json", "{\"animation_events\":[]}");
        CHECK(sh_ms_set_root(second));
        CHECK(HO2(imported, cause, sh_ms_install_from_folder(src, &GAME, HO_P(0), &st, NULL, HO_P(1))));
        _snprintf_s(dest, sizeof dest, _TRUNCATE, "%s\\%s", second, imported);
        CHECK(mt_has(dest, "map-modules\\hall.source.json") && mt_has(dest, "gameplay\\requirements.json"));
        CHECK(mt_has(dest, "gameplay\\carriers.json"));
        CHECK(mt_has(dest, "entities\\example_crate.decl") && !mt_has(dest, "editor\\toybox.json") &&
              !mt_has(dest, "decls\\snapeditorentitydef\\example_crate.decl"));
        CHECK(sh_ms_sync(&GAME, &ss) && !ss.failed);
    }
}

typedef struct lock_job {
    char folder[MAX_PATH * 2];
    int ok;
    ULONGLONG done_at;
    char cause[512];
} lock_job;

static DWORD WINAPI install_thread(void *p)
{
    lock_job *j = (lock_job *)p;
    sh_ms_install_stats st;
    char name[HO_TEXT + 1];
    j->ok = HO2(name, j->cause, sh_ms_install_from_folder(j->folder, &RESOLVER, HO_P(0), &st, NULL, HO_P(1)));
    j->done_at = GetTickCount64();
    return 0;
}

typedef struct hold_job { unsigned waits; volatile LONG held; ULONGLONG released_at; } hold_job;

/* Stands for a long store step: holds the store lock (recursively) until
 * another thread is waiting for it. */
static DWORD WINAPI hold_thread(void *p)
{
    hold_job *h = (hold_job *)p;
    int i;
    modlibrary_lock();
    modlibrary_lock();   /* recursive */
    InterlockedExchange(&h->held, 1);
    for (i = 0; i < 60000 && modlibrary_lock_waits() == h->waits; i++) Sleep(1);
    h->released_at = GetTickCount64();
    modlibrary_unlock();
    modlibrary_unlock();
    return 0;
}

/* Stands for another process: takes a named lock through its own handle (store_lock.h) and lets go once
 * `waits` moves, or after `ms` when there is no wait count to watch. */
typedef struct named_job {
    wchar_t name[64];
    unsigned waits;
    DWORD ms;
    volatile LONG held;
    ULONGLONG released_at;
} named_job;

static DWORD WINAPI named_holder(void *p)
{
    named_job *j = (named_job *)p;
    HANDLE h = CreateMutexW(NULL, FALSE, j->name);
    int i;
    if (!h || WaitForSingleObject(h, 10000) != WAIT_OBJECT_0) { InterlockedExchange(&j->held, -1); return 0; }
    InterlockedExchange(&j->held, 1);
    if (j->ms) Sleep(j->ms);
    else for (i = 0; i < 60000 && modlibrary_lock_waits() == j->waits; i++) Sleep(1);
    j->released_at = GetTickCount64();
    ReleaseMutex(h);
    CloseHandle(h);
    return 0;
}

static DWORD WINAPI read_build_cause(void *folder)
{
    char *cause = sh_ms_build_cause((const char *)folder);
    int found = cause && !strcmp(cause, "missing declaration");
    free(cause);
    return found;
}

/* Reading an index diagnostic must finish even while a different thread owns the store. */
static void test_build_cause_during_store_write(const char *tmp)
{
    DWORD result = 0, wait;
    sh_ms_note_build_failure(tmp, "missing declaration");
    modlibrary_lock();
    HANDLE reader = CreateThread(NULL, 0, read_build_cause, (void *)tmp, 0, NULL);
    CHECK(reader != NULL);
    wait = reader ? WaitForSingleObject(reader, 3000) : WAIT_FAILED;
    modlibrary_unlock();
    CHECK(wait == WAIT_OBJECT_0);
    if (reader) {
        CHECK(WaitForSingleObject(reader, 3000) == WAIT_OBJECT_0);
        CHECK(GetExitCodeThread(reader, &result) && result == 1);
        CloseHandle(reader);
    }
}

static void test_named_locks(const char *tmp)
{
    char root[MAX_PATH], *text = NULL;
    wchar_t wroot[MAX_PATH], a[64], b[64];
    named_job j;
    HANDLE th;
    ULONGLONG got;
    printf("-- lock: the store and its record share the mods folder's named lock with other processes\n");
    /* One name for one folder however it is spelled; another folder, another name. */
    CHECK(sh_store_lock_name(L"C:\\Users\\A\\AppData\\Local\\snapmap-plus\\mods", a, 64));
    CHECK(sh_store_lock_name(L"\\\\?\\c:/users/a/appdata/local/snapmap-plus/MODS\\", b, 64));
    CHECK(!wcscmp(a, b) && !wcsncmp(a, L"Local\\snapmap-plus-mods-", 24) && wcslen(a) == 24 + 16);
    CHECK(sh_store_lock_name(L"C:\\Users\\A\\AppData\\Local\\snapmap-plus\\mods2", b, 64) && wcscmp(a, b) != 0);
    /* The literal vector the installer's Go lock name is checked against (installer/subscribe_windows_test.go). */
    CHECK(sh_store_lock_name(L"C:\\Users\\Player\\AppData\\Local\\snapmap-plus\\mods", b, 64) &&
          !wcscmp(b, L"Local\\snapmap-plus-mods-f10b5a05a51ec3b3"));
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\named\\mods", tmp);
    CHECK(sh_ms_set_root(root));
    MultiByteToWideChar(CP_UTF8, 0, root, -1, wroot, MAX_PATH);
    /* The store lock held through another handle: modlibrary_lock waits for it. */
    memset(&j, 0, sizeof j);
    CHECK(sh_store_lock_name(wroot, j.name, 64));
    j.waits = modlibrary_lock_waits();
    th = CreateThread(NULL, 0, named_holder, &j, 0, NULL);
    CHECK(th != NULL);
    while (th && !InterlockedCompareExchange(&j.held, 0, 0)) Sleep(1);
    CHECK(j.held == 1);
    modlibrary_lock();
    got = GetTickCount64();
    modlibrary_unlock();
    CHECK(modlibrary_lock_waits() > j.waits && got >= j.released_at);
    if (th) { WaitForSingleObject(th, 60000); CloseHandle(th); }
    /* The record waits for the same lock: a section is read only after the
     * holder let go. */
    memset(&j, 0, sizeof j);
    CHECK(sh_store_lock_name(wroot, j.name, 64));
    j.waits = modlibrary_lock_waits();
    th = CreateThread(NULL, 0, named_holder, &j, 0, NULL);
    CHECK(th != NULL);
    while (th && !InterlockedCompareExchange(&j.held, 0, 0)) Sleep(1);
    CHECK(j.held == 1);
    (void)sh_mb_record_get(root, "salts", &text);
    got = GetTickCount64();
    free(text);
    CHECK(got >= j.released_at && j.released_at != 0);
    if (th) { WaitForSingleObject(th, 60000); CloseHandle(th); }
}

static void test_lock(const char *tmp)
{
    char root[MAX_PATH], cause[600];
    hold_job h = { 0, 0, 0 };
    lock_job a, c;
    HANDLE th, ti[2];
    sh_ms_verify_stats vs;
    unsigned waits = modlibrary_lock_waits();
    h.waits = waits;
    printf("-- lock: a second installer waits for the holder; two at once both succeed\n");
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\lock\\mods", tmp);
    CHECK(sh_ms_set_root(root));
    memset(&a, 0, sizeof a);
    memset(&c, 0, sizeof c);
    _snprintf_s(a.folder, sizeof a.folder, _TRUNCATE, "%s\\lock\\in\\lockone", tmp);
    _snprintf_s(c.folder, sizeof c.folder, _TRUNCATE, "%s\\lock\\in\\locktwo", tmp);
    make_small_mod(a.folder, "lockone");
    make_small_mod(c.folder, "locktwo");
    th = CreateThread(NULL, 0, hold_thread, &h, 0, NULL);
    CHECK(th != NULL);
    while (th && !InterlockedCompareExchange(&h.held, 0, 0)) Sleep(1);
    ti[0] = CreateThread(NULL, 0, install_thread, &a, 0, NULL);
    CHECK(ti[0] != NULL);
    if (ti[0]) WaitForSingleObject(ti[0], 60000);
    if (th) WaitForSingleObject(th, 60000);
    CHECK(a.ok);
    if (!a.ok) fprintf(stderr, "  waiting install: %s\n", a.cause);
    CHECK(a.done_at >= h.released_at);
    if (ti[0]) CloseHandle(ti[0]);
    if (th) CloseHandle(th);
    _snprintf_s(a.folder, sizeof a.folder, _TRUNCATE, "%s\\lock\\in\\lockthree", tmp);
    make_small_mod(a.folder, "lockthree");
    a.ok = 0;
    ti[0] = CreateThread(NULL, 0, install_thread, &a, 0, NULL);
    ti[1] = CreateThread(NULL, 0, install_thread, &c, 0, NULL);
    CHECK(ti[0] && ti[1]);
    if (ti[0] && ti[1]) WaitForMultipleObjects(2, ti, TRUE, 60000);
    CHECK(a.ok && c.ok);
    if (!a.ok || !c.ok) fprintf(stderr, "  parallel installs: %s / %s\n", a.cause, c.cause);
    if (ti[0]) CloseHandle(ti[0]);
    if (ti[1]) CloseHandle(ti[1]);
    CHECK(HO(cause, sh_ms_verify("lockone", &vs, HO_P(0))) && HO(cause, sh_ms_verify("locktwo", &vs, HO_P(0))));
    modlibrary_lock();
    CHECK(HO(cause, sh_ms_verify("lockthree", &vs, HO_P(0))));
    modlibrary_unlock();
    /* The store itself is not a mod, nor a folder inside a mod. */
    {
        char name[HO_TEXT + 1], path[MAX_PATH * 2];
        sh_ms_install_stats st;
        CHECK(!HO2(name, cause, sh_ms_install_from_folder(root, &RESOLVER, HO_P(0), &st, NULL, HO_P(1))));
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\lockone\\assets", root);
        CHECK(!HO2(name, cause, sh_ms_install_from_folder(path, &RESOLVER, HO_P(0), &st, NULL, HO_P(1))));
    }
}

static volatile LONG g_boot_rescans, g_boot_settled;
static HANDLE publish_entered, publish_release, reader_started;

static int held_publication(int rebuilt)
{
    (void)rebuilt;
    SetEvent(publish_entered);
    return WaitForSingleObject(publish_release, 10000) == WAIT_OBJECT_0;
}

static DWORD WINAPI open_during_boot(void *unused)
{
    (void)unused;
    SetEvent(reader_started);
    sh_ms_boot_wait_for_map();
    return 0;
}

static void test_map_open_waits_for_publication(void)
{
    sh_ms_boot_wait_for_map();
    publish_entered = CreateEventW(NULL, TRUE, FALSE, NULL);
    publish_release = CreateEventW(NULL, TRUE, FALSE, NULL);
    reader_started = CreateEventW(NULL, TRUE, FALSE, NULL);
    sh_ms_boot_begin();
    HANDLE reader = CreateThread(NULL, 0, open_during_boot, NULL, 0, NULL);
    CHECK(WaitForSingleObject(reader_started, 5000) == WAIT_OBJECT_0);
    CHECK(WaitForSingleObject(reader, 0) == WAIT_TIMEOUT);
    CHECK(sh_ms_boot_sync(&RESOLVER, held_publication, 1) == 1);
    sh_ms_boot_release();
    CHECK(WaitForSingleObject(publish_entered, 5000) == WAIT_OBJECT_0);
    CHECK(WaitForSingleObject(reader, 0) == WAIT_TIMEOUT);
    SetEvent(publish_release);
    CHECK(WaitForSingleObject(reader, 5000) == WAIT_OBJECT_0);
    CloseHandle(reader);
    CloseHandle(reader_started);
    CloseHandle(publish_entered);
    CloseHandle(publish_release);
}
static int boot_rescan(int rebuilt)
{
    if (rebuilt) InterlockedIncrement(&g_boot_rescans);
    InterlockedIncrement(&g_boot_settled);
    return 1;
}

static void test_boot_sync(const char *fixture, const char *tmp)
{
    char root[MAX_PATH], a[MAX_PATH * 2], c[MAX_PATH * 2];
    const char *mj;
    int i;
    sh_ms_list list;
    const sh_ms_entry *e;
    printf("-- boot: folders not built yet are salted and built as a scan does, then indexed\n");
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\boot\\mods", tmp);
    _snprintf_s(a, sizeof a, _TRUNCATE, "%s\\boot", tmp);
    CreateDirectoryA(a, NULL);
    CreateDirectoryA(root, NULL);
    CHECK(sh_ms_set_root(root));
    CHECK(sh_ms_sync_pending() == 0);
    g_boot_rescans = 0;
    CHECK(sh_ms_boot_sync(&RESOLVER, boot_rescan, 0) == 0 && g_boot_rescans == 0 && g_boot_settled == 1);
    /* A salted folder never built, and a new folder in an organizing folder. */
    _snprintf_s(a, sizeof a, _TRUNCATE, "%s\\alex.r2-imp", root);
    CHECK(mt_copy_tree(fixture, a));
    _snprintf_s(c, sizeof c, _TRUNCATE, "%s\\campaign\\alexboot", root);
    mt_write(c, "mod.json", "{\"version\":\"0.1.0\",\"name\":\"Boot\"}");
    mt_write(c, "entities\\thing.decl", "{\r\n\tinherit = \"prop/prop_base\";\r\n}");
    CHECK(sh_ms_enumerate(&list));
    e = find_entry(&list, "alex.r2-imp");
    CHECK(e && !e->loaded && strstr(e->cause, "not built"));
    sh_ms_list_free(&list);
    CHECK(sh_ms_sync_pending() == 2);
    g_logged = 0;
    CHECK(sh_ms_boot_sync(&RESOLVER, boot_rescan, 0) == 2 && g_boot_rescans == 1 && g_boot_settled == 2);
    CHECK(log_has("MODS: store: boot: 2 folder(s) not built yet") && log_has("MODS: store: boot: 2 of 2 folder(s) built (0 refused)"));
    if (!log_has("2 of 2 folder(s) built")) log_dump("boot");
    mj = slurp(a, SH_MB_BUILD_MANIFEST, NULL);
    CHECK(mj && strstr(mj, "\"build\""));
    CHECK(sh_ms_enumerate(&list));
    CHECK(sh_ms_entry_usable(find_entry(&list, "alex.r2-imp")) && sh_ms_entry_usable(find_entry(&list, "campaign\\alexboot")));
    sh_ms_list_free(&list);
    CHECK(sh_ms_sync_pending() == 0 && sh_ms_boot_sync(&RESOLVER, boot_rescan, 0) == 0 && g_boot_rescans == 1);
    /* An edit made while the game was closed is built in the background, then indexed. */
    {
        mt_write(c, "entities\\thing.decl", "{\r\n\tinherit = \"prop/prop_base\";\r\n\t// edited\r\n}");
    }
    CHECK(sh_ms_sync_pending() == 1);
    CHECK(sh_ms_boot_sync(&RESOLVER, boot_rescan, 1) == 1);
    sh_ms_boot_release();
    for (i = 0; i < 400 && InterlockedCompareExchange(&g_boot_rescans, 0, 0) < 2; i++) Sleep(25);
    CHECK(g_boot_rescans == 2);
    for (i = 0; i < 400 && sh_ms_sync_pending() != 0; i++) Sleep(25);
    CHECK(sh_ms_sync_pending() == 0);
}

static HANDLE g_between_seen;
static volatile LONG g_between_calls;
static void boot_between(unsigned built)
{
    unsigned waits = modlibrary_lock_waits();
    int i;
    (void)built;
    if (InterlockedIncrement(&g_between_calls) != 1) return;
    SetEvent(g_between_seen);
    for (i = 0; i < 60000 && modlibrary_lock_waits() == waits; i++) Sleep(1);
}

static void test_boot_release(const char *tmp)
{
    char a[MAX_PATH * 2], c[MAX_PATH * 2];
    unsigned waits;
    LONG rescans, at_lock;
    int i, built_at_lock;
    printf("-- boot: the scan waits for the startup install, then yields the store between folders\n");
    _snprintf_s(a, sizeof a, _TRUNCATE, "%s\\boot\\mods\\alex.r2-imp", tmp);
    _snprintf_s(c, sizeof c, _TRUNCATE, "%s\\boot\\mods\\campaign\\alexboot", tmp);
    mt_append(a, "entities\\imp_copy.decl", "\r\n// edited at boot\r\n");
    mt_write(c, "entities\\thing.decl", "{\r\n\tinherit = \"prop/prop_base\";\r\n\t// edited twice\r\n}");
    CHECK(sh_ms_sync_pending() == 2);
    sh_ms_test_boot_rearm();
    rescans = InterlockedCompareExchange(&g_boot_rescans, 0, 0);
    CHECK(sh_ms_boot_sync(&RESOLVER, boot_rescan, 1) == 1);
    waits = modlibrary_lock_waits();
    for (i = 0; i < 20; i++) { modlibrary_lock(); Sleep(10); modlibrary_unlock(); }
    CHECK(modlibrary_lock_waits() == waits);
    CHECK(sh_ms_sync_pending() == 2 && g_boot_rescans == rescans);   /* nothing built before the release */
    CHECK(!sh_ms_boot_released());
    g_between_seen = CreateEventW(NULL, TRUE, FALSE, NULL);
    g_between_calls = 0;
    sh_ms_test_between_folders = boot_between;
    g_logged = 0;
    sh_ms_boot_release();
    CHECK(sh_ms_boot_released());
    CHECK(WaitForSingleObject(g_between_seen, 20000) == WAIT_OBJECT_0);
    modlibrary_lock();   /* the build holds the store: this waits until its hand-over */
    at_lock = InterlockedCompareExchange(&g_boot_rescans, 0, 0);
    built_at_lock = log_count(" built: ");
    modlibrary_unlock();
    /* The waiting thread got the store between the two folders: one built,
     * not yet indexed; the build then resumed and finished. */
    CHECK(at_lock == rescans && built_at_lock == 1);

    for (i = 0; i < 800 && InterlockedCompareExchange(&g_boot_rescans, 0, 0) == rescans; i++) Sleep(25);
    CHECK(g_boot_rescans == rescans + 1);
    for (i = 0; i < 400 && !log_has("MODS: store: boot: 2 of 2 folder(s) built"); i++) Sleep(25);
    CHECK(log_has("MODS: store: boot: the startup install released the store after"));
    CHECK(log_has("MODS: store: boot: 2 of 2 folder(s) built (0 refused)"));
    CHECK(sh_ms_sync_pending() == 0);
    sh_ms_test_between_folders = NULL;
    CloseHandle(g_between_seen);
}

static DWORD WINAPI wait_for_rows(void *rows)
{
    sh_ms_boot_wait_for_rows(rows);
    return 0;
}

static void pause_before_last(unsigned built)
{
    if (built != 2) return;
    SetEvent(publish_entered);
    WaitForSingleObject(publish_release, 10000);
}

static void test_boot_priority(const char *tmp)
{
    char root[MAX_PATH], dirs[3][MAX_PATH * 2], image[MAX_PATH * 2];
    sh_modmanifest_row rows[3] = {0};
    sh_ms_sync_stats st;
    sh_ms_boot_wait_for_rows(NULL);
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\priority\\mods", tmp);
    CHECK(sh_ms_set_root(root));
    for (int i = 0; i < 3; ++i) {
        _snprintf_s(dirs[i], sizeof dirs[i], _TRUNCATE, "%s\\pack%d", root, i);
        make_small_mod(dirs[i], "priority");
        /* A real binary prefix. The salt check must not reopen it after a decl edit. */
        _snprintf_s(image, sizeof image, _TRUNCATE, "%s\\images\\a.bimage", dirs[i]);
        FILE *f = NULL;
        CHECK(!fopen_s(&f, image, "ab") && f);
        if (f) { fputc(0, f); fclose(f); }
    }
    CHECK(sh_ms_sync(&RESOLVER, &st) && st.rebuilt == 3);
    for (int i = 0; i < 3; ++i) {
        sh_mb_bundle b;
        CHECK(sh_mb_load_folder(dirs[i], &b));
        strcpy_s(rows[i].salt, sizeof rows[i].salt, b.id);
        sh_mb_free(&b);
        mt_write(dirs[i], "entities\\thing.decl", "{ inherit = \"prop/prop_base\"; }");
    }
    HANDLE held = CreateFileA(image, GENERIC_READ, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(held != INVALID_HANDLE_VALUE);
    sh_ms_boot_begin();
    publish_entered = CreateEventW(NULL, TRUE, FALSE, NULL);
    publish_release = CreateEventW(NULL, TRUE, FALSE, NULL);
    waiting_for_index = CreateEventW(NULL, FALSE, FALSE, NULL);
    sh_ms_test_between_folders = pause_before_last;
    g_boot_rescans = 0;
    g_logged = 0;
    sh_modmanifest_list wanted = { &rows[2], 1 };
    HANDLE first = CreateThread(NULL, 0, wait_for_rows, &wanted, 0, NULL);
    CHECK(WaitForSingleObject(waiting_for_index, 5000) == WAIT_OBJECT_0);
    CHECK(sh_ms_boot_sync(&RESOLVER, boot_rescan, 1));
    sh_ms_boot_release();
    CHECK(WaitForSingleObject(publish_entered, 5000) == WAIT_OBJECT_0);
    CHECK(WaitForSingleObject(first, 5000) == WAIT_OBJECT_0);
    CHECK(g_boot_rescans == 1 && log_has("pack2 built:") && !sh_ms_boot_pending_folder(dirs[2]));
    /* The early index keeps each identity, but never serves a stale build. */
    sh_ms_list list;
    CHECK(sh_ms_enumerate(&list));
    for (int i = 0; i < 3; ++i) {
        const sh_ms_entry *e = sh_ms_find_salt(&list, rows[i].salt, NULL);
        CHECK(e && (i == 2 ? sh_ms_entry_usable(e) : !e->loaded));
    }
    sh_ms_list_free(&list);
    /* A late open requiring both other packs must wait until their publication. */
    sh_modmanifest_list others = { rows, 2 };
    HANDLE late = CreateThread(NULL, 0, wait_for_rows, &others, 0, NULL);
    CHECK(WaitForSingleObject(waiting_for_index, 5000) == WAIT_OBJECT_0);
    CHECK(WaitForSingleObject(late, 0) == WAIT_TIMEOUT);
    SetEvent(publish_release);
    CHECK(WaitForSingleObject(late, 5000) == WAIT_OBJECT_0);
    sh_ms_boot_wait_for_rows(NULL);
    CHECK(g_boot_rescans == 2 && sh_ms_sync_pending() == 0);
    CHECK(sh_ms_enumerate(&list));
    for (int i = 0; i < 3; ++i) CHECK(sh_ms_entry_usable(sh_ms_find_salt(&list, rows[i].salt, NULL)));
    sh_ms_list_free(&list);
    sh_ms_test_between_folders = NULL;
    CloseHandle(first);
    CloseHandle(late);
    CloseHandle(publish_entered);
    CloseHandle(publish_release);
    CloseHandle(waiting_for_index);
    waiting_for_index = NULL;
    CloseHandle(held);
}

static void test_recycle(const char *tmp)
{
    char root[MAX_PATH], outside[MAX_PATH], precious[MAX_PATH], dir[MAX_PATH], cmd[MAX_PATH * 3], cause[300];
    HANDLE tracked;
    wchar_t moved[MAX_PATH * 2];
    int r, ci = getenv("CI") != NULL;
    printf("-- removal: to the Recycle Bin, links never followed; outright when the shell refuses\n");
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\recycle\\mods", tmp);
    _snprintf_s(outside, sizeof outside, _TRUNCATE, "%s\\recycle\\outside", tmp);
    _snprintf_s(precious, sizeof precious, _TRUNCATE, "%s\\precious.txt", outside);
    CHECK(sh_ms_set_root(root));
    mt_write(outside, "precious.txt", "not the store's");
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\binned", root);
    make_small_mod(dir, "binned");
    _snprintf_s(cmd, sizeof cmd, _TRUNCATE, "cmd /c mklink /J \"%s\\link\" \"%s\" >nul 2>&1", dir, outside);
    (void)system(cmd);
    /* Follow this directory across the rename. Counting the entire Recycle
     * Bin is expensive and can mistake a concurrent deletion for ours. */
    tracked = CreateFileA(dir, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                          NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    CHECK(tracked != INVALID_HANDLE_VALUE);
    g_logged = 0;
    r = HO(cause, sh_ms_delete_mod_folder(dir, HO_P(0)));
    if (r != SH_MS_RECYCLED) fprintf(stderr, "  recycle: %d (%s)\n", r, cause);
    CHECK(ci ? r != 0 : r == SH_MS_RECYCLED);
    CHECK(!mt_exists(dir) && mt_exists(precious));
    if (r == SH_MS_RECYCLED) {
        CHECK(log_has("MODS: store: moved mods\\binned to the Recycle Bin"));
        DWORD n = GetFinalPathNameByHandleW(tracked, moved, _countof(moved), FILE_NAME_NORMALIZED);
        CHECK(n && n < _countof(moved) && wcsstr(_wcslwr(moved), L"\\$recycle.bin\\"));
    }
    if (tracked != INVALID_HANDLE_VALUE) CloseHandle(tracked);
    CHECK(!HO(cause, sh_ms_delete_mod_folder(outside, HO_P(0))) && strstr(cause, "is not a mod folder of the store"));
    CHECK(!sh_ms_remove_folder(outside) && mt_exists(precious));
    CHECK(!sh_ms_remove_folder(root) && mt_exists(root));
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\refused", root);
    make_small_mod(dir, "refused");
    _snprintf_s(cmd, sizeof cmd, _TRUNCATE, "cmd /c mklink /J \"%s\\link\" \"%s\" >nul 2>&1", dir, outside);
    (void)system(cmd);
    sh_ms_recycle_refuse_for_test(1);
    g_logged = 0;
    CHECK(HO(cause, sh_ms_delete_mod_folder(dir, HO_P(0))) == SH_MS_DELETED && strstr(cause, "the shell refused it (test)"));
    CHECK(!mt_exists(dir) && mt_exists(precious));
    CHECK(log_has("MODS: store: deleted mods\\refused outright; the Recycle Bin could not take it (the shell refused it (test))"));
    sh_ms_recycle_refuse_for_test(0);
    CHECK(!HO(cause, sh_ms_delete_mod_folder(dir, HO_P(0))) && strstr(cause, "is no longer in the store"));
}

static void test_work_folder_names(const char *tmp)
{
    char root[MAX_PATH], dir[MAX_PATH];
    sh_ms_list list;
    printf("-- work folders: only a .staging-<pid> or .old-<pid> suffix is skipped\n");
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\worknames\\mods", tmp);
    CHECK(sh_ms_set_root(root));
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\doom.old-school", root);
    make_small_mod(dir, "doom.old-school");
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\my.staging-area", root);
    make_small_mod(dir, "my.staging-area");
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\top.old-4242", root);
    make_small_mod(dir, "top");
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\top.staging-17", root);
    make_small_mod(dir, "top");
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\.hidden", root);
    make_small_mod(dir, "hidden");
    CHECK(sh_ms_enumerate(&list) && list.count == 2);
    CHECK(find_entry(&list, "doom.old-school") && find_entry(&list, "my.staging-area"));
    sh_ms_list_free(&list);
    CHECK(sh_ms_inspect("doom.old-school", 1, &list) && list.count == 1);
    sh_ms_list_free(&list);
    CHECK(sh_ms_inspect("top.old-4242", 0, &list) && !list.count);
    sh_ms_list_free(&list);
    CHECK(sh_ms_inspect("top.staging-17", 1, &list) && !list.count);
    sh_ms_list_free(&list);
    CHECK(sh_ms_inspect(".hidden", 0, &list) && !list.count);
    sh_ms_list_free(&list);
}

static void test_crash_leftovers(const char *tmp)
{
    static const unsigned long DEAD = 4294967280ul;
    char root[MAX_PATH], dir[MAX_PATH];
    sh_ms_list list;
    printf("-- crash leftovers: a folder taken away mid-swap is put back, stale work folders go\n");
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\leftovers\\mods", tmp);
    CHECK(sh_ms_set_root(root));
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\gone.old-%lu", root, DEAD);
    make_small_mod(dir, "gone");
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\gone.staging-%lu", root, DEAD);
    make_small_mod(dir, "gone");
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\maps\\Arena\\nested.old-%lu", root, DEAD);
    make_small_mod(dir, "nested");
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\here", root);
    make_small_mod(dir, "here");
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\here.old-%lu", root, DEAD);
    make_small_mod(dir, "here");
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\live.staging-%lu", root, (unsigned long)GetCurrentProcessId());
    make_small_mod(dir, "live");
    CHECK(sh_ms_enumerate(&list) && list.count == 1);
    sh_ms_list_free(&list);
    g_logged = 0;
    CHECK(sh_ms_recover_work() == 1);
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\gone", root);
    CHECK(mt_has(dir, "mod.json"));
    /* Nothing under mods\\maps\\ is read or written, leftovers included. */
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\maps\\Arena\\nested", root);
    CHECK(!mt_exists(dir));
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\maps\\Arena\\nested.old-%lu", root, DEAD);
    CHECK(mt_has(dir, "mod.json"));
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\here.old-%lu", root, DEAD);
    CHECK(!mt_exists(dir));
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\live.staging-%lu", root, (unsigned long)GetCurrentProcessId());
    CHECK(mt_exists(dir));
    CHECK(log_has("MODS: store: put gone back from gone.old-4294967280: an earlier session ended while it was being replaced"));
    CHECK(log_has("MODS: store: removed here.old-4294967280, a work folder an earlier session left"));
    CHECK(log_has("MODS: store: removed gone.staging-4294967280, a work folder"));
    CHECK(log_count("MODS: store: ") == 3);
    CHECK(sh_ms_enumerate(&list) && list.count == 2);
    sh_ms_list_free(&list);
    g_logged = 0;
    CHECK(sh_ms_recover_work() == 0 && log_count("MODS: store: ") == 0);
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\live.staging-%lu", root, (unsigned long)GetCurrentProcessId());
    mt_remove_tree(dir);
}

/* The scripts' compile check, standing in for script_compile.c. */
static int script_ok(const char *file, int entry, const char *text, size_t len, int *line, char **what,
                     char **todo)
{
    (void)file; (void)entry; (void)text; (void)len; (void)what; (void)todo; if (line) *line = 0;
    return 1;
}

/* A Wwise bank header (version 113) carrying `id`, padded to 32 bytes. */
static void write_bank(const char *folder, const char *rel, unsigned long id)
{
    unsigned char bytes[32];
    char path[MAX_PATH * 2];
    FILE *f;
    memset(bytes, 0, sizeof bytes);
    memcpy(bytes, "BKHD", 4);
    mt_put32(bytes + 4, 24);
    mt_put32(bytes + 8, 0x71);
    mt_put32(bytes + 12, id);
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\%s", folder, rel);
    mt_mkdirs_for(path);
    if (fopen_s(&f, path, "wb") == 0 && f) { fwrite(bytes, 1, sizeof bytes, f); fclose(f); }
}

/* What an author adds to a folder is built under the folder's salt at every scan and stays where it was put;
 * a rename between scans changes nothing, a bank in sounds/ is served as <salt>_<name> and a README is ignored. */
static void test_rehome(const char *tmp)
{
    char root[MAX_PATH], dir[MAX_PATH * 2], renamed[MAX_PATH * 2], salt[SH_SALT_LEN + 1], s2[SH_SALT_LEN + 1];
    char rel[MAX_PATH], want[200], *t;
    sh_ms_sync_stats ss;
    int usable;
    printf("-- scan: new content added to a built folder builds under its salt at every scan\n");
    sh_mb_set_script_check(script_ok);
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\rehome\\mods", tmp);
    CHECK(sh_ms_set_root(root));
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\imp", root);
    make_small_mod(dir, "imp");
    mt_write(dir, "README.txt", "notes about mods/imp/ that stay as written");
    CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.salted == 1 && ss.failed == 0);
    CHECK(entry_of("imp", salt, NULL, &usable) && usable && salt[0]);
    t = slurp(dir, "README.txt", NULL);
    CHECK(t && !strcmp(t, "notes about mods/imp/ that stay as written"));
    free(t);
    /* A second file, a second string and a script. */
    mt_write(dir, "images\\b.bimage", "second image of imp");
    mt_write(dir, "scripts\\door.lua",
             "api = 1\r\nlocal image = \"images/b\"\r\nlocal title = \"#str_imp_title\"\r\n");
    t = slurp(dir, "mod.json", NULL);
    if (t) {
        size_t n = strlen(t) + 128;
        char *edited = (char *)malloc(n);
        if (edited) {
            _snprintf_s(edited, n, _TRUNCATE, "{\r\n  \"strings\": {\"en\": {\"imp_title\": \"Imp\"}},%s", t + 1);
            mt_write(dir, "mod.json", edited);
            free(edited);
        }
        free(t);
    }
    CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.failed == 0 && ss.rebuilt == 1);
    CHECK(mt_has(dir, "images\\b.bimage"));
    t = slurp(dir, "scripts\\door.lua", NULL);   /* the author's script stays as written: it names no salt */
    CHECK(t && strstr(t, "\"images/b\"") && strstr(t, "\"#str_imp_title\""));
    free(t);
    t = slurp(dir, "mod.json", NULL);
    CHECK(t && strstr(t, "\"imp_title\": \"Imp\"") && !strstr(t, "\"build\""));   /* the author's key stays; the build names it <salt>_imp_title */
    free(t);
    CHECK(entry_of("imp", s2, NULL, &usable) && usable && !strcmp(s2, salt));
    /* Renamed: same salt; new content under the new name builds, and a bank in sounds/ carries the id of its
     * served name, <salt>_music. */
    _snprintf_s(renamed, sizeof renamed, _TRUNCATE, "%s\\beast", root);
    CHECK(MoveFileA(dir, renamed));
    mt_write(renamed, "images\\c.bimage", "third image");
    {
        char stem[32];
        _snprintf_s(stem, sizeof stem, _TRUNCATE, "%s_music", salt);
        write_bank(renamed, "sounds\\music.bnk", (unsigned long)sh_mb_fnv1_lower(stem, strlen(stem)));
    }
    CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.failed == 0 && ss.salted == 0);
    if (ss.failed) log_dump("rehome");
    CHECK(mt_has(renamed, "images\\c.bimage") && mt_has(renamed, "images\\b.bimage") && mt_has(renamed, "sounds\\music.bnk"));
    CHECK(entry_of("beast", s2, NULL, &usable) && usable && !strcmp(s2, salt));
    /* A current folder is not moved again: nothing to do, nothing written. */
    CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.rebuilt == 0 && ss.failed == 0);
    /* A new folder named like another mod's salt: the folder's name is never read, so it is an ordinary new
     * mod with a salt of its own. */
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\%s", root, salt);
    make_small_mod(dir, salt);
    CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.failed == 0 && ss.salted == 1);
    {
        char other[SH_SALT_LEN + 1];
        CHECK(entry_of(salt, other, NULL, &usable) && usable && other[0] && strcmp(other, salt));
    }
    sh_mb_set_script_check(NULL);
}

/* Folders named blobs or legacy are ordinary mods. */
static void test_ordinary_names(const char *tmp)
{
    char root[MAX_PATH], dir[MAX_PATH * 2], salt[SH_SALT_LEN + 1];
    sh_ms_sync_stats ss;
    int usable;
    printf("-- names: folders called blobs or legacy are mods like any other\n");
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\ordinary\\mods", tmp);
    CHECK(sh_ms_set_root(root));
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\legacy", root);
    make_small_mod(dir, "legacy");
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\sorted\\blobs", root);
    make_small_mod(dir, "blobs");
    CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.salted == 2 && ss.failed == 0);
    CHECK(entry_of("legacy", salt, NULL, &usable) && usable && salt[0]);
    CHECK(entry_of("sorted\\blobs", salt, NULL, &usable) && usable && salt[0]);
}

/* sh_ms_install_to_root: a map's place copied to the root under its salt;
 * the source keeps its copy; the root's own folder of a salt stays theirs. */
static void test_install_to_root(const char *tmp)
{
    char root[MAX_PATH], dir[MAX_PATH * 2], place[MAX_PATH * 2], salt[SH_SALT_LEN + 1], hash[65], s2[SH_SALT_LEN + 1],
        h2[65], name[HO_TEXT + 1], cause[HO_TEXT];
    sh_ms_sync_stats ss;
    sh_ms_install_stats st;
    int usable;
    printf("-- install to root: a built folder from outside the store becomes the player's own under the same salt\n");
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\toroot\\mods", tmp);
    CHECK(sh_ms_set_root(root));
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\crate", root);
    make_small_mod(dir, "crate");
    CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.failed == 0);
    CHECK(entry_of("crate", salt, hash, &usable) && usable);
    /* The root's own folder is not a source. */
    CHECK(!HO2(name, cause, sh_ms_install_to_root(dir, NULL, HO_P(0), &st, NULL, HO_P(1))) &&
          strstr(cause, "already one of your mods"));
    /* Moved outside the store, it installs at the root from there. */
    _snprintf_s(place, sizeof place, _TRUNCATE, "%s\\toroot\\outside\\crate", tmp);
    mt_mkdirs_for(place);
    CHECK(MoveFileA(dir, place));
    mt_delete(place, SH_MB_BUILD_MANIFEST);
    CHECK(!mt_has(place, SH_MB_BUILD_MANIFEST));
    CHECK(HO2(name, cause, sh_ms_install_to_root(place, NULL, HO_P(0), &st, NULL, HO_P(1))) && !st.present);
    if (cause[0]) printf("   %s\n", cause);
    CHECK(!strcmp(name, "crate") && mt_has(place, "mod.json") && !mt_has(place, SH_MB_BUILD_MANIFEST));
    CHECK(mt_has(dir, SH_MB_BUILD_MANIFEST));
    CHECK(entry_of("crate", s2, h2, &usable) && usable && !strcmp(s2, salt) && !strcmp(h2, hash));
    /* Again: the root folder at this build is the install. */
    CHECK(HO2(name, cause, sh_ms_install_to_root(place, NULL, HO_P(0), &st, NULL, HO_P(1))) && st.present &&
          !strcmp(name, "crate"));
    /* The player's own folder changed: it stays theirs. */
    mt_write(dir, "images\\b.bimage", "the player's own second image");
    CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.failed == 0);
    CHECK(!HO2(name, cause, sh_ms_install_to_root(place, NULL, HO_P(0), &st, NULL, HO_P(1))) &&
          strstr(cause, "your mods already hold") && strstr(cause, "your folder crate") && !strstr(cause, "mods\\"));
    printf("   %s\n", cause);
}

static void test_nested(const char *tmp)
{
    char root[MAX_PATH], dir[MAX_PATH], cause[300], name[HO_TEXT + 1];
    sh_ms_list list;
    sh_ms_install_stats st;
    sh_ms_verify_stats vs;
    const sh_ms_entry *e;
    int r, ci = getenv("CI") != NULL;
    printf("-- nested: organizing folders are looked into, a mod is not; mods\\maps is never entered\n");
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\nested\\mods", tmp);
    CHECK(sh_ms_set_root(root));
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\top", root);
    make_small_mod(dir, "top");
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\demon-mods\\cyber", root);
    make_small_mod(dir, "cyber");
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\demon-mods\\bosses\\spider", root);
    make_small_mod(dir, "spider");
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\top\\inner", root);
    make_small_mod(dir, "inner");
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\maps\\notaplace", root);   /* a mod.json right in the maps folder */
    make_small_mod(dir, "notaplace");
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\empty-group\\deeper", root);
    mt_mkdirs_for(dir);
    CreateDirectoryA(dir, NULL);
    {
        char **mods = NULL;
        size_t count = 0;
        CHECK(sh_ms_find_mods(root, &mods, &count) && count == 3);
        CHECK(sh_ms_folder_is_mod(mods && count ? mods[0] : "") && !sh_ms_folder_is_mod(root));
        sh_ms_find_free(mods, count);
        _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\demon-mods", root);
        CHECK(sh_ms_find_mods(dir, &mods, &count) && count == 2);
        sh_ms_find_free(mods, count);
        _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\empty-group", root);
        CHECK(sh_ms_find_mods(dir, &mods, &count) && count == 0 && mods == NULL);
        _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\nowhere", root);
        CHECK(!sh_ms_find_mods(dir, &mods, &count));
    }
    /* A folder that is no mod and holds no file at any depth is listed once, at its top, so it can be opened or
     * removed: refused with its own sentence, never built, serving nothing. One with a file in it is not. */
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\notes-only\\sub", root);
    mt_write(dir, "readme.txt", "a file, so not empty");
    CHECK(sh_ms_enumerate(&list) && list.count == 4);
    e = find_entry(&list, "empty-group");
    CHECK(e && e->refused && !e->loaded && !sh_ms_entry_usable(e) && !strcmp(e->cause, SH_MS_EMPTY_FOLDER) &&
          !strcmp(e->cause, "This folder is empty.") && e->state == SH_MB_DESC_UNREADABLE && !e->salt[0]);
    CHECK(!find_entry(&list, "empty-group\\deeper") && !find_entry(&list, "notes-only") && !find_entry(&list, "notes-only\\sub") &&
          !find_entry(&list, "demon-mods") && !find_entry(&list, "maps"));
    e = find_entry(&list, "demon-mods\\cyber");
    CHECK(e != NULL && find_entry(&list, "demon-mods\\bosses\\spider") && !find_entry(&list, "top\\inner"));
    CHECK(e && sh_ms_entry_matches(e, "demon-mods\\cyber") && sh_ms_entry_matches(e, "demon-mods/cyber") &&
          sh_ms_entry_matches(e, "cyber") && !sh_ms_entry_matches(e, "top"));
    sh_ms_list_free(&list);
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\demon-mods\\cyber", root);
    cause[0] = 0;
    CHECK(HO2(name, cause, sh_ms_install_from_folder(dir, &RESOLVER, HO_P(0), &st, NULL, HO_P(1))));
    if (cause[0]) fprintf(stderr, "  nested build: %s\n", cause);
    CHECK(st.in_place && !strcmp(name, "demon-mods\\cyber"));
    CHECK(HO(cause, sh_ms_verify("cyber", &vs, HO_P(0))) && vs.entries == 1);
    CHECK(sh_ms_enumerate(&list));
    e = find_entry(&list, "demon-mods\\cyber");
    CHECK(e && e->loaded && sh_salt_valid(e->salt, strlen(e->salt)) && sh_ms_entry_matches(e, e->salt));
    sh_ms_list_free(&list);
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\demon-mods", root);
    CHECK(!HO2(name, cause, sh_ms_install_from_folder(dir, &RESOLVER, HO_P(0), &st, NULL, HO_P(1))) &&
          strstr(cause, "has no mod.json"));
    CHECK(!HO(cause, sh_ms_delete_mod_folder(dir, HO_P(0))) && strstr(cause, "is not a mod folder of the store") && mt_exists(dir));
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\demon-mods\\bosses\\spider", root);
    g_logged = 0;
    r = HO(cause, sh_ms_delete_mod_folder(dir, HO_P(0)));
    CHECK(ci ? r != 0 : r == SH_MS_RECYCLED);
    CHECK(!mt_exists(dir));
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\demon-mods\\bosses", root);
    CHECK(mt_exists(dir));
    if (r == SH_MS_RECYCLED) CHECK(log_has("MODS: store: moved mods\\demon-mods\\bosses\\spider to the Recycle Bin"));
}

static void test_foreign_workshop_salt_rotation(const char *tmp)
{
    char user[MAX_PATH], root[MAX_PATH], ws_disk[MAX_PATH], ext[MAX_PATH], manual[MAX_PATH], owned_dir[MAX_PATH];
    char name[HO_TEXT + 1], cause[300];
    sh_ms_install_stats st;
    sh_ms_sync_stats ss;
    sh_ms_list list;
    const sh_ms_entry *e;

    printf("-- foreign Workshop salt rotation: explicit imports get a new salt, existing local folders keep theirs\n");
    _snprintf_s(user, sizeof user, _TRUNCATE, "%s\\ws_salt_user", tmp);
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\mods", user);
    _snprintf_s(ws_disk, sizeof ws_disk, _TRUNCATE, "%s\\workshop\\diskws01", user);
    CreateDirectoryA(user, NULL);
    CreateDirectoryA(root, NULL);
    mt_mkdirs_for(ws_disk);
    CreateDirectoryA(ws_disk, NULL);
    CHECK(sh_ms_set_root(root));
    CHECK(sh_mb_record_put(root, "subscriptions",
                           "{\"frgnws01\":{\"name\":\"Foreign Mod\",\"state\":\"subscribed\"},"
                           "\"ownws001\":{\"name\":\"My Published Mod\",\"state\":\"subscribed\",\"owned\":1}}"));

    /* 1. Studio Install of a downloaded/hand-shared mod folder carrying a non-owned Workshop salt rotates its salt. */
    _snprintf_s(ext, sizeof ext, _TRUNCATE, "%s\\ws_salt_ext\\foreign_pack", tmp);
    mt_write(ext, "mod.json",
             "{\"name\":\"Foreign Pack\",\"version\":\"1.0.0\",\"snapmap-plus\":{\"format\":2,\"salt\":\"frgnws01\"}}");
    mt_write(ext, "entities\\prop.decl",
             "{\r\n\tinherit = \"ai/demon/imp_coop\";\r\n\tedit = {\r\n\t\tdecl = \"mods/frgnws01/prop\";\r\n\t}\r\n}\r\n");
    CHECK(HO2(name, cause, sh_ms_install_from_folder(ext, &RESOLVER, HO_P(0), &st, NULL, HO_P(1))));
    CHECK(sh_ms_enumerate(&list));
    e = find_entry(&list, name);
    CHECK(e && e->loaded && sh_salt_valid(e->salt, strlen(e->salt)));
    CHECK(e && strcmp(e->salt, "frgnws01") != 0 && strcmp(e->salt, "diskws01") != 0 && strcmp(e->salt, "ownws001") != 0);
    sh_ms_list_free(&list);

    /* 2. Manual Explorer unzip directly into mods\ carrying a non-owned workshop\<salt> folder salt keeps it on sh_ms_sync. */
    _snprintf_s(manual, sizeof manual, _TRUNCATE, "%s\\manual_unzip", root);
    mt_write(manual, "mod.json",
             "{\"name\":\"Manual Unzip\",\"version\":\"1.0.0\",\"snapmap-plus\":{\"format\":2,\"salt\":\"diskws01\"}}");
    mt_write(manual, "entities\\item.decl",
             "{\r\n\tinherit = \"ai/demon/imp_coop\";\r\n\tedit = {\r\n\t\tdecl = \"mods/diskws01/item\";\r\n\t}\r\n}\r\n");
    memset(&ss, 0, sizeof ss);
    CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.failed == 0 && ss.resalted == 0);
    CHECK(sh_ms_enumerate(&list));
    e = find_entry(&list, "manual_unzip");
    CHECK(e && e->loaded && sh_salt_valid(e->salt, strlen(e->salt)));
    CHECK(e && !strcmp(e->salt, "diskws01"));
    sh_ms_list_free(&list);

    /* 3. Author's own Workshop mod ("owned": 1) keeps its salt on scan and rebuild. */
    _snprintf_s(owned_dir, sizeof owned_dir, _TRUNCATE, "%s\\my_published", root);
    mt_write(owned_dir, "mod.json",
             "{\"name\":\"My Published Mod\",\"version\":\"1.0.0\",\"snapmap-plus\":{\"format\":2,\"salt\":\"ownws001\"}}");
    mt_write(owned_dir, "entities\\mine.decl", "{\r\n\tinherit = \"ai/demon/imp_coop\";\r\n}\r\n");
    memset(&ss, 0, sizeof ss);
    CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.failed == 0 && ss.resalted == 0);
    CHECK(sh_ms_enumerate(&list));
    e = find_entry(&list, "my_published");
    CHECK(e && e->loaded && !strcmp(e->salt, "ownws001"));
    sh_ms_list_free(&list);
}

static void test_record_housekeeping(const char *tmp)
{
    static const char *const RETIRED[] = {
        "aliases", "asked", "cache", "claims", "converted", "downloads", "editorOnly",
        "layout", "loose", "migration", "pending", "places", "removed", "renamed", "snapshots"
    };
    static const char *const ACTIVE[][2] = {
        { "workshop", "{\"linked\":true}" },
        { "subscriptions", "{\"ownws001\":{\"name\":\"My Mod\",\"state\":\"subscribed\"}}" },
        { "publishing-key", "{\"offer\":\"done\"}" },
        { "links", "{\"item-1\":\"local-1\"}" },
        { "map-claims", "{\"item-1\":{\"rev\":1}}" },
        { "map-pending", "{}" }
    };
    char root[MAX_PATH], dir[MAX_PATH * 2], salt[SH_SALT_LEN + 1], cause[300], *text = NULL;
    sh_ms_sync_stats ss;
    size_t i;
    int usable = 0;

    printf("-- record housekeeping: retired sections and deleted folders leave mods\\snapmap-plus.json automatically\n");
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\rechouse\\mods", tmp);
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\keeper", root);
    CreateDirectoryA(root, NULL);
    CHECK(sh_ms_set_root(root));
    make_small_mod(dir, "keeper");
    CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.failed == 0 && ss.salted == 1);
    CHECK(entry_of("keeper", salt, NULL, &usable) && usable && salt[0]);
    CHECK(sh_ms_sync_pending() == 0);

    /* 1. Even when all live folders are already built (pending == 0), boot sync strips retired sections and stale salts. */
    for (i = 0; i < sizeof RETIRED / sizeof RETIRED[0]; i++)
        CHECK(sh_mb_record_put(root, RETIRED[i], "{\"legacy\":1}"));
    for (i = 0; i < sizeof ACTIVE / sizeof ACTIVE[0]; i++)
        CHECK(sh_mb_record_put(root, ACTIVE[i][0], ACTIVE[i][1]));
    {
        char seeded_salts[160];
        _snprintf_s(seeded_salts, sizeof seeded_salts, _TRUNCATE, "{\"%s\":\"keeper\",\"ghostslt\":\"deleted-mod\"}", salt);
        CHECK(sh_mb_record_put(root, "salts", seeded_salts));
    }
    CHECK(sh_ms_boot_sync(&RESOLVER, NULL, 0) == 0);
    for (i = 0; i < sizeof RETIRED / sizeof RETIRED[0]; i++)
        CHECK(sh_mb_record_get(root, RETIRED[i], NULL) == 0);
    for (i = 0; i < sizeof ACTIVE / sizeof ACTIVE[0]; i++) {
        CHECK(sh_mb_record_get(root, ACTIVE[i][0], &text) == 1 && text && !strcmp(text, ACTIVE[i][1]));
        free(text);
        text = NULL;
    }
    CHECK(sh_mb_record_get(root, "salts", &text) == 1 && text && strstr(text, salt) && !strstr(text, "ghostslt"));
    free(text);
    text = NULL;

    /* 2. sh_ms_sync also prunes retired sections, and deleting the last mod clears "salts" completely. */
    CHECK(sh_mb_record_put(root, "snapshots", "{\"old\":\"old@0123456789abcdef\"}"));
    CHECK(sh_mb_record_put(root, "cache", "{\"aa\":\"bb\"}"));
    CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.failed == 0);
    CHECK(sh_mb_record_get(root, "snapshots", NULL) == 0 && sh_mb_record_get(root, "cache", NULL) == 0);

    CHECK(HO(cause, sh_ms_delete_mod_folder(dir, HO_P(0))) != 0);
    CHECK(sh_mb_record_get(root, "salts", NULL) == 0);

    make_small_mod(dir, "keeper2");
    CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.failed == 0 && sh_mb_record_get(root, "salts", NULL) == 1);
    mt_remove_tree(dir);
    CHECK(sh_ms_sync(&RESOLVER, &ss) && ss.failed == 0 && ss.folders == 0);
    CHECK(sh_mb_record_get(root, "salts", NULL) == 0);
}

int main(int argc, char **argv)
{
    char tmp[MAX_PATH], fixture[MAX_PATH], got[MAX_PATH];
    wchar_t exe[MAX_PATH];
    if (argc >= 3 && !strcmp(argv[1], "--profile-probe")) {
        const char *root = sh_ms_root(), *base = sh_mb_user_root();
        if (!strcmp(argv[2], "invalid")) return root || base;
        if (!root || !base || root != sh_ms_root()) return 1;
        if (!strcmp(argv[2], "bench") && strcmp(base, "C:\\private bench")) return 1;
        if (!strcmp(argv[2], "normal") && !strstr(base, "\\snapmap-plus")) return 1;
        return _snprintf_s(got, sizeof got, _TRUNCATE, "%s\\mods", base) < 0 || strcmp(got, root);
    }
    if (!GetModuleFileNameW(NULL, exe, MAX_PATH)) return 2;
    CHECK(_wspawnl(_P_WAIT, exe, L"modlibrary_test", L"--profile-probe", L"normal", NULL) == 0);
    CHECK(_wspawnl(_P_WAIT, exe, L"modlibrary_test", L"--profile-probe", L"normal", L"-snapmap-plus-bench-extra", NULL) == 0);
    CHECK(_wspawnl(_P_WAIT, exe, L"modlibrary_test", L"--profile-probe", L"bench", L"-snapmap-plus-bench", L"\"C:\\private bench\"", NULL) == 0);
    CHECK(_wspawnl(_P_WAIT, exe, L"modlibrary_test", L"--profile-probe", L"invalid", L"-snapmap-plus-bench", NULL) == 0);
    CHECK(_wspawnl(_P_WAIT, exe, L"modlibrary_test", L"--profile-probe", L"invalid", L"-snapmap-plus-bench", L"relative", NULL) == 0);
    if (!GetFullPathNameA(argc > 1 ? argv[1] : "fixtures\\mods\\alex.r2-imp", sizeof fixture, fixture, NULL)) return 2;
    if (!mt_temp_dir("modlibrary", tmp, sizeof tmp)) { fprintf(stderr, "no temp dir\n"); return 2; }
    CHECK(sh_ms_set_root(NULL) && sh_ms_root() && strcpy_s(got, sizeof got, sh_ms_root()) == 0 && strstr(got, "\\snapmap-plus\\mods"));
    test_install(fixture, tmp);
    test_fresh_folder_salted(tmp);
    test_fresh_folder_strings(tmp);
    test_fresh_folder_refusals(tmp);
    test_copy_gets_new_salt(tmp);
    test_install_spoken(tmp);
    test_converter_salt(tmp);
    test_earlier_shapes(tmp);
    test_retired_places(fixture, tmp);
    test_add_copy(tmp);
    test_new_mod(tmp);
    test_lock(tmp);
    test_build_cause_during_store_write(tmp);
    test_named_locks(tmp);
    test_recycle(tmp);
    test_work_folder_names(tmp);
    test_crash_leftovers(tmp);
    test_nested(tmp);
    test_ordinary_names(tmp);
    test_rehome(tmp);
    test_install_to_root(tmp);
    test_boot_sync(fixture, tmp);
    test_map_open_waits_for_publication();
    test_boot_release(tmp);
    test_boot_priority(tmp);
    test_foreign_workshop_salt_rotation(tmp);
    test_record_housekeeping(tmp);
    sh_ms_set_root(NULL);
    mt_remove_tree(tmp);
    if (failures) { fprintf(stderr, "modlibrary_test: %d failure(s)\n", failures); return 1; }
    printf("modlibrary_test: install, salt, copies, earlier shapes, mods\\maps retired, add to my mods, new mod, lock, removal, leftovers, nested "
           "and the boot scan pass\n");
    return 0;
}
