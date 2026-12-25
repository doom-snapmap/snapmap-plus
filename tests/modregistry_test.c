/* modregistry_test.c -- derived edits applied per map (modregistry.c) and their serving (modserve.c, ms_scope_compute):
 * the conductor's rows and bit rewrite, the spider's FSM states, merged bodies and bundles, clashes, a weapon's field,
 * map add and remove, rescan marks, gates and a whole copy at a generated name, from a synthetic declared set. */
#define WIN32_LEAN_AND_MEAN
#include "heap_out.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "modauthor.h"
#include "modregistry.h"
#include "modserve.h"
#include "modmanifest.h"
#include "modbundle.h"
#include "decl_tree.h"

static int g_failed, g_checks;
#define CHECK(expr) do {                                                         \
    g_checks++;                                                                  \
    if (!(expr)) {                                                               \
        fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
        g_failed++;                                                              \
    }                                                                            \
} while (0)

static char g_log[262144];
static size_t g_log_len;
void backend_log(const char *message)
{
    size_t n = message ? strlen(message) : 0;
    if (g_log_len + n + 2 < sizeof g_log) {
        memcpy(g_log + g_log_len, message, n);
        g_log_len += n;
        g_log[g_log_len++] = '\n';
        g_log[g_log_len] = 0;
    }
}
static int log_has(const char *needle) { return strstr(g_log, needle) != NULL; }

/* The engine half the manifest calls (modserve_engine.c). */
int modserve_activate_bundles(const char *const *bundle_hashes, int n) { (void)bundle_hashes; (void)n; return 0; }

/* ------------------------------------------------------------------ the game's texts */

#define REQ_CONDUCTOR "generated/decls/entitydef/ai/conductor/coop/snapmap_default.decl"
#define REQ_BODY      "generated/decls/md6def/player/mp/tp_body_mp.md6.decl"
#define REQ_PLAYER    "generated/decls/entitydef/player/coop.decl"
#define REQ_SPIDER    "generated/decls/aifsmmanager/states/spidermastermind.decl"
#define REQ_PISTOL    "generated/decls/weapon/weapon/zion/player/sp/pistol.decl"
#define REQ_WPN_INSP  SH_MR_WEAPON_INSPECTOR
#define REQ_WPN_SPAWN SH_MR_WEAPON_SPAWNER_INSPECTOR

static const char STOCK_CONDUCTOR[] =
    "{\r\n\tinherit = \"ai/base/conductor\";\r\n\tedit = {\r\n\t\taiTypeList = {\r\n\t\t\tnum = 2;\r\n"
    "\t\t\titem[0] = {\r\n\t\t\t\taiType = \"SPAWN_AI_TYPE_IMP\";\r\n\t\t\t\tentityDef = \"ai/demon/imp_coop\";\r\n\t\t\t}\r\n"
    "\t\t\titem[1] = {\r\n\t\t\t\taiType = \"SPAWN_AI_TYPE_ARCHVILE\";\r\n\t\t\t\tentityDef = \"ai/demon/archvile_coop\";\r\n\t\t\t}\r\n"
    "\t\t}\r\n\t\tglobalAIMods = {\r\n\t\t\tnum = 1;\r\n\t\t\titem[0] = {\r\n\t\t\t\taiType = \"SPAWN_AI_TYPE_IMP\";\r\n\t\t\t}\r\n"
    "\t\t}\r\n\t}\r\n}";
static const char STOCK_BODY[] =
    "{\n\tinit {\n\t\tmesh \"md6/player/body.md6mesh\"\n\t}\n\tevents {\n\t\tanim \"md6/a.md6anim\" {\n"
    "\t\t\tevent \"ae_x\" {\n\t\t\t\tframe 1\n\t\t\t}\n\t\t}\n\t}\n\taliases {\n\t}\n}\n";
static const char STOCK_PLAYER[] =
    "{\r\n\tinherit = \"player/mp\";\r\n\teditorVars {\r\n\t\tplaceable = false;\r\n\t}\r\n\tedit = {\r\n"
    "\t\tsyncMelee = {\r\n\t\t\tsyncGroups = {\r\n\t\t\t\tnum = 3;\r\n\t\t\t}\r\n\t\t}\r\n\t}\r\n}";
static const char STOCK_SPIDER[] =
    "{\n\tedit = {\n\t\tobject = {\n\t\t\tdebugFlags = 6;\n\t\t}\n\t\tsubGraphs = {\n\t\t\tsubGraph = {\n"
    "\t\t\t\tobject = {\n\t\t\t\t\tname = \"spiderMastermind\";\n\t\t\t\t}\n\t\t\t}\n\t\t}\n\t}\n}\n";
static const char STOCK_PISTOL[] = "{\n\tedit = {\n\t\tdamage = 10;\n\t}\n}\n";
static const char STOCK_WPN_INSP[] =
    "{\n\tedit = {\n"
    "\t\tdescriptionList = {\n\t\t\tnum = 1;\n\t\t\titem[0] = \"#str_pistol_desc\";\n\t\t}\n"
    "\t\tvalidInventoryItems = {\n\t\t\tnum = 1;\n\t\t\titem[0] = \"weapon/player/coop/loadout/pistol_mp_base\";\n\t\t}\n"
    "\t\tdisplayNames = {\n\t\t\tnum = 1;\n\t\t\titem[0] = \"#str_pistol\";\n\t\t}\n"
    "\t}\n}\n";
static const char STOCK_WPN_SPAWN[] =
    "{\n\tedit = {\n"
    "\t\tvalidSpawnables = {\n\t\t\tnum = 1;\n"
    "\t\t\titem[0] = {\n\t\t\t\tdisplayName = \"#str_pistol\";\n"
    "\t\t\t\tentityStatic = \"coop/pickup/pistol_mp_base_one_use\";\n"
    "\t\t\t\tentityPinata = \"coop/pickup/pistol_mp_base_drop\";\n\t\t\t}\n"
    "\t\t}\n\t}\n}\n";
static const char STOCK_AMMO_SMALL[] =
    "{\n\tinherit = \"mp/ammopickup_med\";\n\tedit = {\n\t\tammoItems = {\n\t\t\tnum = 1;\n"
    "\t\t\titem[0] = {\n\t\t\t\tammoType = \"ammo/player/coop/loadout/combat_shotgun_mp_base\";\n\t\t\t\tcount = 5;\n\t\t\t}\n"
    "\t\t}\n\t}\n}\n";
static const char STOCK_AMMO_MED[] =
    "{\n\tinherit = \"mp/ammopickup_med\";\n\tedit = {\n\t\tammoItems = {\n\t\t\tnum = 1;\n"
    "\t\t\titem[0] = {\n\t\t\t\tammoType = \"ammo/player/coop/loadout/combat_shotgun_mp_base\";\n\t\t\t\tcount = 20;\n\t\t\t}\n"
    "\t\t}\n\t}\n}\n";
static const char STOCK_AMMO_SINGLE[] =
    "{\n\tinherit = \"mp/ammopickup_med\";\n\tedit = {\n\t\tammoItems = {\n"
    "\t\t\titem[0] = {\n\t\t\t\tammoType = \"ammo/player/coop/loadout/bfg_mp_base\";\n\t\t\t\tcount = 1;\n\t\t\t}\n"
    "\t\t}\n\t}\n}\n";
static const char STOCK_AMMO_SHELL[] =
    "{\n\tinherit = \"coop/ammopickup_single\";\n\tedit = {\n\t\tammoItems = {\n\t\t\tnum = 1;\n"
    "\t\t\titem[0] = {\n\t\t\t\tammoType = \"ammo/player/coop/loadout/combat_shotgun_mp_base\";\n\t\t\t}\n"
    "\t\t}\n\t}\n}\n";
static const char STOCK_AMMO_SHELL_10[] =
    "{\n\tinherit = \"coop/ammopickup_single\";\n\tedit = {\n\t\tammoItems = {\n\t\t\tnum = 1;\n"
    "\t\t\titem[0] = {\n\t\t\t\tammoType = \"ammo/player/coop/loadout/combat_shotgun_mp_base\";\n\t\t\t\tcount = 10;\n\t\t\t}\n"
    "\t\t}\n\t}\n}\n";
static const char STOCK_AMMO_BULLET[] =
    "{\n\tinherit = \"coop/ammopickup_single\";\n\tedit = {\n\t\tammoItems = {\n\t\t\tnum = 1;\n"
    "\t\t\titem[0] = {\n\t\t\t\tammoType = \"ammo/player/coop/loadout/chaingun_mp_base\";\n\t\t\t}\n"
    "\t\t}\n\t}\n}\n";
static const char STOCK_AMMO_BULLET_20[] =
    "{\n\tinherit = \"coop/ammopickup_single\";\n\tedit = {\n\t\tammoItems = {\n\t\t\tnum = 1;\n"
    "\t\t\titem[0] = {\n\t\t\t\tammoType = \"ammo/player/coop/loadout/chaingun_mp_base\";\n\t\t\t\tcount = 20;\n\t\t\t}\n"
    "\t\t}\n\t}\n}\n";
static const char STOCK_AMMO_CELL[] =
    "{\n\tinherit = \"coop/ammopickup_single\";\n\tedit = {\n\t\tammoItems = {\n\t\t\tnum = 1;\n"
    "\t\t\titem[0] = {\n\t\t\t\tammoType = \"ammo/player/coop/loadout/plasma_rifle_mp_base\";\n\t\t\t}\n"
    "\t\t}\n\t}\n}\n";
static const char STOCK_AMMO_CELL_30[] =
    "{\n\tinherit = \"coop/ammopickup_single\";\n\tedit = {\n\t\tammoItems = {\n\t\t\tnum = 1;\n"
    "\t\t\titem[0] = {\n\t\t\t\tammoType = \"ammo/player/coop/loadout/plasma_rifle_mp_base\";\n\t\t\t\tcount = 30;\n\t\t\t}\n"
    "\t\t}\n\t}\n}\n";
static const char STOCK_AMMO_ROCKET[] =
    "{\n\tinherit = \"coop/ammopickup_single\";\n\tedit = {\n\t\tammoItems = {\n\t\t\tnum = 1;\n"
    "\t\t\titem[0] = {\n\t\t\t\tammoType = \"ammo/player/coop/loadout/rocket_launcher_mp_base\";\n\t\t\t}\n"
    "\t\t}\n\t}\n}\n";
static const char STOCK_AMMO_FUEL[] =
    "{\n\tinherit = \"coop/ammopickup_single\";\n\tedit = {\n\t\tammoItems = {\n\t\t\tnum = 1;\n"
    "\t\t\titem[0] = {\n\t\t\t\tammoType = \"ammo/player/coop/loadout/chainsaw_mp_base\";\n\t\t\t}\n"
    "\t\t}\n\t}\n}\n";
static const char STOCK_AMMO_BFG[] =
    "{\n\tinherit = \"coop/ammopickup_single\";\n\tedit = {\n\t\tammoItems = {\n\t\t\tnum = 1;\n\t\t}\n\t}\n}\n";

typedef struct stock_entry { const char *request, *text; } stock_entry;
static const stock_entry g_stock[] = {
    { REQ_CONDUCTOR, STOCK_CONDUCTOR }, { REQ_BODY, STOCK_BODY }, { REQ_PLAYER, STOCK_PLAYER },
    { REQ_SPIDER, STOCK_SPIDER }, { REQ_PISTOL, STOCK_PISTOL },
    { REQ_WPN_INSP, STOCK_WPN_INSP }, { REQ_WPN_SPAWN, STOCK_WPN_SPAWN },
    { "generated/decls/propuniversalammo/coop/ammopickup_small.decl",     STOCK_AMMO_SMALL },
    { "generated/decls/propuniversalammo/coop/ammopickup_med.decl",       STOCK_AMMO_MED },
    { "generated/decls/propuniversalammo/coop/ammopickup_single.decl",    STOCK_AMMO_SINGLE },
    { "generated/decls/propuniversalammo/coop/ammopickup_shell.decl",     STOCK_AMMO_SHELL },
    { "generated/decls/propuniversalammo/coop/ammopickup_shell_10.decl",  STOCK_AMMO_SHELL_10 },
    { "generated/decls/propuniversalammo/coop/ammopickup_bullet.decl",    STOCK_AMMO_BULLET },
    { "generated/decls/propuniversalammo/coop/ammopickup_bullet_20.decl", STOCK_AMMO_BULLET_20 },
    { "generated/decls/propuniversalammo/coop/ammopickup_cell.decl",      STOCK_AMMO_CELL },
    { "generated/decls/propuniversalammo/coop/ammopickup_cell_30.decl",   STOCK_AMMO_CELL_30 },
    { "generated/decls/propuniversalammo/coop/ammopickup_rocket.decl",    STOCK_AMMO_ROCKET },
    { "generated/decls/propuniversalammo/coop/ammopickup_fuel.decl",      STOCK_AMMO_FUEL },
    { "generated/decls/propuniversalammo/coop/ammopickup_bfg.decl",       STOCK_AMMO_BFG },
};

static const char *stock_text(const char *source)
{
    size_t i;
    for (i = 0; i < sizeof g_stock / sizeof g_stock[0]; ++i) if (!_stricmp(source, g_stock[i].request)) return g_stock[i].text;
    return NULL;
}
static int st_identify(void *c, const char *source, char sha[SH_MB_HASH_HEX + 1], unsigned long long *size)
{
    const char *t = stock_text(source);
    (void)c;
    if (!t) return SH_MB_STOCK_ABSENT;
    sh_mb_sha256_hex((const unsigned char *)t, strlen(t), sha);
    *size = strlen(t);
    return SH_MB_STOCK_OK;
}
static int st_read(void *c, const char *source, const char *sha, unsigned char **bytes, size_t *len)
{
    const char *t = stock_text(source);
    char h[SH_MB_HASH_HEX + 1];
    (void)c;
    if (!t) return SH_MB_STOCK_ABSENT;
    sh_mb_sha256_hex((const unsigned char *)t, strlen(t), h);
    if (sha && strcmp(sha, h)) return SH_MB_STOCK_MISMATCH;
    *len = strlen(t);
    *bytes = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, *len + 1);
    memcpy(*bytes, t, *len);
    return SH_MB_STOCK_OK;
}
static int st_verify(void *c, const char *source, const char *sha, unsigned long long *size)
{
    char h[SH_MB_HASH_HEX + 1];
    unsigned long long n;
    if (st_identify(c, source, h, &n) != SH_MB_STOCK_OK) return SH_MB_STOCK_ABSENT;
    if (strcmp(h, sha)) return SH_MB_STOCK_MISMATCH;
    *size = n;
    return SH_MB_STOCK_OK;
}

/* ------------------------------------------------------------------ text primitives */

static int count_of(const char *hay, const char *needle)
{
    int n = 0;
    while ((hay = strstr(hay, needle)) != NULL) { n++; hay++; }
    return n;
}

static void row_cb(void *c, const char *ai, const char *def)
{
    char *out = (char *)c;
    strcat_s(out, 1024, ai);
    strcat_s(out, 1024, "=");
    strcat_s(out, 1024, def);
    strcat_s(out, 1024, ";");
}

static void test_text(void)
{
    size_t len = 0;
    char *t, rows[1024] = "";
    unsigned from[2] = { 2097152u, 4194304u }, to[2] = { 524288u, 4194304u };
    printf("-- the conductor rows, the spawn-type bit rewrite, the slots\n");
    CHECK(sh_modregistry_conductor_rows(STOCK_CONDUCTOR, strlen(STOCK_CONDUCTOR), row_cb, rows) == 2 &&
          !strcmp(rows, "SPAWN_AI_TYPE_IMP=ai/demon/imp_coop;SPAWN_AI_TYPE_ARCHVILE=ai/demon/archvile_coop;"));
    CHECK(sh_modregistry_conductor_rows("{ edit = { } }", 14, NULL, NULL) == -1);
    /* Bits: memberType and aiType values only, every number in a flag list. */
    {
        static const char RW[] = "{ edit = { memberList = { item[0] = { memberType = \"2097152 SPAWN_AI_TYPE_IMP 4194304\"; "
                                 "numToSpawn = 2097152; } } aiType = \"2097152\"; other = \"2097152\"; } }";
        t = sh_modregistry_rewrite_bits(RW, sizeof RW - 1, from, to, 2, &len);
    }
    CHECK(t && strstr(t, "memberType = \"524288 SPAWN_AI_TYPE_IMP 4194304\"") && strstr(t, "aiType = \"524288\"") &&
          strstr(t, "numToSpawn = 2097152;") && strstr(t, "other = \"2097152\""));
    free(t);
    CHECK(sh_modregistry_rewrite_bits("{ aiType = \"8\"; }", 17, from, to, 2, &len) == NULL);
    CHECK(sh_modregistry_stock_bit(262144u) && sh_modregistry_stock_bit(1u << 30) && !sh_modregistry_stock_bit(524288u) &&
          !sh_modregistry_stock_bit(3u));
    /* Slots: "<game file>/<path>". */
    /* the other things a map chooses between mods in: a DOOM file, a cvar, a hook */
    CHECK(sh_modregistry_slot_valid("binary/x.bin") && sh_modregistry_slot_valid("cvar/com_showFPS") &&
          sh_modregistry_slot_valid("hook/camera") && !sh_modregistry_slot_valid("other/x") && !sh_modregistry_slot_valid("cvar/"));
    CHECK(sh_modregistry_slot_valid("entitydef/player/coop/edit/handsModelMPUseDoomHands") &&
          sh_modregistry_slot_valid("aifsmmanager/states/spidermastermind/edit/subGraphs/spiderMastermind") &&
          !sh_modregistry_slot_valid("player.hands") && !sh_modregistry_slot_valid("a/b") &&
          !sh_modregistry_slot_valid("entitydef/player/coop/edit//x") && !sh_modregistry_slot_valid("entitydef/player/coop/a b") &&
          !sh_modregistry_slot_valid("entitydef/player/coop/\"x\""));
}

/* The body's clip count is structural: an alias row's anim
 * reference is not a clip, on one line or written across several. */
static void test_body_clip_count(void)
{
    static const char BODY[] =
        "{\n\tinit {\n\t\tinherit \"player/tp_body.md6\"\n\t}\n\tevents {\n"
        "\t\tanim \"md6/a.md6anim\" {\n\t\t\tevent \"ae_x\" {\n\t\t\t\tframe 1\n\t\t\t}\n\t\t}\n"
        "\t\tanim \"md6/b \\\"q\\\".md6anim\"\n\t\t{\n\t\t}\n"
        "\t\t// anim \"md6/commented.md6anim\" {\n"
        "\t}\n\taliases {\n"
        "\t\talias { name \"mods/k0000000/one\" anim \"md6/mods/k0000000/one.md6anim\" }\n"
        "\t\talias {\n\t\t\tname \"mods/k0000000/two\"\n\t\t\tanim \"md6/mods/k0000000/two.md6anim\"\n\t\t}\n"
        "\t}\n\tprops {\n\t\tprop \"x.md6\" {\n\t\t\tanim \"md6/not_a_clip.md6anim\" {\n\t\t\t}\n\t\t}\n\t}\n}\n";
    printf("-- the body's clips counted by structure, not by an alias row's anim word\n");
    CHECK(sh_modregistry_body_clips(BODY, strlen(BODY)) == 2);
    CHECK(sh_modregistry_body_clips("", 0) == 0 && sh_modregistry_body_clips("{ events {", 10) == 0);
}

/* ------------------------------------------------------------------ a synthetic declared set */

static char g_top[MAX_PATH];

static void mkdirs(const char *path)
{
    char tmp[MAX_PATH], *p;
    strcpy_s(tmp, sizeof tmp, path);
    for (p = tmp + 3; *p; ++p)
        if (*p == '\\') { *p = 0; CreateDirectoryA(tmp, NULL); *p = '\\'; }
    CreateDirectoryA(tmp, NULL);
}

static void write_file(const char *path, const char *body)
{
    char dir[MAX_PATH], *slash;
    FILE *f;
    strcpy_s(dir, sizeof dir, path);
    slash = strrchr(dir, '\\');
    if (slash) { *slash = 0; mkdirs(dir); }
    if (fopen_s(&f, path, "wb") || !f) { g_failed++; return; }
    fwrite(body, 1, strlen(body), f);
    fclose(f);
}

typedef struct fx { const char *request, *ptype, *pname, *body; } fx;

static void put_json_string(char *out, size_t cap, size_t *at, const char *s)
{
    *at += _snprintf_s(out + *at, cap - *at, _TRUNCATE, "%s", s);
}

/* <root>\<folder>\mod.json with an author block, a product block and the files. A file at a game name the fake reader
 * holds is an edited copy whose edits are derived here as the builder derives them (sh_dt_diff) and listed in shadows;
 * `whole` 1 records no edits, so the copy is a shadow served whole. The block is format 2, keyed by the salt `id`. */
static void make_mod(const char *root, const char *folder, const char *id, char digit, const char *author,
                     const fx *files, int n, int whole)
{
    static char json[262144], edits[131072], shadows[4096];
    char dir[MAX_PATH], path[MAX_PATH], h[65], *p;
    size_t at = 0, ea = 0, sa = 0;
    int i;
    memset(h, digit, 64);
    h[64] = 0;
    edits[0] = shadows[0] = 0;
    for (i = 0; i < n; ++i) {
        const char *stock = stock_text(files[i].request);
        if (!stock) continue;
        sa += _snprintf_s(shadows + sa, sizeof shadows - sa, _TRUNCATE, "%s\"%s\"", sa ? ", " : "", files[i].request);
        if (!whole) {
            char cause[300], *one = sh_dt_diff(files[i].request, stock, strlen(stock), files[i].body, strlen(files[i].body),
                                              NULL, cause, sizeof cause);
            CHECK(one != NULL);
            if (!one) { fprintf(stderr, "  %s: %s\n", files[i].request, cause); continue; }
            ea += _snprintf_s(edits + ea, sizeof edits - ea, _TRUNCATE, "%s%s", ea ? "," : "[", one);
            free(one);
        }
    }
    if (ea) put_json_string(edits, sizeof edits, &ea, "]");
    _snprintf_s(dir, sizeof dir, _TRUNCATE, "%s\\%s", root, folder);
    mkdirs(dir);
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\mod.json", dir);
    _snprintf_s(json, sizeof json, _TRUNCATE, "{\"name\":\"%s\",%s \"snapmap-plus\":{\"format\":2,\"salt\":\"%s\"}}",
                id, author ? author : "", id);
    write_file(path, json);
    at += _snprintf_s(json, sizeof json, _TRUNCATE,
                      "{\"format\": 2, \"salt\": \"%s\", \"rules\": 8, \"build\": \"%s\", \"built\": %d%s%s,\n"
                      "    \"shadows\": [%s],\n    \"files\": [\n",
                      id, h, 100 + digit, ea ? ", \"edits\": " : "", ea ? edits : "", shadows);
    for (i = 0; i < n; ++i) {
        char sha[65], *ap = sh_ma_path(id, files[i].request);   /* the mod folder holds each file at its author path */
        sh_mb_sha256_hex((const unsigned char *)files[i].body, strlen(files[i].body), sha);
        at += _snprintf_s(json + at, sizeof json - at, _TRUNCATE,
                          "      {\"path\": \"%s\", \"sha256\": \"%s\", \"size\": %zu, "
                          "\"provides\": {\"type\": \"%s\", \"name\": \"%s\"}, \"needs\": []}%s\n",
                          ap, sha, strlen(files[i].body), files[i].ptype, files[i].pname, i + 1 < n ? "," : "");
        _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\%s", dir, ap);
        free(ap);
        for (p = path; *p; ++p) if (*p == '/') *p = '\\';
        write_file(path, files[i].body);
    }
    at += _snprintf_s(json + at, sizeof json - at, _TRUNCATE, "]}\n");
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\" SH_MB_BUILD_MANIFEST, dir);
    write_file(path, json);
}

static int open_text(const char *name, char *out, size_t cap)
{
    unsigned char *bytes = NULL;
    size_t len = 0;
    int r = sh_modserve_open(name, &bytes, &len);
    out[0] = 0;
    if (r > 0) {
        size_t n = len < cap - 1 ? len : cap - 1;
        memcpy(out, bytes, n);
        out[n] = 0;
        HeapFree(GetProcessHeap(), 0, bytes);
    }
    return r;
}

static void report_line(void *c, const char *line)
{
    strcat_s((char *)c, 32768, line);
    strcat_s((char *)c, 32768, "\n");
}

static const char *hash_of(char digit, char *out)
{
    memset(out, digit, 64);
    out[64] = 0;
    return out;
}

/* Edited copies the packs carry at the game's names. */
#define BOSS_CONDUCTOR(n, items) \
    "{\r\n\tinherit = \"ai/base/conductor\";\r\n\tedit = {\r\n\t\taiTypeList = {\r\n\t\t\tnum = " n ";\r\n" \
    "\t\t\titem[0] = {\r\n\t\t\t\taiType = \"SPAWN_AI_TYPE_IMP\";\r\n\t\t\t\tentityDef = \"ai/demon/imp_coop\";\r\n\t\t\t}\r\n" \
    "\t\t\titem[1] = {\r\n\t\t\t\taiType = \"SPAWN_AI_TYPE_ARCHVILE\";\r\n\t\t\t\tentityDef = \"ai/demon/archvile_coop\";\r\n\t\t\t}\r\n" \
    items "\t\t}\r\n\t\tglobalAIMods = {\r\n\t\t\tnum = 1;\r\n\t\t\titem[0] = {\r\n\t\t\t\taiType = \"SPAWN_AI_TYPE_IMP\";\r\n\t\t\t}\r\n" \
    "\t\t}\r\n\t}\r\n}"
#define CITEM(n, bit, def) "\t\t\titem[" #n "] = {\r\n\t\t\t\taiType = \"" bit "\";\r\n\t\t\t\tentityDef = \"" def "\";\r\n\t\t\t}\r\n"
#define BODY_WITH(clips, aliases) \
    "{\n\tinit {\n\t\tmesh \"md6/player/body.md6mesh\"\n\t}\n\tevents {\n\t\tanim \"md6/a.md6anim\" {\n" \
    "\t\t\tevent \"ae_x\" {\n\t\t\t\tframe 1\n\t\t\t}\n\t\t}\n" clips "\t}\n\taliases {\n" aliases "\t}\n}\n"
#define PLAYER_WITH(fields) \
    "{\r\n\tinherit = \"player/mp\";\r\n\tedit = {\r\n" fields \
    "\t\tsyncMelee = {\r\n\t\t\tsyncGroups = {\r\n\t\t\t\tnum = 3;\r\n\t\t\t}\r\n\t\t}\r\n\t}\r\n}"
#define SPIDER_ROOT_AND_RENAMED \
    "{\n\tedit = {\n\t\tobject = {\n\t\t\tdebugFlags = 6;\n\t\t}\n\t\tsubGraphs = {\n\t\t\tsubGraph = {\n" \
    "\t\t\t\tobject = {\n\t\t\t\t\tname = \"spiderMastermind\";\n\t\t\t\t\tfsmType = \"idAIFSM\";\n\t\t\t\t}\n\t\t\t}\n" \
    "\t\t\tsubGraph = {\n\t\t\t\tobject = {\n\t\t\t\t\tname = \"spiderMastermind_attacks\";\n\t\t\t\t}\n\t\t\t}\n\t\t}\n\t}\n}\n"

#define ENC(key, name, bit) { "generated/decls/snapaiencounter/mods/" key "/" name ".decl", "snapAiEncounter", "mods/" key "/" name, \
    "{\n\tedit = {\n\t\tmemberList = {\n\t\t\tnum = 1;\n\t\t\titem[0] = {\n\t\t\t\tmemberType = \"" bit "\";\n\t\t\t}\n\t\t}\n\t}\n}" }

static void build_set(const char *root, int reverse)
{
    static const fx guard[] = {
        { REQ_CONDUCTOR, "entityDef", "ai/conductor/coop/snapmap_default",
          BOSS_CONDUCTOR("4", CITEM(2, "2097152", "ai/demon/talismanguard/staff") CITEM(3, "4194304", "ai/demon/talismanguard/hammer")) },
        ENC("localhel", "single_hell_guard_staff", "2097152"),
        ENC("localhel", "single_hell_guard_hammer", "4194304"),
        { "generated/decls/snapaiscore/mods/localhel/hell_guard_staff.decl", "snapAiScore", "mods/localhel/hell_guard_staff",
          "{\n\tedit = {\n\t\taiType = \"2097152\";\n\t\tbaseScore = 1200;\n\t}\n}" },
    };
    static const fx spider[] = {
        { REQ_CONDUCTOR, "entityDef", "ai/conductor/coop/snapmap_default",
          BOSS_CONDUCTOR("3", CITEM(2, "2097152", "ai/demon/spider_mastermind_base")) },
        ENC("localspi", "single_spider_mastermind", "2097152"),
        { REQ_SPIDER, "aiFSMManager", "states/spidermastermind", SPIDER_ROOT_AND_RENAMED },
    };
    static const fx scenes[] = {   /* body clips and an alias; a clip the hands mod adds too, other rows */
        { REQ_BODY, "md6Def", "player/mp/tp_body_mp.md6",
          BODY_WITH("\t\tanim \"md6/mods/kscenes0/a.md6anim\" {\n\t\t\tevent \"ae_hide\" {\n\t\t\t\tframe 1\n\t\t\t}\n\t\t}\n"
                    "\t\tanim \"md6/shared.md6anim\" {\n\t\t\tevent \"ae_scene\" {\n\t\t\t\tframe 2\n\t\t\t}\n\t\t}\n",
                    "\t\talias { name \"mods/kscenes0/x\" anim \"md6/mods/kscenes0/x.md6anim\" }\n") },
    };
    static const fx hands[] = {   /* player fields, a body clip, a weapon's field */
        { REQ_PLAYER, "entityDef", "player/coop",
          PLAYER_WITH("\t\thandsModelMPUseDoomHands = \"player/fp_hands.md6\";\r\n"
                      "\t\tthirdPersonBodyMPUseDoomHands = \"mods/khands00/body\";\r\n") },
        { REQ_BODY, "md6Def", "player/mp/tp_body_mp.md6",
          BODY_WITH("\t\tanim \"md6/mods/khands00/b.md6anim\" {\n\t\t\tevent \"ae_show\" {\n\t\t\t\tframe 4\n\t\t\t}\n\t\t}\n"
                    "\t\tanim \"md6/shared.md6anim\" {\n\t\t\tevent \"ae_hands\" {\n\t\t\t\tframe 9\n\t\t\t}\n\t\t}\n", "") },
        { "generated/decls/entitydef/mods/khands00/body.decl", "entityDef", "mods/khands00/body", "{ inherit = \"player_tp_body_mp\"; }" },
        { REQ_PISTOL, "weapon", "weapon/zion/player/sp/pistol", "{\n\tedit = {\n\t\tdamage = 99;\n\t}\n}\n" },
    };
    static const fx rival[] = {   /* sets the same player field to another value */
        { REQ_PLAYER, "entityDef", "player/coop", PLAYER_WITH("\t\thandsModelMPUseDoomHands = \"mods/krival00/hands.md6\";\r\n") },
    };
    int order[5] = { 0, 1, 2, 3, 4 }, i;
    mkdirs(root);
    for (i = 0; i < 5; ++i) {
        int k0000000 = reverse ? order[4 - i] : order[i];
        if (k0000000 == 0) make_mod(root, reverse ? "z-guard" : "a-guard", "localhel", '1', NULL, guard, 4, 0);
        if (k0000000 == 1) make_mod(root, reverse ? "y-spider" : "b-spider", "localspi", '2', NULL, spider, 3, 0);
        if (k0000000 == 2) make_mod(root, reverse ? "x-scenes" : "c-scenes", "kscenes0", '3', NULL, scenes, 1, 0);
        if (k0000000 == 3) make_mod(root, reverse ? "w-hands" : "d-hands", "khands00", '4', NULL, hands, 4, 0);
        if (k0000000 == 4) make_mod(root, reverse ? "v-rival" : "e-rival", "krival00", '5', NULL, rival, 1, 0);
    }
}

static void conductor_lines(const char *text, char *out)
{
    out[0] = 0;
    (void)sh_modregistry_conductor_rows(text, strlen(text), row_cb, out);
}

static void set_ops(void)
{
    static sh_mb_stock_ops ops;
    memset(&ops, 0, sizeof ops);
    ops.identify = st_identify;
    ops.read = st_read;
    ops.verify = st_verify;
    sh_mb_set_stock_ops(&ops);
}

static void test_rule_only_view(void)
{
    static const fx files[] = {
        { REQ_CONDUCTOR, "entityDef", "ai/conductor/coop/snapmap_default",
          BOSS_CONDUCTOR("4", CITEM(2, "2097152", "mods/localhel/a") CITEM(3, "4194304", "mods/localhel/b")) },
        { "generated/decls/entitydef/mods/localhel/a.decl", "entityDef", "mods/localhel/a", "{ }" },
        { "generated/decls/entitydef/mods/localhel/b.decl", "entityDef", "mods/localhel/b", "{ }" },
        ENC("localhel", "single_a", "2097152"), ENC("localhel", "single_b", "4194304")
    };
    char root[MAX_PATH], hash[65], text[4096];
    const char *list[] = {hash}, *salts[] = {"localhel"}, *rules[] = {"map\n"};
    const char *off[] = {files[2].request, files[4].request, files[1].request, files[3].request};
    sh_modserve_view view = {0};
    printf("-- registry membership follows the local view even when the build stays active\n");
    set_ops();
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\rules\\mods", g_top);
    make_mod(root, "pack", "localhel", '1', NULL, files, 5, 0);
    hash_of('1', hash);
    sh_modserve_scope_enable(1);
    CHECK(sh_modserve_index_build(root) == 1);
    sh_modserve_scope_set_rules(salts, rules, 1, 0);
    CHECK(sh_modserve_scope_set(list, 1, 1) >= 0);
    CHECK(open_text(REQ_CONDUCTOR, text, sizeof text) == 1 && strstr(text, "mods/localhel/b"));
    view.hash = hash;
    view.off = off;
    view.play = 1;
    for (int pass = 0; pass < 3; pass++) {
        view.noff = pass == 1 ? 4 : 2;
        sh_modserve_scope_views(&view, 1);
        (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY);
        CHECK(sh_modserve_level_hides("mods/localhel/b"));
        CHECK(sh_modserve_level_hides("mods/localhel/a") == (pass == 1));
        int got = open_text(REQ_CONDUCTOR, text, sizeof text);
        CHECK(got <= 0 || !strstr(text, "mods/localhel/b"));
        if (pass == 1) CHECK(got <= 0 || !strstr(text, "mods/localhel/"));
        else CHECK(got == 1 && strstr(text, "mods/localhel/a"));
        (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR);
        CHECK(open_text(REQ_CONDUCTOR, text, sizeof text) == 1 && strstr(text, "mods/localhel/b"));
    }
    sh_modserve_scope_views(NULL, 0);
    CHECK(sh_modserve_scope_set(NULL, 0, 0) >= 0);
    sh_modserve_scope_enable(0);
    sh_mb_set_stock_ops(NULL);
}

static void test_generation(void)
{
    static char text[65536], rep[32768], rows1[1024], rows2[1024];
    char root[MAX_PATH], root2[MAX_PATH], hg[65], hs[65], hsc[65], hh[65], hr[65], key[80], line[512];
    const char *list[5];
    sh_modserve_hit hit;
    printf("-- derived edits: generated per map from the declared set\n");
    set_ops();
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\set-a\\mods", g_top);
    _snprintf_s(root2, sizeof root2, _TRUNCATE, "%s\\set-b\\mods", g_top);
    build_set(root, 0);
    build_set(root2, 1);
    hash_of('1', hg); hash_of('2', hs); hash_of('3', hsc); hash_of('4', hh); hash_of('5', hr);

    sh_modserve_scope_enable(1);
    CHECK(sh_modserve_index_build(root) == 5);
    /* No map open, nothing declared: the game's files; an edited copy is never served. */
    CHECK(sh_modserve_scope_set(NULL, 0, 0) >= 0);
    CHECK(open_text(REQ_PLAYER, text, sizeof text) <= 0 && open_text(REQ_CONDUCTOR, text, sizeof text) <= 0);
    CHECK(!sh_modserve_lookup(REQ_PISTOL, &hit));

    /* Both boss packs: their items added, the bits assigned from 1 << 19
     * without collision (both authors wrote 2097152), in row order then by
     * encounter name; the encounters and the score served with them. */
    list[0] = hg; list[1] = hs;
    CHECK(sh_modserve_scope_set(list, 2, 1) >= 2);
    CHECK(open_text(REQ_CONDUCTOR, text, sizeof text) == 1);
    conductor_lines(text, rows1);
    CHECK(!strcmp(rows1, "SPAWN_AI_TYPE_IMP=ai/demon/imp_coop;SPAWN_AI_TYPE_ARCHVILE=ai/demon/archvile_coop;"
                         "1048576=ai/demon/talismanguard/staff;524288=ai/demon/talismanguard/hammer;"
                         "2097152=ai/demon/spider_mastermind_base;") || (printf("%s\n", rows1), 0));
    CHECK(strstr(text, "\t\t\tnum = 5;\r\n") && strstr(text, "globalAIMods = {\r\n\t\t\tnum = 1;"));
    CHECK(sh_modserve_lookup(REQ_CONDUCTOR, &hit) && !strcmp(hit.bundle_id, "snapmap-plus.registries"));
    CHECK(open_text("generated/decls/snapaiencounter/mods/localhel/single_hell_guard_staff.decl", text, sizeof text) == 1 &&
          strstr(text, "memberType = \"1048576\""));
    CHECK(open_text("generated/decls/snapaiencounter/mods/localhel/single_hell_guard_hammer.decl", text, sizeof text) == 1 &&
          strstr(text, "memberType = \"524288\""));
    CHECK(open_text("generated/decls/snapaiscore/mods/localhel/hell_guard_staff.decl", text, sizeof text) == 1 && strstr(text, "aiType = \"1048576\""));
    CHECK(open_text("generated/decls/snapaiencounter/mods/localspi/single_spider_mastermind.decl", text, sizeof text) == 1 &&
          strstr(text, "memberType = \"2097152\""));
    /* The spider's FSM states: its root graph replaces the stock entry of that name, its renamed copy is added. */
    CHECK(open_text(REQ_SPIDER, text, sizeof text) == 1 && strstr(text, "fsmType = \"idAIFSM\"") &&
          strstr(text, "spiderMastermind_attacks") && count_of(text, "name = \"spiderMastermind\"") == 1);
    /* The other row order swaps them, deterministically. */
    list[0] = hs; list[1] = hg;
    CHECK(sh_modserve_scope_set(list, 2, 1) >= 1);
    CHECK(open_text(REQ_CONDUCTOR, text, sizeof text) == 1);
    conductor_lines(text, rows2);
    CHECK(strstr(rows2, "524288=ai/demon/spider_mastermind_base;") != NULL);
    CHECK(open_text("generated/decls/snapaiencounter/mods/localspi/single_spider_mastermind.decl", text, sizeof text) == 1 &&
          strstr(text, "memberType = \"524288\""));
    /* The same manifest on an install in the opposite folder order: the same texts. */
    list[0] = hg; list[1] = hs;
    CHECK(sh_modserve_index_build(root2) == 5);
    CHECK(sh_modserve_scope_set(list, 2, 1) >= 0);
    CHECK(open_text(REQ_CONDUCTOR, text, sizeof text) == 1);
    conductor_lines(text, rows2);
    CHECK(!strcmp(rows1, rows2));
    CHECK(sh_modserve_index_build(root) == 5);

    /* Two bodies merged per clip (a clip both add keeps both rows), the
     * player fields and a weapon field of one bundle. */
    list[0] = hsc; list[1] = hh;
    CHECK(sh_modserve_scope_set(list, 2, 1) >= 2);
    CHECK(open_text(REQ_BODY, text, sizeof text) == 1 && strstr(text, "md6/mods/kscenes0/a.md6anim") &&
          strstr(text, "md6/mods/khands00/b.md6anim") && strstr(text, "anim \"md6/a.md6anim\"") && strstr(text, "mods/kscenes0/x"));
    CHECK(count_of(text, "anim \"md6/shared.md6anim\"") == 1 && strstr(text, "ae_scene") && strstr(text, "ae_hands"));
    CHECK(sh_modregistry_body_clips(text, strlen(text)) == 4);
    CHECK(open_text(REQ_PLAYER, text, sizeof text) == 1 && strstr(text, "handsModelMPUseDoomHands = \"player/fp_hands.md6\";") &&
          strstr(text, "thirdPersonBodyMPUseDoomHands = \"mods/khands00/body\";") && strstr(text, "inherit = \"player/mp\";") &&
          strstr(text, "\t\t\t\tnum = 3;\r\n"));
    CHECK(open_text(REQ_PISTOL, text, sizeof text) == 1 && strstr(text, "damage = 99;"));
    CHECK(sh_modserve_lookup(REQ_PISTOL, &hit) && !strcmp(hit.bundle_id, "snapmap-plus.registries"));
    rep[0] = 0;
    CHECK(sh_modserve_registry_report(report_line, rep) > 0);
    CHECK(strstr(rep, "registry " REQ_PLAYER ": generated") &&
          strstr(rep, "md6def/player/mp/tp_body_mp.md6: 3 edit(s) from kscenes0") &&
          strstr(rep, "player body: the merged body holds 4 clips and 1 alias") &&
          strstr(rep, "registry edits " REQ_PLAYER ": khands00 edits it; its copy is never served"));
    if (!strstr(rep, "player body: the merged body holds 4 clips")) printf("%s\n", rep);
    /* Played: the same (the declared set serves in Play). */
    CHECK(sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY) >= 0);
    CHECK(open_text(REQ_PISTOL, text, sizeof text) == 1 && strstr(text, "damage = 99;"));
    (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR);

    /* The weapon's edits apply only when its bundle is declared. */
    list[0] = hsc;
    CHECK(sh_modserve_scope_set(list, 1, 1) >= 1);
    CHECK(!sh_modserve_lookup(REQ_PISTOL, &hit) && open_text(REQ_PISTOL, text, sizeof text) <= 0);
    CHECK(open_text(REQ_PLAYER, text, sizeof text) <= 0);   /* no declared bundle edits it: the game's */

    /* A clash: row order without a choice, one line naming it; the map's choice wins. */
    list[0] = hh; list[1] = hr;
    g_log_len = 0; g_log[0] = 0;
    CHECK(sh_modserve_scope_set(list, 2, 1) >= 2);
    CHECK(open_text(REQ_PLAYER, text, sizeof text) == 1 && strstr(text, "handsModelMPUseDoomHands = \"player/fp_hands.md6\";"));
    CHECK(log_has("entitydef/player/coop/edit/handsModelMPUseDoomHands: set by khands00, "
                  "krival00; serving khands00 (row order; choose with "
                  "sh_mods choose \"entitydef/player/coop/edit/handsModelMPUseDoomHands\" \"<mod name>\")"));
    CHECK(HO(line, sh_modregistry_choose_command("entitydef/player/coop/edit/handsModelMPUseDoomHands", "nobody", HO_P(0))) == -1 &&
          !strcmp(line, "MODS: choose: no mod named 'nobody' is used by this map."));
    /* The mod is named as the player names it: here by its folder. */
    CHECK((HO(line, sh_modregistry_choose_command("entitydef/player/coop/edit/handsModelMPUseDoomHands", "E-RIVAL", HO_P(0))) >= 1 ||
           HO(line, sh_modregistry_choose_command("entitydef/player/coop/edit/handsModelMPUseDoomHands", "V-RIVAL", HO_P(0))) >= 1) &&
          strstr(line, "this map now uses krival00's value for entitydef/player/coop/edit/handsModelMPUseDoomHands. Save the map"));
    CHECK(open_text(REQ_PLAYER, text, sizeof text) == 1 && strstr(text, "handsModelMPUseDoomHands = \"mods/krival00/hands.md6\";") &&
          strstr(text, "thirdPersonBodyMPUseDoomHands = \"mods/khands00/body\";"));
    CHECK(sh_modregistry_choices_get("entitydef/player/coop/edit/handsModelMPUseDoomHands", key, sizeof key) && !strcmp(key, "krival00"));
    CHECK(HO(line, sh_modregistry_choose_command("player.hands", "krival00", HO_P(0))) == -1 && strstr(line, "is not a setting two mods disagree on"));
    CHECK(HO(line, sh_modregistry_choose_command("entitydef/player/coop/edit/handsModelMPUseDoomHands", "", HO_P(0))) >= 1);
    CHECK(open_text(REQ_PLAYER, text, sizeof text) == 1 && strstr(text, "player/fp_hands.md6"));
    /* The losing source's edit is counted: superseded by row order, then by the map's choice. */
    CHECK(log_has("2 edit(s) from krival00: 0 applied, 1 already held, 1 superseded by khands00 (row order)"));
    CHECK(log_has("3 edit(s) from khands00: 2 applied, 0 already held, 1 superseded by krival00's choice"));

    /* A choice persists: the save writes it into its key's row, a load reads
     * it back, and the next listing applies it. */
    {
        static const char MAPJ[] = "{\"entities\":[],\"variables\":{\"allocCount\":[0,0,0,0,0],\"string\":[]}}";
        sh_modmanifest_row ra, rb;
        char *saved;
        size_t slen = 0;
        memset(&ra, 0, sizeof ra);
        memset(&rb, 0, sizeof rb);
        strcpy_s(ra.salt, sizeof ra.salt, "khands00");
        strcpy_s(ra.build, sizeof ra.build, hh);
        strcpy_s(rb.salt, sizeof rb.salt, "krival00");
        strcpy_s(rb.build, sizeof rb.build, hr);
        ra.size = rb.size = 10;
        CHECK(sh_modmanifest_current_use_map(&ra) >= 0 && sh_modmanifest_current_use_map(&rb) >= 0);
        CHECK(HO(line, sh_modregistry_choose_command("entitydef/player/coop/edit/handsModelMPUseDoomHands", "krival00", HO_P(0))) >= 1 &&
              strstr(line, "Save the map to keep the choice."));
        saved = sh_modmanifest_on_save(MAPJ, sizeof MAPJ - 1, &slen);
        CHECK(saved && strstr(saved, "krival00") && strstr(saved, "choices") &&
              strstr(saved, "entitydef/player/coop/edit/handsModelMPUseDoomHands"));
        /* Another map in between: no choice; row order serves. */
        sh_modmanifest_reset();
        CHECK(!sh_modregistry_choices_get("entitydef/player/coop/edit/handsModelMPUseDoomHands", key, sizeof key));
        CHECK(sh_modserve_scope_set(list, 2, 1) >= 0);
        CHECK(open_text(REQ_PLAYER, text, sizeof text) == 1 && strstr(text, "handsModelMPUseDoomHands = \"player/fp_hands.md6\";"));
        /* The saved map loaded again: its choice is read back and applied. */
        if (saved) sh_modmanifest_prepare_load(saved, slen);
        CHECK(sh_modregistry_choices_get("entitydef/player/coop/edit/handsModelMPUseDoomHands", key, sizeof key) &&
              !strcmp(key, "krival00"));
        CHECK(sh_modserve_scope_set(list, 2, 1) >= 0);
        CHECK(open_text(REQ_PLAYER, text, sizeof text) == 1 &&
              strstr(text, "handsModelMPUseDoomHands = \"mods/krival00/hands.md6\";"));
        if (saved) HeapFree(GetProcessHeap(), 0, saved);
    }

    CHECK(sh_modserve_scope_set(NULL, 0, 0) >= 0);
    sh_modmanifest_reset();
    sh_modserve_scope_enable(0);
    sh_mb_set_stock_ops(NULL);
}

/* What a refresh walk offers: the requests, and the gates of the player entity's. */
typedef struct rf_seen { char requests[4096]; int player_gates; } rf_seen;
static int rf_visit(void *context, const sh_modserve_refresh_item *it)
{
    rf_seen *s = (rf_seen *)context;
    strcat_s(s->requests, sizeof s->requests, it->request);
    strcat_s(s->requests, sizeof s->requests, ";");
    if (!strcmp(it->request, REQ_PLAYER)) s->player_gates = it->gates_live;
    return 0;   /* keep pending */
}

/* A refresh walk that applies what it is offered (the engine's re-parse). */
static int rf_apply(void *context, const sh_modserve_refresh_item *it)
{
    rf_seen *s = (rf_seen *)context;
    strcat_s(s->requests, sizeof s->requests, it->request);
    strcat_s(s->requests, sizeof s->requests, it->gone ? "(game);" : ";");
    return 1;
}

/* "Use in this map" and "Remove from map" on the open map: the generated
 * player entity and weapon are pending at once and offered to the refresh;
 * the edited copies never reach the engine. */
static void test_map_add_remove(void)
{
    char root[MAX_PATH], hh[65];
    static char text[65536];
    const char *list[1];
    sh_modserve_diff d;
    rf_seen seen;
    printf("-- derived edits: map add and remove bring the generated files in and out at once\n");
    set_ops();
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\set-a\\mods", g_top);
    hash_of('4', hh);
    sh_modserve_scope_enable(1);
    CHECK(sh_modserve_index_build(root) == 5);
    CHECK(sh_modserve_scope_set(NULL, 0, 1) >= 0);
    memset(&seen, 0, sizeof seen);
    (void)sh_modserve_each_refresh(rf_apply, &seen);
    sh_modserve_last_diff(&d);
    CHECK(d.pending == 0 && open_text(REQ_PLAYER, text, sizeof text) <= 0);
    list[0] = hh;
    CHECK(sh_modserve_scope_set(list, 1, 1) >= 1);
    sh_modserve_last_diff(&d);
    CHECK(d.pending >= 2);
    memset(&seen, 0, sizeof seen);
    (void)sh_modserve_each_refresh(rf_apply, &seen);
    CHECK(strstr(seen.requests, REQ_PLAYER ";") && strstr(seen.requests, REQ_PISTOL ";"));
    sh_modserve_last_diff(&d);
    CHECK(d.pending == 0);
    /* The edited copies: not in the plan, not answered to a lookup or a probe, no conflict. */
    {
        sh_modserve_plan plan;
        int unknown = 0, s, copies = 0;
        CHECK(sh_modserve_plan_bundles(list, 1, &plan, &unknown) > 0);
        for (s = 0; s < plan.count; ++s) copies += !strcmp(plan.steps[s].name, "player/coop") || !strcmp(plan.steps[s].name, "weapon/zion/player/sp/pistol");
        CHECK(copies == 0);
        sh_modserve_plan_free(&plan);
        CHECK(sh_modserve_lookup(REQ_PLAYER, NULL));
        CHECK(!sh_modserve_conflict_info(REQ_PLAYER, NULL) && !sh_modserve_conflict_info(REQ_BODY, NULL));
    }
    /* Map remove: back to the game's texts, pending and offered as the game's. */
    CHECK(sh_modserve_scope_set(NULL, 0, 1) >= 1);
    sh_modserve_last_diff(&d);
    CHECK(d.pending >= 2);
    memset(&seen, 0, sizeof seen);
    (void)sh_modserve_each_refresh(rf_apply, &seen);
    CHECK(strstr(seen.requests, REQ_PLAYER "(game);") && strstr(seen.requests, REQ_PISTOL "(game);"));
    CHECK(open_text(REQ_PLAYER, text, sizeof text) <= 0 && !sh_modserve_lookup(REQ_PISTOL, NULL));
    CHECK(sh_modserve_scope_set(NULL, 0, 0) >= 0);
    sh_modserve_scope_enable(0);
    sh_mb_set_stock_ops(NULL);
}

/* A rescan marks changed generated text, generated text is gated by its
 * sources' requirements, and a whole copy at a generated name is its mod's
 * edits. */
static void test_leftovers(void)
{
    static const fx body1[] = {
        { REQ_BODY, "md6Def", "player/mp/tp_body_mp.md6",
          BODY_WITH("\t\tanim \"md6/mods/kedit000/one.md6anim\" {\n\t\t\tevent \"ae_hide\" {\n\t\t\t\tframe 1\n\t\t\t}\n\t\t}\n", "") },
    };
    static const fx body2[] = {
        { REQ_BODY, "md6Def", "player/mp/tp_body_mp.md6",
          BODY_WITH("\t\tanim \"md6/mods/kedit000/one.md6anim\" {\n\t\t\tevent \"ae_hide\" {\n\t\t\t\tframe 1\n\t\t\t}\n\t\t}\n"
                    "\t\tanim \"md6/mods/kedit000/two.md6anim\" {\n\t\t\tevent \"ae_show\" {\n\t\t\t\tframe 2\n\t\t\t}\n\t\t}\n", "") },
    };
    static const fx gated[] = {
        { REQ_PLAYER, "entityDef", "player/coop", PLAYER_WITH("\t\tthirdPersonBodyMPUseDoomHands = \"mods/kgated00/body\";\r\n") },
        { "generated/decls/entitydef/mods/kgated00/body.decl", "entityDef", "mods/kgated00/body", "{ inherit = \"player_tp_body_mp\"; }" },
    };
    static const fx gated2[] = {
        { REQ_PLAYER, "entityDef", "player/coop", PLAYER_WITH("\t\tthirdPersonBodyMPUseDoomHands = \"mods/kgated00/body\";\r\n"
                                                             "\t\thandsModelMPUseDoomHands = \"player/fp_hands.md6\";\r\n") },
        { "generated/decls/entitydef/mods/kgated00/body.decl", "entityDef", "mods/kgated00/body", "{ inherit = \"player_tp_body_mp\"; }" },
    };
    static const fx whole[] = {   /* a whole copy of the spider states (a replacement), one graph added */
        { REQ_SPIDER, "aiFSMManager", "states/spidermastermind",
          "{\n\tedit = {\n\t\tobject = {\n\t\t\tdebugFlags = 6;\n\t\t}\n\t\tsubGraphs = {\n\t\t\tsubGraph = {\n\t\t\t\tobject = {\n"
          "\t\t\t\t\tname = \"spiderMastermind\";\n\t\t\t\t}\n\t\t\t}\n\t\t\tsubGraph = {\n\t\t\t\tobject = {\n"
          "\t\t\t\t\tname = \"legacy_root\";\n\t\t\t\t}\n\t\t\t}\n\t\t}\n\t}\n}\n" },
    };
    static const fx adder[] = {   /* edits the same states: one graph added */
        { REQ_SPIDER, "aiFSMManager", "states/spidermastermind",
          "{\n\tedit = {\n\t\tobject = {\n\t\t\tdebugFlags = 6;\n\t\t}\n\t\tsubGraphs = {\n\t\t\tsubGraph = {\n\t\t\t\tobject = {\n"
          "\t\t\t\t\tname = \"spiderMastermind\";\n\t\t\t\t}\n\t\t\t}\n\t\t\tsubGraph = {\n\t\t\t\tobject = {\n"
          "\t\t\t\t\tname = \"ext_root\";\n\t\t\t\t}\n\t\t\t}\n\t\t}\n\t}\n}\n" },
    };
    static char text[65536];
    char root[MAX_PATH], he[65], hg[65], hc[65], hx[65], path[MAX_PATH];
    const char *list[3];
    sh_modserve_diff d;
    rf_seen seen;
    printf("-- derived edits: rescan marks, gates of generated text, whole copies\n");
    set_ops();
    _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\set-left\\mods", g_top);
    mkdirs(root);
    make_mod(root, "edit", "kedit000", '6', NULL, body1, 1, 0);
    make_mod(root, "gated", "kgated00", '7', "\"requirements\": {\"cvars\": {\"g_weaponDoomMPUseDoomHands\": \"1\"}},", gated, 2, 0);
    make_mod(root, "copy", "kcopy000", '8', NULL, whole, 1, 1);
    make_mod(root, "ext", "kext0000", '9', NULL, adder, 1, 0);
    hash_of('6', he); hash_of('7', hg); hash_of('8', hc); hash_of('9', hx);
    sh_modserve_scope_enable(1);
    CHECK(sh_modserve_index_build(root) == 4);
    list[0] = he; list[1] = hg;
    CHECK(sh_modserve_scope_set(list, 2, 1) >= 1);
    CHECK(open_text(REQ_BODY, text, sizeof text) == 1 && strstr(text, "md6/mods/kedit000/one.md6anim") && !strstr(text, "two.md6anim"));
    CHECK(open_text(REQ_PLAYER, text, sizeof text) == 1 && strstr(text, "mods/kgated00/body"));
    /* The author edits the copy and rebuilds; the rescan marks the body for refresh. */
    make_mod(root, "edit", "kedit000", '6', NULL, body2, 1, 0);
    CHECK(sh_modserve_index_build(root) == 4);
    sh_modserve_last_diff(&d);
    CHECK(d.changed_decls >= 1);
    CHECK(open_text(REQ_BODY, text, sizeof text) == 1 && strstr(text, "two.md6anim"));
    memset(&seen, 0, sizeof seen);
    seen.player_gates = -1;
    (void)sh_modserve_each_refresh(rf_visit, &seen);
    CHECK(strstr(seen.requests, REQ_BODY ";") != NULL || (printf("  refresh: %s\n", seen.requests), 0));
    /* The player entity's text comes from kgated00, whose cvar is not live: gated as its source. */
    make_mod(root, "gated", "kgated00", '7', "\"requirements\": {\"cvars\": {\"g_weaponDoomMPUseDoomHands\": \"1\"}},", gated2, 2, 0);
    CHECK(sh_modserve_index_build(root) == 4);
    memset(&seen, 0, sizeof seen);
    seen.player_gates = -1;
    (void)sh_modserve_each_refresh(rf_visit, &seen);
    CHECK(seen.player_gates == 0 || (printf("  player gates %d: %s\n", seen.player_gates, seen.requests), 0));
    /* A whole copy at a generated name is that mod's edits. */
    list[0] = hc; list[1] = hx;
    CHECK(sh_modserve_scope_set(list, 2, 1) >= 1);
    CHECK(open_text(REQ_SPIDER, text, sizeof text) == 1 && strstr(text, "legacy_root") && strstr(text, "ext_root") &&
          strstr(text, "spiderMastermind"));
    /* Alone, the whole copy serves as it is (no bundle edits that file). */
    list[0] = hc;
    CHECK(sh_modserve_scope_set(list, 1, 1) >= 1);
    CHECK(open_text(REQ_SPIDER, text, sizeof text) == 1 && strstr(text, "legacy_root") && !strstr(text, "ext_root"));
    CHECK(sh_modserve_scope_set(NULL, 0, 0) >= 0);
    sh_modmanifest_reset();
    sh_modserve_scope_enable(0);
    sh_mb_set_stock_ops(NULL);
}

/* ------------------------------------------------------------------ the SnapMap contract */

#define REQ_E2 "generated/decls/snapaiencounter/e2_imp_pack.decl"
static const char STOCK_E2[] =
    "{\n\tedit = {\n\t\tmemberList = {\n\t\t\tnum = 2;\n\t\t\titem[0] = {\n\t\t\t\tmemberType = \"SPAWN_AI_TYPE_IMP\";\n"
    "\t\t\t\tnumToSpawn = 3;\n\t\t\t}\n\t\t\titem[1] = {\n\t\t\t\tmemberType = \"SPAWN_AI_TYPE_BARON\";\n"
    "\t\t\t\tnumToSpawn = 1;\n\t\t\t}\n\t\t}\n\t}\n}\n";
static const char STOCK_SINGLE_LIST[] =
    "{\n\tedit = {\n\t\tvalidEncounters = {\n\t\t\tnum = 2;\n\t\t\titem[0] = \"single_imp\";\n"
    "\t\t\titem[1] = \"single_baron\";\n\t\t}\n\t}\n}\n";

/* Explicit changes to a stock encounter are normal game-file edits; the two conductor rows alone never request one. */
static char *port_edits(unsigned authored, const char *standin, const char *def)
{
    char conductor[2048], e2[1024], *a, *b, *out;
    _snprintf_s(conductor, sizeof conductor, _TRUNCATE,
        "{\r\n\tinherit = \"ai/base/conductor\";\r\n\tedit = {\r\n\t\taiTypeList = {\r\n\t\t\tnum = 3;\r\n"
        "\t\t\titem[0] = {\r\n\t\t\t\taiType = \"SPAWN_AI_TYPE_IMP\";\r\n\t\t\t\tentityDef = \"ai/demon/imp_coop\";\r\n\t\t\t}\r\n"
        "\t\t\titem[1] = {\r\n\t\t\t\taiType = \"SPAWN_AI_TYPE_ARCHVILE\";\r\n\t\t\t\tentityDef = \"ai/demon/archvile_coop\";\r\n\t\t\t}\r\n"
        "\t\t\titem[2] = {\r\n\t\t\t\taiType = \"%s %u\";\r\n\t\t\t\tentityDef = \"%s\";\r\n\t\t\t}\r\n"
        "\t\t}\r\n\t\tglobalAIMods = {\r\n\t\t\tnum = 2;\r\n\t\t\titem[0] = {\r\n\t\t\t\taiType = \"SPAWN_AI_TYPE_IMP\";\r\n\t\t\t}\r\n"
        "\t\t\titem[1] = {\r\n\t\t\t\taiType = \"%u\";\r\n\t\t\t}\r\n\t\t}\r\n\t}\r\n}", standin, authored, def, authored);
    _snprintf_s(e2, sizeof e2, _TRUNCATE,
        "{\n\tedit = {\n\t\tmemberList = {\n\t\t\tnum = 2;\n\t\t\titem[0] = {\n\t\t\t\tmemberType = \"SPAWN_AI_TYPE_IMP %u\";\n"
        "\t\t\t\tnumToSpawn = 3;\n\t\t\t}\n\t\t\titem[1] = {\n\t\t\t\tmemberType = \"SPAWN_AI_TYPE_BARON\";\n"
        "\t\t\t\tnumToSpawn = 1;\n\t\t\t}\n\t\t}\n\t}\n}\n", authored);
    a = sh_dt_diff(REQ_CONDUCTOR, STOCK_CONDUCTOR, strlen(STOCK_CONDUCTOR), conductor, strlen(conductor), NULL, NULL, 0);
    b = sh_dt_diff(REQ_E2, STOCK_E2, strlen(STOCK_E2), e2, strlen(e2), NULL, NULL, 0);
    if (!a || !b) { free(a); free(b); return NULL; }
    out = (char *)malloc(strlen(a) + strlen(b) + 4);
    if (out) sprintf_s(out, strlen(a) + strlen(b) + 4, "[%s,%s]", a, b);
    free(a);
    free(b);
    return out;
}

static int refused_entity(void *context, const char *name)
{
    return !_stricmp((const char *)context, name);
}

static void test_contract(void)
{
    static const char ENC[] = "{ edit = { memberList = { num = 1; item[0] = { memberType = \"2097152\"; numToSpawn = 1; } } } }";
    static const char SCORE[] = "{ edit = { aiType = \"2097152\"; baseScore = 900; fallOffRate = 0.3; } }";
    sh_mr_target tg[3] = {
        { REQ_CONDUCTOR, STOCK_CONDUCTOR, sizeof STOCK_CONDUCTOR - 1 },
        { REQ_E2, STOCK_E2, sizeof STOCK_E2 - 1 },
        { NULL, STOCK_SINGLE_LIST, sizeof STOCK_SINGLE_LIST - 1 },
    };
    const char *grown[2] = { "mods/aaaaaaaa/single_tyrant", "single_imp" };
    sh_mr_decl da[2] = { { "mods/aaaaaaaa/single_tyrant", ENC, sizeof ENC - 1, 0, 101 },
                         { "mods/aaaaaaaa/tyrant", SCORE, sizeof SCORE - 1, 1, 102 } };
    sh_mr_decl db[1] = { { "mods/bbbbbbbb/single_arachnotron", ENC, sizeof ENC - 1, 0, 201 } };
    sh_mr_source src[2];
    sh_mr_result r;
    unsigned own = 0, like = 0;
    char *ea = port_edits(2097152u, "SPAWN_AI_TYPE_BARON", "mods/aaaaaaaa/ai/demon/tyrant");
    char *eb = port_edits(2097152u, "SPAWN_AI_TYPE_IMP", "mods/bbbbbbbb/ai/demon/arachnotron");
    int i, ok_rw = 0;
    printf("-- the SnapMap contract: stand-ins, every number a mod wrote, composed members, grown pickers, vanilla\n");
    tg[2].request = SH_MR_GROWN_LISTS[0];
    /* the words of a type */
    CHECK(sh_modregistry_type_words("SPAWN_AI_TYPE_BARON 1048576", 27, &own, &like) && own == 1048576u && like == 128u);
    CHECK(!sh_modregistry_type_words("SPAWN_AI_TYPE_IMP 128", 21, &own, &like) && own == 0 && like == (4u | 128u));
    CHECK(sh_modregistry_spawn_flag("spawn_ai_type_lost_soul", 23, &own) && own == (1u << 15) &&
          !sh_modregistry_spawn_flag("SPAWN_AI_TYPE_TYRANT", 20, NULL));
    /* a list grows once per name, whatever the layout */
    {
        size_t len = 0;
        char *t = sh_modregistry_append_list(STOCK_SINGLE_LIST, sizeof STOCK_SINGLE_LIST - 1, "validEncounters", grown, 2, &len);
        CHECK(t && strstr(t, "num = 3;") && strstr(t, "\t\t\titem[2] = \"mods/aaaaaaaa/single_tyrant\";\n\t\t}") &&
              count_of(t, "single_imp") == 1);
        free(t);
        t = sh_modregistry_append_list("{ edit = { validEncounters = { num = 0; } } }", 44, "validEncounters", grown, 1, &len);
        CHECK(t && strstr(t, "num = 1;") && strstr(t, "item[0] = \"mods/aaaaaaaa/single_tyrant\"; }"));
        free(t);
        CHECK(sh_modregistry_append_list(STOCK_SINGLE_LIST, sizeof STOCK_SINGLE_LIST - 1, "validEncounters", grown + 1, 1,
                                         &len) == NULL);
    }
    CHECK(ea && eb);
    if (!ea || !eb) { free(ea); free(eb); return; }
    /* an edits array's numbers, inside its statements' escaped quotes only */
    {
        size_t len = 0;
        unsigned from = 2097152u, to = 524288u;
        char *t = sh_modregistry_rewrite_edits(ea, strlen(ea), &from, &to, 1, &len);
        CHECK(t && !strstr(t, "2097152") && strstr(t, "SPAWN_AI_TYPE_IMP 524288") && strstr(t, "SPAWN_AI_TYPE_BARON 524288"));
        free(t);
    }
    memset(src, 0, sizeof src);
    src[0].key = "aaaaaaaa"; src[0].who = "Tyrant"; src[0].edits = ea; src[0].edits_len = strlen(ea);
    src[0].decls = da; src[0].ndecls = 2;
    src[1].key = "bbbbbbbb"; src[1].who = "Arachnotron"; src[1].edits = eb; src[1].edits_len = strlen(eb);
    src[1].decls = db; src[1].ndecls = 1;
    CHECK(sh_modregistry_generate(src, 2, tg, 3, NULL, 0, grown, 1, &r));
    /* each port a type of its own though both wrote 2097152, and the stock demon each stands in for */
    CHECK(r.nentries == 2 && r.entries[0].bit == 524288u && r.entries[0].standin == 128u && !r.entries[0].shared &&
          r.entries[1].bit == 1048576u && r.entries[1].standin == 4u);
    /* the conductor serves each item its own type alone, and every row a mod wrote with its number */
    CHECK(r.text[0] && strstr(r.text[0], "aiType = \"524288\";") && strstr(r.text[0], "aiType = \"1048576\";") &&
          !strstr(r.text[0], "SPAWN_AI_TYPE_BARON") && !strstr(r.text[0], "2097152") &&
          count_of(r.text[0], "aiType = \"524288\"") == 2 && count_of(r.text[0], "aiType = \"1048576\"") == 2);
    /* the stock group encounter's member offers both ports beside the Imp: the union, never a clash */
    CHECK(r.text[1] && strstr(r.text[1], "memberType = \"SPAWN_AI_TYPE_IMP 524288 1048576\"") &&
          strstr(r.text[1], "memberType = \"SPAWN_AI_TYPE_BARON\"") && strstr(r.text[1], "num = 2;") && r.nclashes == 0);
    /* the pickers offer the installed mods' singles */
    CHECK(r.text[2] && strstr(r.text[2], "\"mods/aaaaaaaa/single_tyrant\"") && strstr(r.text[2], "num = 3;"));
    for (i = 0; i < r.nrewrites; ++i)
        ok_rw += (r.rewrites[i].id == 101 && strstr(r.rewrites[i].text, "memberType = \"524288\"") != NULL) +
                 (r.rewrites[i].id == 102 && strstr(r.rewrites[i].text, "aiType = \"524288\"") != NULL) +
                 (r.rewrites[i].id == 201 && strstr(r.rewrites[i].text, "memberType = \"1048576\"") != NULL);
    CHECK(ok_rw == 3);
    sh_modregistry_result_free(&r);
    src[1].entity_unavailable = refused_entity;
    src[1].context = "mods/bbbbbbbb/ai/demon/arachnotron";
    CHECK(sh_modregistry_generate(src, 2, tg, 3, NULL, 0, grown, 1, &r));
    CHECK(r.nentries == 1 && r.text[0] && strstr(r.text[0], "mods/aaaaaaaa/ai/demon/tyrant") &&
          !strstr(r.text[0], "mods/bbbbbbbb/ai/demon/arachnotron"));
    sh_modregistry_result_free(&r);
    src[1].entity_unavailable = NULL;
    /* A twelfth port: no free type, so it shares the type of the first port standing in for the same demon. */
    {
        sh_mr_source many[12];
        char *edits[12];
        int k, made = 1;
        memset(many, 0, sizeof many);
        for (k = 0; k < 12; ++k) {
            char key[16], def[64];
            _snprintf_s(key, sizeof key, _TRUNCATE, "salt%04d", k);
            _snprintf_s(def, sizeof def, _TRUNCATE, "mods/%s/ai/demon/port", key);
            edits[k] = port_edits(2097152u, k == 11 || k == 3 ? "SPAWN_AI_TYPE_MANCUBUS" : "SPAWN_AI_TYPE_BARON", def);
            made &= edits[k] != NULL;
            many[k].key = _strdup(key);
            many[k].who = many[k].key;
            many[k].edits = edits[k];
            many[k].edits_len = edits[k] ? strlen(edits[k]) : 0;
        }
        CHECK(made && sh_modregistry_generate(many, 12, tg, 1, NULL, 0, NULL, 0, &r));
        CHECK(r.nentries == 12 && r.entries[11].shared && r.entries[11].bit == r.entries[3].bit &&
              r.entries[10].bit == (1u << 29));
        {
            int said = 0;
            for (i = 0; i < r.nlines; ++i) said |= strstr(r.lines[i], "shares the type of mods/salt0003/ai/demon/port") != NULL;
            CHECK(said);
        }
        sh_modregistry_result_free(&r);
        for (k = 0; k < 12; ++k) { free(edits[k]); free((void *)many[k].key); }
    }
    /* Vanilla stays vanilla: no declared mod and no installed demon generate nothing at all. */
    CHECK(sh_modregistry_generate(NULL, 0, tg, 3, NULL, 0, NULL, 0, &r));
    CHECK(!r.text[0] && !r.text[1] && !r.text[2] && !r.nentries && !r.nrewrites);
    sh_modregistry_result_free(&r);
    /* An installed demon grows the pickers only: the game's conductor and encounters serve as they are. */
    CHECK(sh_modregistry_generate(NULL, 0, tg, 3, NULL, 0, grown, 1, &r));
    CHECK(!r.text[0] && !r.text[1] && r.text[2] && strstr(r.text[2], "single_tyrant") && !r.nentries);
    sh_modregistry_result_free(&r);
    free(ea);
    free(eb);
}

/* ------------------------------------------------------------------ pinned types and the flag picker */

static const char STOCK_FLAGS[] =
    "{\n\tedit = {\n\t\tenumType = \"spawnAIType_t\";\n\t\tvalues = {\n\t\t\tnum = 1;\n\t\t\titem[0] = {\n"
    "\t\t\t\tenumValue = \"SPAWN_AI_TYPE_IMP\";\n\t\t\t\tlabel = \"#str_snapentity_demon_imp\";\n\t\t\t}\n\t\t}\n\t}\n}\n";

static void test_pins_and_flags(void)
{
    static const char ENC_A[] = "{ edit = { memberList = { num = 1; item[0] = { memberType = \"2097152\"; } } "
                                "displayStringId = \"#str_aaaaaaaa_port_name\"; descriptionStringId = \"#str_aaaaaaaa_port_desc\"; } }";
    static const char ENC_B[] = "{ edit = { memberList = { num = 1; item[0] = { memberType = \"2097152\"; } } "
                                "displayStringId = \"#str_bbbbbbbb_port_name\"; } }";
    sh_mr_target tg[2] = { { REQ_CONDUCTOR, STOCK_CONDUCTOR, sizeof STOCK_CONDUCTOR - 1 },
                           { SH_MR_FLAG_PICKER, STOCK_FLAGS, sizeof STOCK_FLAGS - 1 } };
    sh_mr_decl da[1] = { { "mods/aaaaaaaa/single_a", ENC_A, sizeof ENC_A - 1, 0, 1 } };
    sh_mr_decl db[1] = { { "mods/bbbbbbbb/single_b", ENC_B, sizeof ENC_B - 1, 0, 2 } };
    const char *grown[1] = { "mods/aaaaaaaa/single_a" };
    sh_mr_choice pin_b = { "spawnAIType_t/25/mods/bbbbbbbb/single_b", "bbbbbbbb" };
    sh_mr_choice both[2] = { { "spawnAIType_t/25/mods/aaaaaaaa/single_a", "aaaaaaaa" },
                             { "spawnAIType_t/25/mods/bbbbbbbb/single_b", "bbbbbbbb" } };
    sh_mr_choice other_salt = { "spawnAIType_t/25/mods/bbbbbbbb/single_b", "cccccccc" };
    sh_mr_source src[2];
    sh_mr_result r;
    char buf[64];
    char *ea = port_edits(2097152u, "SPAWN_AI_TYPE_BARON", "mods/aaaaaaaa/ai/demon/a");
    char *eb = port_edits(2097152u, "SPAWN_AI_TYPE_IMP", "mods/bbbbbbbb/ai/demon/b");
    printf("-- pinned types and the AI Filter's flag picker\n");
    CHECK(sh_modregistry_flag_name(1u << 19, buf, sizeof buf) && !strcmp(buf, "SPAWN_AI_TYPE_MOD_19"));
    CHECK(sh_modregistry_flag_name(1u << 29, buf, sizeof buf) && !strcmp(buf, "SPAWN_AI_TYPE_MOD_29"));
    CHECK(!sh_modregistry_flag_name(1u << 18, buf, sizeof buf) && !sh_modregistry_flag_name(3u << 19, buf, sizeof buf));
    CHECK(sh_modregistry_decl_string(ENC_A, sizeof ENC_A - 1, "displayStringId", buf, sizeof buf) &&
          !strcmp(buf, "#str_aaaaaaaa_port_name") &&
          !sh_modregistry_decl_string(ENC_B, sizeof ENC_B - 1, "descriptionStringId", buf, sizeof buf) && !buf[0]);
    CHECK(sh_modregistry_slot_valid(pin_b.slot));
    /* the pickers grow with what a mod's Toybox placeable spawns, never with its wave encounters */
    {
        static const char PL[] = "{ class = \"idPlaceableSnapAIEncounter\"; editorVars { placeable = false; } "
                                 "edit = { encounterToSpawn = \"mods/aaaaaaaa/single_a\"; } }";
        static const char NOT[] = "{ class = \"idAI2\"; edit = { encounterToSpawn = \"x\"; } }";
        CHECK(sh_modregistry_placeable_encounter(PL, sizeof PL - 1, buf, sizeof buf) && !strcmp(buf, "mods/aaaaaaaa/single_a"));
        CHECK(!sh_modregistry_placeable_encounter(NOT, sizeof NOT - 1, buf, sizeof buf) && !buf[0]);
        CHECK(!sh_modregistry_placeable_encounter(ENC_A, sizeof ENC_A - 1, buf, sizeof buf));
    }
    CHECK(ea && eb);
    if (!ea || !eb) { free(ea); free(eb); return; }
    memset(src, 0, sizeof src);
    src[0].key = "aaaaaaaa"; src[0].who = "A"; src[0].edits = ea; src[0].edits_len = strlen(ea);
    src[0].decls = da; src[0].ndecls = 1;
    src[1].key = "bbbbbbbb"; src[1].who = "B"; src[1].edits = eb; src[1].edits_len = strlen(eb);
    src[1].decls = db; src[1].ndecls = 1;
    /* without a pin: the lowest free types in row order */
    CHECK(sh_modregistry_generate(src, 2, tg, 2, NULL, 0, NULL, 0, &r));
    CHECK(r.nentries == 2 && r.entries[0].bit == (1u << 19) && r.entries[1].bit == (1u << 20) && !r.entries[1].pinned);
    /* in Play (no grown lists) the flag picker is the game's */
    CHECK(!r.text[1]);
    sh_modregistry_result_free(&r);
    /* the map's pin keeps B's type though A comes first; A takes the lowest free one */
    CHECK(sh_modregistry_generate(src, 2, tg, 2, &pin_b, 1, NULL, 0, &r));
    CHECK(r.nentries == 2 && r.entries[1].bit == (1u << 25) && r.entries[1].pinned && r.entries[0].bit == (1u << 19) &&
          !r.entries[0].pinned && r.text[0] && strstr(r.text[0], "aiType = \"33554432\";"));
    sh_modregistry_result_free(&r);
    /* two pins on one bit: the first in row order keeps it, the other takes the lowest free type */
    CHECK(sh_modregistry_generate(src, 2, tg, 2, both, 2, NULL, 0, &r));
    CHECK(r.nentries == 2 && r.entries[0].bit == (1u << 25) && r.entries[0].pinned && r.entries[1].bit == (1u << 19) &&
          !r.entries[1].pinned);
    sh_modregistry_result_free(&r);
    /* a pin names its mod by salt: another mod's pin is not this one's */
    CHECK(sh_modregistry_generate(src, 2, tg, 2, &other_salt, 1, NULL, 0, &r));
    CHECK(r.nentries == 2 && !r.entries[0].pinned && !r.entries[1].pinned && r.entries[1].bit == (1u << 20));
    sh_modregistry_result_free(&r);
    /* a pin of a demon whose content is not here (its mod's folder absent, its pin kept by the save) keeps its type
     * from the listed ports while a free one is left: A and B go round it */
    {
        sh_mr_choice absent = { "spawnAIType_t/19/mods/dddddddd/single_d", "dddddddd" };
        sh_mr_choice absent_and_b[2] = { { "spawnAIType_t/19/mods/dddddddd/single_d", "dddddddd" },
                                         { "spawnAIType_t/20/mods/bbbbbbbb/single_b", "bbbbbbbb" } };
        CHECK(sh_modregistry_generate(src, 2, tg, 2, &absent, 1, NULL, 0, &r));
        CHECK(r.nentries == 2 && r.entries[0].bit == (1u << 20) && r.entries[1].bit == (1u << 21) &&
              !r.entries[0].pinned && !r.entries[1].pinned);
        sh_modregistry_result_free(&r);
        CHECK(sh_modregistry_generate(src, 2, tg, 2, absent_and_b, 2, NULL, 0, &r));
        CHECK(r.nentries == 2 && r.entries[1].bit == (1u << 20) && r.entries[1].pinned && r.entries[0].bit == (1u << 21));
        sh_modregistry_result_free(&r);
    }
    /* in the editor the flag picker offers each port's type by its member, labelled with its encounter's strings */
    CHECK(sh_modregistry_generate(src, 2, tg, 2, &pin_b, 1, grown, 1, &r));
    CHECK(r.text[1] && strstr(r.text[1], "num = 3;") && strstr(r.text[1], "enumValue = \"SPAWN_AI_TYPE_IMP\";") &&
          strstr(r.text[1], "\t\t\titem[1] = {\n\t\t\t\tenumValue = \"SPAWN_AI_TYPE_MOD_19\";\n"
                            "\t\t\t\tlabel = \"#str_aaaaaaaa_port_name\";\n"
                            "\t\t\t\tdescription = \"#str_aaaaaaaa_port_desc\";\n\t\t\t}\n") &&
          strstr(r.text[1], "enumValue = \"SPAWN_AI_TYPE_MOD_25\";\n\t\t\t\tlabel = \"#str_bbbbbbbb_port_name\";\n\t\t\t}\n"));
    sh_modregistry_result_free(&r);
    /* vanilla: no declared mod gives no type, so the picker is the game's even in the editor */
    CHECK(sh_modregistry_generate(NULL, 0, tg, 2, NULL, 0, grown, 1, &r));
    CHECK(!r.text[0] && !r.text[1] && !r.nentries);
    sh_modregistry_result_free(&r);
    free(ea);
    free(eb);
}

/* ------------------------------------------------------------------ pins kept while a mod's folder is absent */

#define PIN_HAMMER "\"spawnAIType_t/19/mods/localhel/single_hell_guard_hammer\":\"localhel\""
#define PIN_STAFF  "\"spawnAIType_t/20/mods/localhel/single_hell_guard_staff\":\"localhel\""
#define PIN_SPIDER "\"spawnAIType_t/21/mods/localspi/single_spider_mastermind\":\"localspi\""
#define ENC_HAMMER "generated/decls/snapaiencounter/mods/localhel/single_hell_guard_hammer.decl"
#define ENC_STAFF  "generated/decls/snapaiencounter/mods/localhel/single_hell_guard_staff.decl"
#define ENC_SPIDER "generated/decls/snapaiencounter/mods/localspi/single_spider_mastermind.decl"
#define ENC_NEW    "generated/decls/snapaiencounter/mods/localnew/single_new_demon.decl"

static void attach_local(const char *salt, char digit)
{
    sh_modmanifest_row row;
    char h[65];
    memset(&row, 0, sizeof row);
    strcpy_s(row.salt, sizeof row.salt, salt);
    strcpy_s(row.build, sizeof row.build, hash_of(digit, h));
    row.size = 185964430;
    CHECK(sh_modmanifest_current_use_map(&row) >= 0);
}

static int member_type(const char *request, const char *bit)
{
    static char text[65536];
    char want[64];
    _snprintf_s(want, sizeof want, _TRUNCATE, "memberType = \"%s\"", bit);
    return open_text(request, text, sizeof text) == 1 && strstr(text, want) != NULL;
}

/* A single folder as Doomforge emits it. Both the twelfth and the owner of its shared
 * class must still select their own declared actor; all 39 owned files must be rewritten. */
static void test_large_pack(void)
{
    enum { PORTS = 39 };
    fx files[PORTS + 1];
    char root[MAX_PATH], hash[65], generated[24000], extra[18000] = "", chosen[80];
    char names[PORTS][64], requests[PORTS][128], bodies[PORTS][200];
    const char *row[] = { hash };
    int i;
    size_t at = 0;
    set_ops();
    sprintf_s(root, sizeof root, "%s\\large\\mods", g_top);
    for (i = 0; i < PORTS; ++i) {
        unsigned authored = i < 11 ? 1u << (19 + i) : (1u << 29) | ((unsigned)(i - 10) << 19);
        sprintf_s(names[i], sizeof names[i], "mods/largepak/single_%02d", i);
        sprintf_s(requests[i], sizeof requests[i], "generated/decls/snapaiencounter/%s.decl", names[i]);
        sprintf_s(bodies[i], sizeof bodies[i], "{ edit = { memberList = { num = 1; item[0] = { memberType = \"%u\"; } } } }", authored);
        files[i + 1] = (fx){ requests[i], "snapAiEncounter", names[i], bodies[i] };
        at += sprintf_s(extra + at, sizeof extra - at,
                        "\t\t\titem[%d] = { aiType = \"SPAWN_AI_TYPE_BARON %u\"; entityDef = \"mods/largepak/actor_%02d\"; }\r\n",
                        i + 2, authored, i);
    }
    sprintf_s(generated, sizeof generated, BOSS_CONDUCTOR("41", "%s"), extra);
    files[0] = (fx){ REQ_CONDUCTOR, "entityDef", "ai/conductor/coop/snapmap_default", generated };
    make_mod(root, "large", "largepak", 'a', NULL, files, PORTS + 1, 0);
    hash_of('a', hash);
    sh_modserve_scope_enable(1);
    sh_modmanifest_reset();
    CHECK(sh_modserve_index_build(root) >= 1);
    CHECK(sh_modserve_scope_set(row, 1, 1) >= 1);
    for (i = 0; i < PORTS; ++i) {
        char number[24], *actor = sh_modserve_shared_actor(names[i]);
        unsigned bit = i < 11 ? 1u << (19 + i) : 1u << 19;
        sprintf_s(number, sizeof number, "%u", bit);
        CHECK(member_type(requests[i], number));
        sprintf_s(chosen, sizeof chosen, "mods/largepak/actor_%02d", i);
        if (i == 0 || i >= 11) CHECK(actor && !strcmp(actor, chosen));
        else CHECK(!actor);
        free(actor);
    }
    CHECK(!sh_modserve_shared_actor("single_imp"));
    CHECK(sh_modserve_scope_set(NULL, 0, 1) >= 0);
    CHECK(!sh_modserve_shared_actor(names[0]) && !sh_modserve_shared_actor(names[38]));
    sh_modmanifest_reset();
    sh_modserve_scope_enable(0);
    sh_mb_set_stock_ops(NULL);
}

static char *save_map(size_t *len)
{
    static const char MAPJ[] = "{\"entities\":[],\"variables\":{\"allocCount\":[0,0,0,0,0],\"string\":[]}}";
    *len = 0;
    return sh_modmanifest_on_save(MAPJ, sizeof MAPJ - 1, len);
}

static void load_map(char *saved, size_t len)
{
    sh_modmanifest_reset();
    if (saved) sh_modmanifest_prepare_load(saved, len);
}

/* A map with two ports of one mod (the Hell Guard's staff and hammer) and the spider, saved with every folder here,
 * then opened and saved with the guard's folder absent while another mod ports a demon, then reopened with the folder
 * back: the pins, and so the types its AI Filters name, stay; a present folder's demon that is gone gives its pin up. */
static void test_pins_kept_absent(void)
{
    static const fx spider[] = {
        { REQ_CONDUCTOR, "entityDef", "ai/conductor/coop/snapmap_default",
          BOSS_CONDUCTOR("3", CITEM(2, "2097152", "ai/demon/spider_mastermind_base")) },
        ENC("localspi", "single_spider_mastermind", "2097152"),
    };
    static const fx newcomer[] = {
        { REQ_CONDUCTOR, "entityDef", "ai/conductor/coop/snapmap_default",
          BOSS_CONDUCTOR("3", CITEM(2, "2097152", "ai/demon/new_demon")) },
        ENC("localnew", "single_new_demon", "2097152"),
    };
    static const fx guard[] = {
        { REQ_CONDUCTOR, "entityDef", "ai/conductor/coop/snapmap_default",
          BOSS_CONDUCTOR("4", CITEM(2, "2097152", "ai/demon/talismanguard/staff") CITEM(3, "4194304", "ai/demon/talismanguard/hammer")) },
        ENC("localhel", "single_hell_guard_staff", "2097152"),
        ENC("localhel", "single_hell_guard_hammer", "4194304"),
    };
    static const fx guard_staff_only[] = {
        { REQ_CONDUCTOR, "entityDef", "ai/conductor/coop/snapmap_default",
          BOSS_CONDUCTOR("3", CITEM(2, "2097152", "ai/demon/talismanguard/staff")) },
        ENC("localhel", "single_hell_guard_staff", "2097152"),
    };
    char full[MAX_PATH], absent[MAX_PATH], back[MAX_PATH], gone[MAX_PATH], hg[65], hs[65], hn[65], hgo[65];
    const char *list[3];
    char *saved1, *saved2, *saved3;
    size_t len1, len2, len3;
    printf("-- a save keeps the spawn-type pins of a mod whose folder is absent\n");
    set_ops();
    _snprintf_s(full, sizeof full, _TRUNCATE, "%s\\pins-full\\mods", g_top);
    _snprintf_s(absent, sizeof absent, _TRUNCATE, "%s\\pins-absent\\mods", g_top);
    _snprintf_s(back, sizeof back, _TRUNCATE, "%s\\pins-back\\mods", g_top);
    _snprintf_s(gone, sizeof gone, _TRUNCATE, "%s\\pins-gone\\mods", g_top);
    make_mod(full, "a-guard", "localhel", '1', NULL, guard, 3, 0);
    make_mod(full, "b-spider", "localspi", '2', NULL, spider, 2, 0);
    make_mod(absent, "b-spider", "localspi", '2', NULL, spider, 2, 0);
    make_mod(absent, "c-new", "localnew", '7', NULL, newcomer, 2, 0);
    make_mod(back, "a-guard", "localhel", '1', NULL, guard, 3, 0);
    make_mod(back, "b-spider", "localspi", '2', NULL, spider, 2, 0);
    make_mod(back, "c-new", "localnew", '7', NULL, newcomer, 2, 0);
    make_mod(gone, "a-guard", "localhel", '8', NULL, guard_staff_only, 2, 0);
    make_mod(gone, "b-spider", "localspi", '2', NULL, spider, 2, 0);
    hash_of('1', hg); hash_of('2', hs); hash_of('7', hn); hash_of('8', hgo);
    sh_modserve_scope_enable(1);
    sh_modmanifest_reset();

    /* Every folder here: the listing types the hammer 19, the staff 20, the spider 21, and the save pins them. */
    CHECK(sh_modserve_index_build(full) == 2);
    attach_local("localhel", '1');
    attach_local("localspi", '2');
    list[0] = hg; list[1] = hs;
    CHECK(sh_modserve_scope_set(list, 2, 1) >= 1);
    CHECK(member_type(ENC_HAMMER, "524288") && member_type(ENC_STAFF, "1048576") && member_type(ENC_SPIDER, "2097152"));
    saved1 = save_map(&len1);
    CHECK(saved1 && strstr(saved1, PIN_HAMMER) && strstr(saved1, PIN_STAFF) && strstr(saved1, PIN_SPIDER));
    if (saved1 && !strstr(saved1, PIN_STAFF)) printf("%s\n", saved1);

    /* The guard's folder absent, a new port here: the save keeps the guard's two pins as they were, with the row's
     * recorded size, and the newcomer takes a type the map's demons do not hold. */
    CHECK(sh_modserve_index_build(absent) == 2);
    load_map(saved1, len1);
    attach_local("localnew", '7');
    list[0] = hs; list[1] = hn;
    CHECK(sh_modserve_scope_set(list, 2, 1) >= 1);
    CHECK(member_type(ENC_SPIDER, "2097152") && member_type(ENC_NEW, "4194304"));
    saved2 = save_map(&len2);
    CHECK(saved2 && strstr(saved2, PIN_HAMMER) && strstr(saved2, PIN_STAFF) && strstr(saved2, PIN_SPIDER) &&
          strstr(saved2, "\"spawnAIType_t/22/mods/localnew/single_new_demon\":\"localnew\""));
    CHECK(saved2 && strstr(saved2, "\"size\":185964430"));
    if (saved2 && !strstr(saved2, PIN_STAFF)) printf("%s\n", saved2);

    /* The folder back: every demon has the type it had, the newcomer keeps its own. */
    CHECK(sh_modserve_index_build(back) == 3);
    load_map(saved2, len2);
    list[0] = hg; list[1] = hs; list[2] = hn;
    CHECK(sh_modserve_scope_set(list, 3, 1) >= 1);
    CHECK(member_type(ENC_HAMMER, "524288") && member_type(ENC_STAFF, "1048576") && member_type(ENC_SPIDER, "2097152") &&
          member_type(ENC_NEW, "4194304"));

    /* The folder here without the hammer: the listing decides, so the hammer's pin goes and the staff's stays. */
    CHECK(sh_modserve_index_build(gone) == 2);
    load_map(saved1, len1);
    list[0] = hgo; list[1] = hs;
    CHECK(sh_modserve_scope_set(list, 2, 1) >= 1);
    CHECK(member_type(ENC_STAFF, "1048576"));
    saved3 = save_map(&len3);
    CHECK(saved3 && !strstr(saved3, "single_hell_guard_hammer") && strstr(saved3, PIN_STAFF) && strstr(saved3, PIN_SPIDER));

    if (saved1) HeapFree(GetProcessHeap(), 0, saved1);
    if (saved2) HeapFree(GetProcessHeap(), 0, saved2);
    if (saved3) HeapFree(GetProcessHeap(), 0, saved3);
    CHECK(sh_modserve_scope_set(NULL, 0, 0) >= 0);
    sh_modmanifest_reset();
    sh_modserve_scope_enable(0);
    sh_mb_set_stock_ops(NULL);
}

static void test_weapon_inspectors_and_families(void)
{
    /* 1. Stock vs custom snapWeaponFamily_t detection. */
    CHECK(sh_modregistry_weapon_family_stock("WEAPON_FAMILY_CHAINGUN", 22) == 1);
    {
        const char root[] = "{ edit = { weaponSelectionGroup = \"WEAPONSELECTIONGROUP_8\"; } }";
        const char child[] = "{ inherit = \"stock/base\"; edit = { } }";
        const char explicit_mask[] = "{ edit = { snapWeaponFamily = \"65535\"; } }";
        char *parent = sh_mr_weapon_family_parent(root, sizeof root - 1);
        CHECK(parent && !*parent);
        free(parent);
        parent = sh_mr_weapon_family_parent(child, sizeof child - 1);
        CHECK(parent && !strcmp(parent, "stock/base"));
        free(parent);
        CHECK(!sh_mr_weapon_family_parent(explicit_mask, sizeof explicit_mask - 1));
    }
    CHECK(sh_modregistry_weapon_family_stock("WEAPON_FAMILY_NONE", 18) == 1);
    CHECK(sh_modregistry_weapon_family_stock("-1", 2) == 1);
    CHECK(sh_modregistry_weapon_family_stock("32768", 5) == 1);
    CHECK(sh_modregistry_weapon_family_stock("65536", 5) == 0);
    CHECK(sh_modregistry_weapon_family_stock("1073741824", 10) == 0);
    CHECK(sh_modregistry_weapon_family_stock("1073807360", 10) == 0);
    CHECK(sh_modregistry_weapon_family_stock("2147418112", 10) == 0);
    CHECK(sh_modregistry_weapon_family_stock("custom_rifle", 12) == 0);

    /* Only a selected whole-map edit supplies its new family. With the mod off,
     * its editor inspector still uses the same ID, while the stock weapon keeps its bytes. */
    {
        const char *weapon = "generated/decls/weapon/player/stock.decl";
        const char *picker = "generated/decls/snappropertyinspector_weaponcomponentfromentity/all.decl";
        char edits[1024];
        snprintf(edits, sizeof edits, "[{\"file\":\"%s\",\"rule\":\"map\",\"ops\":[{\"op\":\"set\","
                 "\"rule\":1,\"path\":[\"edit\",\"snapWeaponFamily\"],\"entry\":\"snapWeaponFamily = \\\"custom_test\\\";\"}]},"
                 "{\"file\":\"%s\",\"ops\":[{\"op\":\"set\",\"path\":[\"edit\",\"weaponFamily\"],"
                 "\"entry\":\"weaponFamily = \\\"WEAPON_FAMILY_PISTOL custom_test custom_other\\\";\"}]}]", weapon, picker);
        const char *stock = "{ edit = { } }";
        sh_mr_target targets[] = {{weapon, stock, strlen(stock)}, {picker, stock, strlen(stock)}};
        sh_mr_source source = {0};
        source.key = source.who = "modaaaaa";
        source.edits = edits;
        source.edits_len = strlen(edits);
        source.rule_filter = 1;
        for (int on = 0; on < 2; on++) {
            sh_mr_result result;
            source.rules = on ? "map" : "";
            CHECK(sh_modregistry_generate(&source, 1, targets, 2, NULL, 0, NULL, 0, &result));
            CHECK(result.nweapon_families == 2);
            CHECK(result.nweapon_filters == 1 && result.text[1] && strstr(result.text[1], "536870912"));
            if (result.nweapon_filters) {
                CHECK(sh_mr_weapon_filter_contains(result.weapon_filters, 8192));
                CHECK(sh_mr_weapon_filter_contains(result.weapon_filters, SH_MR_WPN_EXT_VALUE(1)));
                CHECK(sh_mr_weapon_filter_contains(result.weapon_filters, SH_MR_WPN_EXT_VALUE(2)));
                CHECK(!sh_mr_weapon_filter_contains(result.weapon_filters, SH_MR_WPN_EXT_VALUE(3)));
                CHECK(!sh_mr_weapon_filter_contains(result.weapon_filters, 16384));
            }
            CHECK(on ? result.text[0] && strstr(result.text[0], "1073872896") : result.text[0] == NULL);
            sh_modregistry_result_free(&result);
        }
        snprintf(edits, sizeof edits, "[{\"file\":\"%s\",\"ops\":[{\"op\":\"set\",\"path\":[\"edit\",\"weaponFamily\"],"
                 "\"entry\":\"weaponFamily = \\\"WEAPON_FAMILY_NONE custom_test\\\";\"}]}]", picker);
        source.edits_len = strlen(edits);
        sh_mr_result wildcard;
        CHECK(sh_modregistry_generate(&source, 1, targets, 2, NULL, 0, NULL, 0, &wildcard));
        CHECK(!wildcard.nweapon_filters && wildcard.text[1] && strstr(wildcard.text[1], "\"-1\""));
        sh_modregistry_result_free(&wildcard);
    }

    /* 2. Pure weapon_inspector.decl and weapon_spawner_inspector.decl growth + dedup + pinata fallback. */
    {
        static const sh_mr_weapon wpns[] = {
            { "weapon/player/coop/loadout/pistol_mp_base", "#str_dup", "#str_dup_d",
              "coop/pickup/pistol_mp_base_one_use", "coop/pickup/pistol_mp_base_drop" },
            { "mods/wpnaaaaa/lance", "#str_lance", "#str_lance_desc",
              "mods/wpnaaaaa/lance_pickup", "mods/wpnaaaaa/lance_drop" },
            { "mods/wpnaaaaa/lance", "#str_lance_dup", "",
              "mods/wpnaaaaa/lance_pickup", NULL },
            { "mods/wpnbbbbb/carbine", "#str_carbine", "",
              "mods/wpnbbbbb/carbine_pickup", NULL },
        };
        size_t len = 0;
        char *wi = sh_modregistry_append_weapons(STOCK_WPN_INSP, strlen(STOCK_WPN_INSP), wpns, 4, &len);
        char *ws = sh_modregistry_append_weapon_spawners(STOCK_WPN_SPAWN, strlen(STOCK_WPN_SPAWN), wpns, 4, &len);
        CHECK(wi != NULL);
        if (wi) {
            CHECK(count_of(wi, "num = 3;") == 3);
            CHECK(strstr(wi, "item[1] = \"mods/wpnaaaaa/lance\";") != NULL);
            CHECK(strstr(wi, "item[2] = \"mods/wpnbbbbb/carbine\";") != NULL);
            CHECK(strstr(wi, "item[1] = \"#str_lance\";") != NULL);
            CHECK(strstr(wi, "item[2] = \"#str_carbine\";") != NULL);
            CHECK(strstr(wi, "item[1] = \"#str_lance_desc\";") != NULL);
            CHECK(strstr(wi, "item[2] = \"\";") != NULL);
            CHECK(strstr(wi, "#str_dup") == NULL);
            CHECK(strstr(wi, "#str_lance_dup") == NULL);
            free(wi);
        }
        CHECK(ws != NULL);
        if (ws) {
            CHECK(strstr(ws, "num = 3;") != NULL);
            CHECK(strstr(ws, "entityStatic = \"mods/wpnaaaaa/lance_pickup\";") != NULL);
            CHECK(strstr(ws, "entityPinata = \"mods/wpnaaaaa/lance_drop\";") != NULL);
            /* Empty entityPinata falls back to entityStatic. */
            CHECK(strstr(ws, "entityStatic = \"mods/wpnbbbbb/carbine_pickup\";") != NULL);
            CHECK(strstr(ws, "entityPinata = \"mods/wpnbbbbb/carbine_pickup\";") != NULL);
            CHECK(strstr(ws, "#str_dup") == NULL);
            free(ws);
        }
    }

    /* 3. Dynamic extended snapWeaponFamily ID allocation across colliding mods (weapon + weaponComponentFromEntity). */
    {
        static const char W_A1[] = "{\n\tedit = {\n\t\tsnapWeaponFamily = \"65536\";\n\t}\n}\n";
        static const char W_A2[] = "{\n\tedit = {\n\t\tsnapWeaponFamily = \"65536\";\n\t}\n}\n";
        static const char I_A[]  = "{\n\tedit = {\n\t\tweaponFamily = \"65536\";\n\t}\n}\n";
        static const char W_B1[] = "{\n\tedit = {\n\t\tsnapWeaponFamily = \"65536\";\n\t}\n}\n";
        static const char W_B2[] = "{\n\tedit = {\n\t\tsnapWeaponFamily = 65536;\n\t}\n}\n";
        static const char I_B[]  = "{\n\tedit = {\n\t\tweaponFamily = \"65536\";\n\t}\n}\n";
        static const char W_C1[] = "{\n\tedit = {\n\t\tsnapWeaponFamily = \"plasma_mk2\";\n\t}\n}\n";
        static const char I_C[]  = "{\n\tedit = {\n\t\tweaponFamily = \"plasma_mk2\";\n\t}\n}\n";
        sh_mr_decl da[3] = {
            { "mods/wpna/base", W_A1, sizeof W_A1 - 1, SH_MR_DECL_WEAPON, 10 },
            { "mods/wpna/alt",  W_A2, sizeof W_A2 - 1, SH_MR_DECL_WEAPON, 11 },
            { "mods/wpna/mods", I_A,  sizeof I_A - 1,  SH_MR_DECL_WEAPON_INSP, 12 },
        };
        sh_mr_decl db[3] = {
            { "mods/wpnb/base", W_B1, sizeof W_B1 - 1, SH_MR_DECL_WEAPON, 20 },
            { "mods/wpnb/alt",  W_B2, sizeof W_B2 - 1, SH_MR_DECL_WEAPON, 21 },
            { "mods/wpnb/mods", I_B,  sizeof I_B - 1,  SH_MR_DECL_WEAPON_INSP, 22 },
        };
        sh_mr_decl dc[2] = {
            { "mods/wpnc/base", W_C1, sizeof W_C1 - 1, SH_MR_DECL_WEAPON, 30 },
            { "mods/wpnc/mods", I_C,  sizeof I_C - 1,  SH_MR_DECL_WEAPON_INSP, 31 },
        };
        sh_mr_source srcs[3] = { {0}, {0}, {0} };
        sh_mr_result r;
        char want_a[64], want_b[64], want_c[64], want_ia[64], want_ib[64], want_ic[64];
        int i, saw_a1 = 0, saw_a2 = 0, saw_ia = 0, saw_b1 = 0, saw_b2 = 0, saw_ib = 0, saw_c1 = 0, saw_ic = 0;
        srcs[0].key = "wpnaaaaa"; srcs[0].who = "Mod A"; srcs[0].decls = da; srcs[0].ndecls = 3;
        srcs[1].key = "wpnbbbbb"; srcs[1].who = "Mod B"; srcs[1].decls = db; srcs[1].ndecls = 3;
        srcs[2].key = "wpnccccc"; srcs[2].who = "Mod C"; srcs[2].decls = dc; srcs[2].ndecls = 2;
        CHECK(sh_modregistry_generate_ex(srcs, 3, NULL, 0, NULL, 0, NULL, 0, NULL, 0, &r));
        CHECK(r.nweapon_families == 3);
        if (r.nweapon_families == 3) {
            CHECK(r.weapon_families[0].bit == SH_MR_WPN_EXT_VALUE(1));
            CHECK(r.weapon_families[1].bit == SH_MR_WPN_EXT_VALUE(2));
            CHECK(r.weapon_families[2].bit == SH_MR_WPN_EXT_VALUE(3));
        }
        _snprintf_s(want_a,  sizeof want_a,  _TRUNCATE, "snapWeaponFamily = \"%u\";", SH_MR_WPN_EXT_VALUE(1));
        _snprintf_s(want_ia, sizeof want_ia, _TRUNCATE, "weaponFamily = \"%u\";",     SH_MR_WPN_EXT_VALUE(1));
        _snprintf_s(want_b,  sizeof want_b,  _TRUNCATE, "snapWeaponFamily = \"%u\";", SH_MR_WPN_EXT_VALUE(2));
        _snprintf_s(want_ib, sizeof want_ib, _TRUNCATE, "weaponFamily = \"%u\";",     SH_MR_WPN_EXT_VALUE(2));
        _snprintf_s(want_c,  sizeof want_c,  _TRUNCATE, "snapWeaponFamily = \"%u\";", SH_MR_WPN_EXT_VALUE(3));
        _snprintf_s(want_ic, sizeof want_ic, _TRUNCATE, "weaponFamily = \"%u\";",     SH_MR_WPN_EXT_VALUE(3));
        /* All 8 decls are rewritten to their distinct extended IDs (1..3). */
        CHECK(r.nrewrites == 8);
        for (i = 0; i < r.nrewrites; ++i) {
            if (r.rewrites[i].id == 10 && strstr(r.rewrites[i].text, want_a))  saw_a1 = 1;
            if (r.rewrites[i].id == 11 && strstr(r.rewrites[i].text, want_a))  saw_a2 = 1;
            if (r.rewrites[i].id == 12 && strstr(r.rewrites[i].text, want_ia)) saw_ia = 1;
            if (r.rewrites[i].id == 20 && strstr(r.rewrites[i].text, want_b))  saw_b1 = 1;
            if (r.rewrites[i].id == 21 && strstr(r.rewrites[i].text, want_b))  saw_b2 = 1;
            if (r.rewrites[i].id == 22 && strstr(r.rewrites[i].text, want_ib)) saw_ib = 1;
            if (r.rewrites[i].id == 30 && strstr(r.rewrites[i].text, want_c))  saw_c1 = 1;
            if (r.rewrites[i].id == 31 && strstr(r.rewrites[i].text, want_ic)) saw_ic = 1;
        }
        CHECK(saw_a1 && saw_a2 && saw_ia && saw_b1 && saw_b2 && saw_ib && saw_c1 && saw_ic);
        sh_modregistry_result_free(&r);
    }

    /* 3b. 48 custom weapon families across two mods: 48 distinct collision-free extended IDs <= INT_MAX,
     *     never wrapping modulo 15, preserving valid preferred extended IDs and stock isolation (low 16 bits 0). */
    {
        enum { NFAM = 48 };
        char wtexts[NFAM][128], itexts[NFAM][128], wnames[NFAM][64], inames[NFAM][64];
        sh_mr_decl decls[NFAM * 2];
        sh_mr_source srcs[2] = { {0}, {0} };
        sh_mr_result r;
        int i, j, collisions = 0, shared_any = 0, bad_range = 0, low_bits = 0;
        for (i = 0; i < NFAM; ++i) {
            _snprintf_s(wnames[i], sizeof wnames[i], _TRUNCATE, "mods/pack/w_%02d", i);
            _snprintf_s(inames[i], sizeof inames[i], _TRUNCATE, "mods/pack/i_%02d", i);
            if (i == 0) {
                /* Preferred valid extended ID 42 must be preserved verbatim. */
                _snprintf_s(wtexts[i], sizeof wtexts[i], _TRUNCATE,
                            "{\n\tedit = {\n\t\tsnapWeaponFamily = \"%u\";\n\t}\n}\n", SH_MR_WPN_EXT_VALUE(42));
                _snprintf_s(itexts[i], sizeof itexts[i], _TRUNCATE,
                            "{\n\tedit = {\n\t\tweaponFamily = \"%u\";\n\t}\n}\n", SH_MR_WPN_EXT_VALUE(42));
            } else if (i < 20) {
                /* Legacy single-bit values (including duplicates across mods). */
                unsigned leg = 1u << (16 + (i % 15));
                _snprintf_s(wtexts[i], sizeof wtexts[i], _TRUNCATE,
                            "{\n\tedit = {\n\t\tsnapWeaponFamily = \"%u\";\n\t}\n}\n", leg);
                _snprintf_s(itexts[i], sizeof itexts[i], _TRUNCATE,
                            "{\n\tedit = {\n\t\tweaponFamily = \"%u\";\n\t}\n}\n", leg);
            } else {
                _snprintf_s(wtexts[i], sizeof wtexts[i], _TRUNCATE,
                            "{\n\tedit = {\n\t\tsnapWeaponFamily = \"fam_%02d\";\n\t}\n}\n", i);
                _snprintf_s(itexts[i], sizeof itexts[i], _TRUNCATE,
                            "{\n\tedit = {\n\t\tweaponFamily = \"fam_%02d\";\n\t}\n}\n", i);
            }
            decls[i * 2]     = (sh_mr_decl){ wnames[i], wtexts[i], strlen(wtexts[i]), SH_MR_DECL_WEAPON, 100 + i * 2 };
            decls[i * 2 + 1] = (sh_mr_decl){ inames[i], itexts[i], strlen(itexts[i]), SH_MR_DECL_WEAPON_INSP, 100 + i * 2 + 1 };
        }
        /* Split: first 15 families in Mod 1 (all distinct), next 33 in Mod 2 (with legacy collisions against Mod 1). */
        srcs[0].key = "pack0001"; srcs[0].who = "Pack 1"; srcs[0].decls = decls;          srcs[0].ndecls = 15 * 2;
        srcs[1].key = "pack0002"; srcs[1].who = "Pack 2"; srcs[1].decls = decls + 15 * 2; srcs[1].ndecls = (NFAM - 15) * 2;
        CHECK(sh_modregistry_generate_ex(srcs, 2, NULL, 0, NULL, 0, NULL, 0, NULL, 0, &r));
        CHECK(r.nweapon_families == NFAM);
        if (r.nweapon_families == NFAM) {
            int saw_pref_42 = 0;
            for (i = 0; i < r.nweapon_families; ++i) {
                unsigned v = r.weapon_families[i].bit;
                if (v == SH_MR_WPN_EXT_VALUE(42)) saw_pref_42 = 1;
                if (r.weapon_families[i].shared) shared_any++;
                if (!SH_MR_WPN_IS_EXT(v) || v < SH_MR_WPN_EXT_VALUE(SH_MR_WPN_EXT_MIN) ||
                    v > SH_MR_WPN_EXT_VALUE(SH_MR_WPN_EXT_MAX) || v > 2147483647u) bad_range++;
                if ((v & 0xFFFFu) != 0u) low_bits++;
                for (j = i + 1; j < r.nweapon_families; ++j)
                    if (r.weapon_families[j].bit == v) collisions++;
            }
            CHECK(saw_pref_42 == 1);
            CHECK(collisions == 0);
            CHECK(shared_any == 0);
            CHECK(bad_range == 0);
            CHECK(low_bits == 0);
        }
        sh_modregistry_result_free(&r);
    }

    /* 4. End-to-end modserve integration: two admitted weapon mods with colliding snapWeaponFamily = "65536". */
    {
        char root[MAX_PATH], ha[65], hb[65], tx[4096], want_a[64], want_b[64], want_ib[64];
        const char *list[2];
        static const fx fa[] = {
            { "generated/decls/weapon/mods/wpnaaaaa/lance.decl", "weapon", "mods/wpnaaaaa/lance",
              "{\n\tedit = {\n\t\tdisplayName = \"#str_lance\";\n\t\tdescription = \"#str_lance_d\";\n\t\tsnapWeaponFamily = \"65536\";\n\t}\n}\n" },
            { "generated/decls/propitem/mods/wpnaaaaa/lance.decl", "propItem", "mods/wpnaaaaa/lance",
              "{\n\tinherit = \"weapon/coop/base\";\n\tedit = {\n\t\tinventoryDecl = \"mods/wpnaaaaa/lance\";\n\t}\n}\n" },
            { "generated/decls/entitydef/mods/wpnaaaaa/lance_pickup.decl", "entityDef", "mods/wpnaaaaa/lance_pickup",
              "{\n\tinherit = \"coop/pickup/default\";\n\tedit = {\n\t\tuseableComponentDecl = \"mods/wpnaaaaa/lance\";\n\t}\n}\n" },
            { "generated/decls/entitydef/mods/wpnaaaaa/lance_spawner.decl", "entityDef", "mods/wpnaaaaa/lance_spawner",
              "{\n\tclass = \"idSnapMapGameEntity_Spawner\";\n\tedit = {\n\t\tspawnerEntityPair = {\n\t\t\tdisplayName = \"#str_lance\";\n\t\t\tentityStatic = \"mods/wpnaaaaa/lance_pickup\";\n\t\t}\n\t\tuseableComponentDecl = \"mods/wpnaaaaa/lance\";\n\t}\n}\n" },
            { "generated/decls/snapeditorentitydef/mods/wpnaaaaa/lance.decl", "snapEditorEntityDef", "mods/wpnaaaaa/lance",
              "{\n\tinherit = \"weapons/weapon_base\";\n\tedit = {\n\t\tdisplayNameTag = \"#str_lance\";\n\t\tdisplayDescriptionTag = \"#str_lance_d\";\n\t\tentityDef = \"mods/wpnaaaaa/lance_spawner\";\n\t}\n}\n" },
            { "generated/decls/snappropertyinspector_weaponcomponentfromentity/mods/wpnaaaaa/lance_mods.decl",
              "snapPropertyInspector_WeaponComponentFromEntity", "mods/wpnaaaaa/lance_mods",
              "{\n\tedit = {\n\t\tweaponFamily = \"65536\";\n\t}\n}\n" },
        };
        static const fx fb[] = {
            { "generated/decls/weapon/mods/wpnbbbbb/carbine.decl", "weapon", "mods/wpnbbbbb/carbine",
              "{\n\tedit = {\n\t\tdisplayName = \"#str_carbine\";\n\t\tsnapWeaponFamily = \"65536\";\n\t}\n}\n" },
            { "generated/decls/propitem/mods/wpnbbbbb/carbine.decl", "propItem", "mods/wpnbbbbb/carbine",
              "{\n\tinherit = \"weapon/coop/base\";\n\tedit = {\n\t\tinventoryDecl = \"mods/wpnbbbbb/carbine\";\n\t}\n}\n" },
            { "generated/decls/entitydef/mods/wpnbbbbb/carbine_pickup.decl", "entityDef", "mods/wpnbbbbb/carbine_pickup",
              "{\n\tinherit = \"coop/pickup/default\";\n\tedit = {\n\t\tuseableComponentDecl = \"mods/wpnbbbbb/carbine\";\n\t}\n}\n" },
            { "generated/decls/snapeditorentitydef/mods/wpnbbbbb/carbine.decl", "snapEditorEntityDef", "mods/wpnbbbbb/carbine",
              "{\n\tinherit = \"weapons/weapon_base\";\n\tedit = {\n\t\tdisplayNameTag = \"#str_carbine\";\n\t\tentityDef = \"mods/wpnbbbbb/carbine_pickup\";\n\t}\n}\n" },
            { "generated/decls/snappropertyinspector_weaponcomponentfromentity/mods/wpnbbbbb/carbine_mods.decl",
              "snapPropertyInspector_WeaponComponentFromEntity", "mods/wpnbbbbb/carbine_mods",
              "{\n\tedit = {\n\t\tweaponFamily = \"65536\";\n\t}\n}\n" },
        };
        set_ops();
        _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\weapons\\mods", g_top);
        make_mod(root, "a-lance", "wpnaaaaa", 'a', NULL, fa, 6, 0);
        make_mod(root, "b-carbine", "wpnbbbbb", 'b', NULL, fb, 5, 0);
        hash_of('a', ha); hash_of('b', hb);
        sh_modserve_scope_enable(1);
        sh_modmanifest_reset();
        CHECK(sh_modserve_index_build(root) == 2);
        list[0] = ha; list[1] = hb;
        CHECK(sh_modserve_scope_set(list, 2, 1) >= 1);

        /* Both weapon_inspector.decl and weapon_spawner_inspector.decl grew cleanly. */
        CHECK(open_text(REQ_WPN_INSP, tx, sizeof tx) > 0 &&
              strstr(tx, "mods/wpnaaaaa/lance") && strstr(tx, "mods/wpnbbbbb/carbine") && strstr(tx, "num = 3;"));
        CHECK(open_text(REQ_WPN_SPAWN, tx, sizeof tx) > 0 &&
              strstr(tx, "entityStatic = \"mods/wpnaaaaa/lance_pickup\";") &&
              strstr(tx, "entityPinata = \"mods/wpnaaaaa/lance_pickup\";") &&
              strstr(tx, "entityStatic = \"mods/wpnbbbbb/carbine_pickup\";") &&
              strstr(tx, "entityPinata = \"mods/wpnbbbbb/carbine_pickup\";"));

        /* Mod A got extended ID 1; Mod B got extended ID 2 on both weapon and inspector decls. */
        _snprintf_s(want_a,  sizeof want_a,  _TRUNCATE, "snapWeaponFamily = \"%u\";", SH_MR_WPN_EXT_VALUE(1));
        _snprintf_s(want_b,  sizeof want_b,  _TRUNCATE, "snapWeaponFamily = \"%u\";", SH_MR_WPN_EXT_VALUE(2));
        _snprintf_s(want_ib, sizeof want_ib, _TRUNCATE, "weaponFamily = \"%u\";",     SH_MR_WPN_EXT_VALUE(2));
        CHECK(open_text("generated/decls/weapon/mods/wpnaaaaa/lance.decl", tx, sizeof tx) > 0 &&
              strstr(tx, want_a));
        CHECK(open_text("generated/decls/weapon/mods/wpnbbbbb/carbine.decl", tx, sizeof tx) > 0 &&
              strstr(tx, want_b));
        CHECK(open_text("generated/decls/snappropertyinspector_weaponcomponentfromentity/mods/wpnbbbbb/carbine_mods.decl", tx, sizeof tx) > 0 &&
              strstr(tx, want_ib));

        CHECK(sh_modserve_scope_set(NULL, 0, 0) >= 0);
        sh_modmanifest_reset();
        sh_modserve_scope_enable(0);
        sh_mb_set_stock_ops(NULL);
    }
}

static void test_universal_ammo_composition(void)
{
    printf("-- universal ammo composition (propUniversalAmmo)\n");

    /* 1. Generic pool inference from clipType / parent hints. */
    CHECK(sh_modregistry_ammo_pool_from_hint("AMMOCLIP_SHOTGUN") == SH_MR_AMMO_POOL_SHELL);
    CHECK(sh_modregistry_ammo_pool_from_hint("combat_shotgun_mp_pop_rockets") == SH_MR_AMMO_POOL_SHELL);
    CHECK(sh_modregistry_ammo_pool_from_hint("AMMOCLIP_BULLET") == SH_MR_AMMO_POOL_BULLET);
    CHECK(sh_modregistry_ammo_pool_from_hint("AMMOCLIP_PISTOL_REG12") == SH_MR_AMMO_POOL_BULLET);
    CHECK(sh_modregistry_ammo_pool_from_hint("AMMOCLIP_MG_REG40") == SH_MR_AMMO_POOL_BULLET);
    CHECK(sh_modregistry_ammo_pool_from_hint("AMMOCLIP_CELL") == SH_MR_AMMO_POOL_CELL);
    CHECK(sh_modregistry_ammo_pool_from_hint("AMMOCLIP_PLASMA_RIFLE") == SH_MR_AMMO_POOL_CELL);
    CHECK(sh_modregistry_ammo_pool_from_hint("AMMOCLIP_ROCKET") == SH_MR_AMMO_POOL_ROCKET);
    CHECK(sh_modregistry_ammo_pool_from_hint("AMMOCLIP_FUEL") == SH_MR_AMMO_POOL_FUEL);
    CHECK(sh_modregistry_ammo_pool_from_hint("AMMOCLIP_CHAINSAW") == SH_MR_AMMO_POOL_FUEL);
    CHECK(sh_modregistry_ammo_pool_from_hint("AMMOCLIP_BFG") == SH_MR_AMMO_POOL_BFG);

    /* 2. Pure sh_modregistry_append_universal_ammo edge cases:
     *    - ammopickup_single has no local num= (must insert num=2)
     *    - ammopickup_bfg has num=1 and no item[] (must append item[1] and raise num=2)
     *    - duplicate and existing stock ammoType entries are skipped */
    {
        sh_mr_ammo_item add[3] = {
            { "ammo/player/coop/loadout/bfg_mp_base", 1, 0 },
            { "mods/wpna/ammo/custom_bfg", 1, 0 },
            { "mods/wpna/ammo/custom_bfg", 1, 0 },
        };
        size_t len = 0;
        char *s = sh_modregistry_append_universal_ammo(STOCK_AMMO_SINGLE, strlen(STOCK_AMMO_SINGLE), add, 3, &len);
        char *b = sh_modregistry_append_universal_ammo(STOCK_AMMO_BFG, strlen(STOCK_AMMO_BFG), add + 1, 2, &len);
        CHECK(s != NULL);
        if (s) {
            CHECK(strstr(s, "num = 2;") != NULL);
            CHECK(strstr(s, "item[1] = {") != NULL);
            CHECK(count_of(s, "mods/wpna/ammo/custom_bfg") == 1);
            CHECK(count_of(s, "ammo/player/coop/loadout/bfg_mp_base") == 1);
            free(s);
        }
        CHECK(b != NULL);
        if (b) {
            CHECK(strstr(b, "num = 2;") != NULL);
            CHECK(strstr(b, "item[1] = {") != NULL);
            CHECK(strstr(b, "item[0] = {") == NULL); /* preserves inherited item[0] */
            CHECK(count_of(b, "mods/wpna/ammo/custom_bfg") == 1);
            free(b);
        }
    }

    /* 3. Full sh_modregistry_generate_ex across all 12 tables with shell + cell weapons,
     *    dedup across variants, editor_only exclusion, and vanilla preservation. */
    {
        static const char W_SHELL_1[] =
            "{\n\tedit = {\n\t\tinitialAmmoDecl = \"mods/aaa/ammo/scatter\";\n"
            "\t\tvalidAmmoClips = {\n\t\t\tnum = 2;\n"
            "\t\t\titem[0] = {\n\t\t\t\tvalidAmmoDecl = \"mods/aaa/ammo/scatter\";\n"
            "\t\t\t\tclipType = \"AMMOCLIP_SHOTGUN\";\n\t\t\t\tclipSize = 20;\n\t\t\t}\n"
            "\t\t\titem[1] = {\n\t\t\t\tvalidAmmoDecl = \"mods/aaa/ammo/scatter_alt\";\n"
            "\t\t\t\tclipType = \"AMMOCLIP_SHOTGUN\";\n\t\t\t\tclipSize = 20;\n\t\t\t}\n"
            "\t\t}\n\t}\n}\n";
        static const char W_SHELL_2[] =
            "{\n\tedit = {\n\t\tinitialAmmoDecl = \"mods/aaa/ammo/scatter\";\n"
            "\t\tvalidAmmoClips = {\n\t\t\tnum = 1;\n"
            "\t\t\titem[0] = {\n\t\t\t\tvalidAmmoDecl = \"mods/aaa/ammo/scatter\";\n"
            "\t\t\t\tclipType = \"AMMOCLIP_SHOTGUN\";\n\t\t\t}\n"
            "\t\t}\n\t}\n}\n";
        static const char A_SHELL[] =
            "{\n\tinherit = \"ammo/zion/base/12gauge\";\n\tedit = {\n\t\tmaxCount = 20;\n\t}\n}\n";
        static const char W_CELL[] =
            "{\n\tedit = {\n\t\tinitialAmmoDecl = \"mods/bbb/ammo/arc\";\n"
            "\t\tvalidAmmoClips = {\n\t\t\tnum = 1;\n"
            "\t\t\titem[0] = {\n\t\t\t\tvalidAmmoDecl = \"mods/bbb/ammo/arc\";\n"
            "\t\t\t\tclipType = \"AMMOCLIP_PLASMA_RIFLE\";\n\t\t\t\tclipSize = 120;\n\t\t\t}\n"
            "\t\t}\n\t}\n}\n";
        static const char W_EDONLY[] =
            "{\n\tedit = {\n\t\tinitialAmmoDecl = \"mods/ccc/ammo/undeclared\";\n"
            "\t\tvalidAmmoClips = {\n\t\t\tnum = 1;\n"
            "\t\t\titem[0] = {\n\t\t\t\tvalidAmmoDecl = \"mods/ccc/ammo/undeclared\";\n"
            "\t\t\t\tclipType = \"AMMOCLIP_ROCKET\";\n\t\t\t}\n"
            "\t\t}\n\t}\n}\n";
        sh_mr_decl da[4] = {
            { "mods/aaa/weapon/v1", W_SHELL_1, sizeof W_SHELL_1 - 1, SH_MR_DECL_WEAPON, 1 },
            { "mods/aaa/weapon/v2", W_SHELL_2, sizeof W_SHELL_2 - 1, SH_MR_DECL_WEAPON, 2 },
            { "mods/aaa/ammo/scatter", A_SHELL, sizeof A_SHELL - 1, SH_MR_DECL_AMMO, 3 },
            { "mods/aaa/weapon/ai/imp/fireball", W_EDONLY, sizeof W_EDONLY - 1, SH_MR_DECL_WEAPON, 6 },
        };
        sh_mr_decl db[1] = {
            { "mods/bbb/weapon/arc", W_CELL, sizeof W_CELL - 1, SH_MR_DECL_WEAPON, 4 },
        };
        sh_mr_decl dc[1] = {
            { "mods/ccc/weapon/ro", W_EDONLY, sizeof W_EDONLY - 1, SH_MR_DECL_WEAPON, 5 },
        };
        sh_mr_source srcs[3] = { {0}, {0}, {0} };
        sh_mr_target tg[SH_MR_UNIVERSAL_AMMO_COUNT];
        sh_mr_result r;
        int i;
        for (i = 0; i < SH_MR_UNIVERSAL_AMMO_COUNT; ++i) {
            const char *st = stock_text(SH_MR_UNIVERSAL_AMMO_TABLES[i]);
            tg[i].request = SH_MR_UNIVERSAL_AMMO_TABLES[i];
            tg[i].text = st;
            tg[i].len = st ? strlen(st) : 0;
        }
        srcs[0].key = "aaaaaaaa"; srcs[0].who = "ShellMod"; srcs[0].decls = da; srcs[0].ndecls = 4;
        srcs[1].key = "bbbbbbbb"; srcs[1].who = "CellMod";  srcs[1].decls = db; srcs[1].ndecls = 1;
        srcs[2].key = "cccccccc"; srcs[2].who = "EdOnly";   srcs[2].decls = dc; srcs[2].ndecls = 1;
        srcs[2].editor_only = 1;

        CHECK(sh_modregistry_generate_ex(srcs, 3, tg, SH_MR_UNIVERSAL_AMMO_COUNT, NULL, 0, NULL, 0, NULL, 0, &r));
        /* small (0), med (1), single (2): both scatter (deduped) & arc; NOT scatter_alt or undeclared */
        CHECK(r.text[0] && count_of(r.text[0], "mods/aaa/ammo/scatter") == 1 &&
              strstr(r.text[0], "count = 5;") && strstr(r.text[0], "mods/bbb/ammo/arc") &&
              strstr(r.text[0], "count = 30;") && !strstr(r.text[0], "scatter_alt") &&
              !strstr(r.text[0], "undeclared"));
        CHECK(r.text[1] && strstr(r.text[1], "mods/aaa/ammo/scatter") && strstr(r.text[1], "count = 10;") &&
              strstr(r.text[1], "mods/bbb/ammo/arc") && strstr(r.text[1], "count = 60;"));
        CHECK(r.text[2] && strstr(r.text[2], "num = 3;") &&
              strstr(r.text[2], "mods/aaa/ammo/scatter") && strstr(r.text[2], "mods/bbb/ammo/arc"));
        /* shell (3), shell_10 (4): scatter only */
        CHECK(r.text[3] && strstr(r.text[3], "mods/aaa/ammo/scatter") && !strstr(r.text[3], "mods/bbb/ammo/arc"));
        CHECK(r.text[4] && strstr(r.text[4], "mods/aaa/ammo/scatter") && strstr(r.text[4], "count = 10;"));
        /* bullet (5), bullet_20 (6): untouched (NULL) */
        CHECK(!r.text[5] && !r.text[6]);
        /* cell (7), cell_30 (8): arc only */
        CHECK(r.text[7] && strstr(r.text[7], "mods/bbb/ammo/arc") && !strstr(r.text[7], "mods/aaa/ammo/scatter"));
        CHECK(r.text[8] && strstr(r.text[8], "mods/bbb/ammo/arc") && strstr(r.text[8], "count = 30;"));
        /* rocket (9), fuel (10), bfg (11): untouched (NULL) */
        CHECK(!r.text[9] && !r.text[10] && !r.text[11]);
        sh_modregistry_result_free(&r);

        /* A demon-only placement leaves every player pickup intact. */
        srcs[0].decls = da + 3;
        srcs[0].ndecls = 1;
        CHECK(sh_modregistry_generate_ex(srcs, 1, tg, SH_MR_UNIVERSAL_AMMO_COUNT, NULL, 0, NULL, 0, NULL, 0, &r));
        for (i = 0; i < SH_MR_UNIVERSAL_AMMO_COUNT; ++i) CHECK(!r.text[i]);
        sh_modregistry_result_free(&r);

        /* Vanilla stays vanilla when no weapon mods are active */
        CHECK(sh_modregistry_generate_ex(NULL, 0, tg, SH_MR_UNIVERSAL_AMMO_COUNT, NULL, 0, NULL, 0, NULL, 0, &r));
        for (i = 0; i < SH_MR_UNIVERSAL_AMMO_COUNT; ++i) CHECK(!r.text[i]);
        sh_modregistry_result_free(&r);
    }

    /* 4. End-to-end modserve integration: active weapon mod serves composed propUniversalAmmo;
     *    vanilla map serves none (falls back to stock). */
    {
        char root[MAX_PATH], ha[65], tx[4096];
        const char *list[1];
        static const fx fa[] = {
            { "generated/decls/ammo/mods/ammoaaaa/buck.decl", "ammo", "mods/ammoaaaa/buck",
              "{\n\tinherit = \"ammo/zion/base/12gauge\";\n\tedit = {\n\t\tmaxCount = 24;\n\t}\n}\n" },
            { "generated/decls/weapon/mods/ammoaaaa/boom.decl", "weapon", "mods/ammoaaaa/boom",
              "{\n\tedit = {\n\t\tinitialAmmoDecl = \"mods/ammoaaaa/buck\";\n"
              "\t\tvalidAmmoClips = {\n\t\t\tnum = 1;\n"
              "\t\t\titem[0] = {\n\t\t\t\tvalidAmmoDecl = \"mods/ammoaaaa/buck\";\n"
              "\t\t\t\tclipType = \"AMMOCLIP_SHOTGUN\";\n\t\t\t\tclipSize = 24;\n\t\t\t}\n"
              "\t\t}\n\t}\n}\n" },
        };
        set_ops();
        _snprintf_s(root, sizeof root, _TRUNCATE, "%s\\univammo\\mods", g_top);
        make_mod(root, "boom-mod", "ammoaaaa", 'a', NULL, fa, 2, 0);
        hash_of('a', ha);
        sh_modserve_scope_enable(1);
        sh_modmanifest_reset();
        CHECK(sh_modserve_index_build(root) == 1);

        /* Vanilla map (empty scope): no propUniversalAmmo file served */
        CHECK(sh_modserve_scope_set(NULL, 0, 1) >= 0);
        CHECK(open_text(SH_MR_UNIVERSAL_AMMO_TABLES[0], tx, sizeof tx) == 0);
        CHECK(open_text(SH_MR_UNIVERSAL_AMMO_TABLES[3], tx, sizeof tx) == 0);

        /* Declared weapon mod: small/med/single/shell/shell_10 composed; cell/bullet untouched */
        list[0] = ha;
        CHECK(sh_modserve_scope_set(list, 1, 1) >= 1);
        CHECK(open_text(SH_MR_UNIVERSAL_AMMO_TABLES[0], tx, sizeof tx) > 0 &&
              strstr(tx, "mods/ammoaaaa/buck") && strstr(tx, "count = 6;"));
        CHECK(open_text(SH_MR_UNIVERSAL_AMMO_TABLES[1], tx, sizeof tx) > 0 &&
              strstr(tx, "mods/ammoaaaa/buck") && strstr(tx, "count = 12;"));
        CHECK(open_text(SH_MR_UNIVERSAL_AMMO_TABLES[2], tx, sizeof tx) > 0 &&
              strstr(tx, "num = 2;") && strstr(tx, "mods/ammoaaaa/buck"));
        CHECK(open_text(SH_MR_UNIVERSAL_AMMO_TABLES[3], tx, sizeof tx) > 0 &&
              strstr(tx, "mods/ammoaaaa/buck"));
        CHECK(open_text(SH_MR_UNIVERSAL_AMMO_TABLES[4], tx, sizeof tx) > 0 &&
              strstr(tx, "mods/ammoaaaa/buck") && strstr(tx, "count = 10;"));
        CHECK(open_text(SH_MR_UNIVERSAL_AMMO_TABLES[7], tx, sizeof tx) == 0);

        CHECK(sh_modserve_scope_set(NULL, 0, 0) >= 0);
        sh_modmanifest_reset();
        sh_modserve_scope_enable(0);
        sh_mb_set_stock_ops(NULL);
    }
}

static void test_spawn_choices(void)
{
    const char stock[] = "{ edit = { useStringCount = true; localizedEnumStrings = { num = 1; "
                         "item[0] = { enumString = \"#stock\"; } } } }";
    const char custom[] = "{ edit = { useStringCount = false; localizedEnumStrings = { num = 2; "
                          "item[0] = { enumString = \"#stock\"; } "
                          "item[1] = { enumString = \"#mod_wait\"; enumDescString = \"#mod_wait_desc\"; } } } }";
    sh_mr_decl decl = { "mods/abcd1234/spawn_behaviors/melee", custom, sizeof custom - 1, SH_MR_DECL_SPAWN_INSP };
    sh_mr_source mods[2] = {0};
    sh_mr_target targets[] = { { SH_MR_SPAWN_MELEE, stock, sizeof stock - 1 },
                               { SH_MR_SPAWN_RANGED, stock, sizeof stock - 1 } };
    sh_mr_result r = {0};
    mods[0].key = "abcd1234";
    mods[1].key = "othermod";
    mods[0].decls = mods[1].decls = &decl;
    mods[0].ndecls = mods[1].ndecls = 1;
    mods[0].editor_only = mods[1].editor_only = 1;
    CHECK(!sh_modregistry_spawn_picker("unrelated/spawn_behaviors/melee"));
    CHECK(!strcmp(sh_modregistry_spawn_picker("mods/test/spawn_behaviors/ranged"), SH_MR_SPAWN_RANGED));
    CHECK(sh_modregistry_generate(mods, 2, targets, 2, NULL, 0, NULL, 0, &r));
    CHECK(r.text && r.text[0] && strstr(r.text[0], "num = 2;") && strstr(r.text[0], "item[1]") &&
          strstr(r.text[0], "#mod_wait_desc") && strstr(r.text[0], "useStringCount = true;"));
    CHECK(r.text && !r.text[1] && !r.nclashes && !r.used[0][0] && !r.used[0][1]);
    sh_modregistry_result_free(&r);
}

#include "enemy_registry_test.inc"

int main(int argc, char **argv)
{
    char tmp[MAX_PATH];
    (void)argc; (void)argv;
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("modregistry_test\n");
    GetTempPathA(sizeof tmp, tmp);
    _snprintf_s(g_top, sizeof g_top, _TRUNCATE, "%ssmp-modregistry-%lu", tmp, GetCurrentProcessId());
    mkdirs(g_top);
    test_text();
    test_contract();
    test_pins_and_flags();
    test_enemy_registry();
    test_enemy_manual();
    test_body_clip_count();
    test_generation();
    test_rule_only_view();
    test_large_pack();
    test_pins_kept_absent();
    test_spawn_choices();
    test_weapon_inspectors_and_families();
    test_universal_ammo_composition();
    test_map_add_remove();
    test_leftovers();
    printf("%s -- %d checks, %d failed\n", g_failed ? "FAILED" : "ok", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
