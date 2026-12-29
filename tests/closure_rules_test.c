/* closure_rules_test.c -- what a script's calls give a build and a closure (modbundle.h SH_MB_SCRIPT_ASSET,
 * SH_MB_SCRIPT_USES; modunit.h), the sound rules that let a unit carry a bank without its other sounds
 * (modbundle.h), why each file of a mod travels (sh_unit_reasons), and a speech decl baked at build
 * (sh_mb_set_speech_baker).
 *
 *   closure_rules_test.exe
 */
#include "heap_out.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "modauthor.h"
#include "modbundle.h"
#include "modlook.h"
#include "modunit.h"
#include "mod_test_util.h"

#define SALT "pk7salt1"

static int failures;
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); failures++; } } while (0)

void backend_log(const char *message) { (void)message; }

/* The game holds every name outside mods/, except a name with "s3_" in it: of those only the ones listed. */
static int game_exists(void *ctx, const char *request)
{
    static const char *const held[] = {
        "generated/decls/entitydef/campaign/s3_boss.decl", "generated/decls/fx/fx/s3_boom.decl",
        "generated/decls/damage/s3_claw.decl", "generated/decls/weapon/weapon/player/s3_cannon.decl",
        "maps/game/sp/intro/intro/s3_mega.decl", NULL };
    int i;
    (void)ctx;
    if (strstr(request, "mods/")) return 0;
    if (!strstr(request, "s3_")) return 1;
    for (i = 0; held[i]; i++) if (!strcmp(request, held[i])) return 1;
    return 0;
}

static const sh_mb_resolver g_game = { game_exists, NULL };

static int game_where(void *ctx, const char *request, char sha[SH_MB_HASH_HEX + 1], char *source, size_t cap)
{
    (void)ctx;
    if (!game_exists(NULL, request)) return 0;
    memset(sha, 'a', SH_MB_HASH_HEX);
    sha[SH_MB_HASH_HEX] = 0;
    strcpy_s(source, cap, "snap_gameresources");
    return 1;
}

static int script_ok(const char *file, int entry, const char *text, size_t len, int *line, char **what, char **todo)
{
    (void)file; (void)entry; (void)text; (void)len; (void)line; (void)what; (void)todo;
    return 1;
}

/* DOOM's event play_s3_alarm is in a bank SnapMap skips. */
static int bank_need(const char *decl_name, char *bank, size_t cap)
{
    if (strcmp(decl_name, "play_s3_alarm")) return 0;
    strcpy_s(bank, cap, "doom_alarms_sp");
    return 1;
}

static void put_bytes(const char *folder, const char *rel, const void *bytes, size_t len)
{
    char path[MAX_PATH * 2];
    FILE *f = NULL;
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\%s", folder, rel);
    mt_mkdirs_for(path);
    if (fopen_s(&f, path, "wb") || !f) { failures++; return; }
    fwrite(bytes, 1, len, f);
    fclose(f);
}

/* A version 113 bank: BKHD, then a HIRC of one Event per name, its id the FNV-1 of the name and its body one
 * action id (`action` + its index). */
static void put_bank(const char *folder, const char *rel, const char *const *events, size_t n, uint32_t action)
{
    unsigned char bytes[1024];
    uint32_t v;
    size_t at = 0, i;
    memcpy(bytes, "BKHD", 4); v = 8; memcpy(bytes + 4, &v, 4); v = 0x71; memcpy(bytes + 8, &v, 4); v = 0; memcpy(bytes + 12, &v, 4);
    at = 16;
    memcpy(bytes + at, "HIRC", 4); v = (uint32_t)(4 + n * 14); memcpy(bytes + at + 4, &v, 4);
    v = (uint32_t)n; memcpy(bytes + at + 8, &v, 4);
    at += 12;
    for (i = 0; i < n; i++) {
        bytes[at] = 4;
        v = 9; memcpy(bytes + at + 1, &v, 4);
        v = sh_mb_fnv1_lower(events[i], strlen(events[i])); memcpy(bytes + at + 5, &v, 4);
        bytes[at + 9] = 1;
        v = action + (uint32_t)i; memcpy(bytes + at + 10, &v, 4);
        at += 14;
    }
    put_bytes(folder, rel, bytes, at);
}

/* One object: an entityDef naming a model, the model naming a material, the material an image, and a Toybox row. */
static void add_object(const char *folder, const char *n)
{
    char rel[MAX_PATH], text[1024], spell[160];
    unsigned char blob[300];
    size_t sl;
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "entities\\%s.decl", n);
    _snprintf_s(text, sizeof text, _TRUNCATE,
                "{\n\tinherit = \"snapmaps/props/crate\";\n\tedit = {\n\t\trenderModelInfo = {\n"
                "\t\t\tmodel = \"mods/" SALT "/models/%s.lwo\";\n\t\t}\n\t}\n}\n", n);
    mt_write(folder, rel, text);
    _snprintf_s(spell, sizeof spell, _TRUNCATE, "mods/" SALT "/%s_skin", n);
    sl = strlen(spell);
    memset(blob, 7, sizeof blob);
    blob[100] = 0;
    memcpy(blob + 101, spell, sl);
    blob[101 + sl] = 0;
    blob[0] = (unsigned char)n[0];
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "meshes\\models\\%s.bmodel", n);
    put_bytes(folder, rel, blob, sizeof blob);
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "materials\\%s_skin.decl", n);
    _snprintf_s(text, sizeof text, _TRUNCATE, "{\ndiffusemap\t\"mods/" SALT "/%s_d.tga\"\n}\n", n);
    mt_write(folder, rel, text);
    memset(blob, 9, sizeof blob);
    blob[0] = (unsigned char)n[0];
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "images\\%s_d.bimage", n);
    put_bytes(folder, rel, blob, 200);
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "decls\\snapeditorentitydef\\%s_row.decl", n);
    _snprintf_s(text, sizeof text, _TRUNCATE,
                "{\n\tinherit = \"action/door/open\";\n\tedit = {\n\t\tentityDef = \"mods/" SALT "/%s\";\n\t}\n}\n", n);
    mt_write(folder, rel, text);
}

static int build_any(const char *folder, sh_mb_bundle *b)
{
    memset(b, 0, sizeof *b);
    return sh_mb_build(folder, SALT, &g_game, b) && !b->errors;
}

static int build(const char *folder, sh_mb_bundle *b)
{
    if (build_any(folder, b)) return 1;
    fprintf(stderr, "build of %s: %s\n", folder, sh_mb_first_cause(b) ? sh_mb_first_cause(b) : "(no cause)");
    failures++;
    return 0;
}

static const sh_mb_file *file_of(const sh_mb_bundle *b, const char *path)
{
    size_t i;
    for (i = 0; i < b->file_count; i++) if (!_stricmp(b->files[i].path, path)) return &b->files[i];
    return NULL;
}

static int needs(const sh_mb_file *f, const char *type, const char *name)
{
    size_t k;
    for (k = 0; f && k < f->need_count; k++) if (!strcmp(f->needs[k].type, type) && !strcmp(f->needs[k].name, name)) return 1;
    return 0;
}

static int warned(const sh_mb_bundle *b, const char *part)
{
    size_t i;
    for (i = 0; i < b->warning_list_count; i++) if (strstr(b->warning_list[i], part)) return 1;
    return 0;
}

static int unit(const sh_mb_bundle *b, const char *folder, const char *name, sh_unit *u)
{
    sh_unit_env env;
    char *why = NULL;
    int ok;
    memset(&env, 0, sizeof env);
    env.game = game_where;
    ok = sh_unit_of(b, folder, name, &env, u, &why);
    if (!ok) fprintf(stderr, "unit %s: %s\n", name, why ? why : "(no reason)");
    free(why);
    return ok;
}

/* 1 kept, 0 not kept, -1 no such file (reported). */
static int kept(const sh_mb_bundle *b, const sh_unit *u, const char *path)
{
    size_t i;
    for (i = 0; i < b->file_count; i++)
        if (!_stricmp(b->files[i].path, path)) return u->keep && u->keep[i] ? 1 : 0;
    fprintf(stderr, "no file %s in the build\n", path);
    failures++;
    return -1;
}

/* ------------------------------------------------------------- the scan */

static char g_scan[4096];
static void scan_cb(void *context, int what, const char *event, const char *name, size_t len, int line)
{
    char one[300];
    int kind = what & 0xff;
    (void)context;
    if (kind != SH_MB_SCRIPT_ASSET && kind != SH_MB_SCRIPT_USES && kind != SH_MB_SCRIPT_HOOK) return;
    _snprintf_s(one, sizeof one, _TRUNCATE, "%d:%s%s%s%s:%.*s|", line,
                kind == SH_MB_SCRIPT_USES ? "uses" : kind == SH_MB_SCRIPT_HOOK ? "hook " : "", kind == SH_MB_SCRIPT_USES ? "" : event,
                (what & SH_MB_SCRIPT_NATIVE) ? "!" : "", (what & SH_MB_SCRIPT_DYNAMIC) ? "?" : "", name ? (int)len : 0,
                name ? name : "");
    strncat_s(g_scan, sizeof g_scan, one, _TRUNCATE);
}

static void test_scan(void)
{
    static const char text[] =
        "api = 1 -- entity.spawn(\"c1\") uses(\"c2\")\n"                                             /* 1 */
        "local s = \"sound(e, 'in a string')\" --[[ native(\"c3\") ]]\n"                      /* 2 */
        "entity.spawn(\"gib\", pos) entity.spawn(native(\"campaign/boss\"), pos) entity.spawn(name, pos)\n"        /* 3 */
        "play_effect(\"fx/sparks\", at) play_effect(self, \"FX_HIT\")\n"                      /* 4 */
        "self:play_sound(\"crate/creak\", \"voice\") self:play_sound(native(\"play_alarm\")) self:play_sound(pick())\n"  /* 5 */
        "decl(\"damage\", \"claw\") decl(\"fx\", native(\"fx/boom\")) decl(kind, \"x\") decl(\"damage\")\n"  /* 6 */
        "audio.post_event(\"play_boom\", obj) audio.play_wav('hit.wav', { volume = 1 })\n"   /* 7 */
        "audio.play_speech [[lines/hello]] audio.stop_all()\n"                                /* 8 */
        "local E = require(\"enemy\") local W = require \"weapon\" local other = require(\"fsm\")\n"   /* 9 */
        "E.bind(\"ai/imp\", {}) W.register(\"weapon/player/blade\", spec) other.bind(\"no\") enemy.bind(\"no\")\n"  /* 10 */
        "uses(\"effects/boss_\") uses(prefix) uses \"sounds/\"\n"                             /* 11 */
        "self:sound(\"method\") x.spawn(\"field\") t.audio.play_wav(\"field\")\n"             /* 12 */
        "local n = native(\"fx/later\") after(1, function() local a, b = 1, 2 end)\n"         /* 13 */
        "pick(function() return a, b end):play_sound(\"second\")\n"                               /* 14 */
        "on.camera(function() end) on.weapon_fire(f) on.map_start(f) on.spawn(\"ai/imp\", f)\n"    /* 15 */
        "s:set_sound(\"chime\") audio.play_at(\"bell\",pos) audio.play_ai_sound(\"all\",pick(a,b),native(\"alert\"))\n"
        "audio.event_info(\"play_hello\") audio.event_action(\"play_bell\",\"stop\")\n";
    static const char want[] =
        "3:spawn:gib|3:spawn!:campaign/boss|3:spawn?:|4:play_effect:fx/sparks|4:play_effect?:|"
        "5:sound:crate/creak|5:sound!:play_alarm|5:sound?:|"
        "6:decl damage:claw|6:decl fx!:fx/boom|6:decl:x|"
        "7:audio.post_event:play_boom|7:audio.play_wav:hit.wav|8:audio.play_speech:lines/hello|"
        "10:enemy.bind:ai/imp|10:weapon.register:weapon/player/blade|10:enemy.bind:no|"   /* a library's bind binds an entity */
        "11:uses:effects/boss_|11:uses?:|11:uses:sounds/|"
        "13:native!:fx/later|14:sound:second|15:hook camera:|15:hook weapon_fire:|"
        "16:sound:chime|16:sound:bell|16:sound!:alert|17:audio.post_event:play_hello|17:audio.post_event:play_bell|";
    printf("-- the static pass: the calls that take an asset's name, uses() and the engine's hooks\n");
    g_scan[0] = 0;
    sh_mb_script_scan(text, sizeof text - 1, scan_cb, NULL);
    CHECK(!strcmp(g_scan, want));
    if (strcmp(g_scan, want)) fprintf(stderr, "  got  %s\n  want %s\n", g_scan, want);
    static const char kit_text[] =
        "local e = require('enemy')\n"
        "e.ground_class({tick=function(x) if x then f(')') end end}):bind('guard')\n"
        "local w=require('weapon')\n"
        "w.class { reload=true }:bind('pistol')\n"
        "require('world').register_module('hall', {})\n"
        "local other=require('helper'); other.ground_class({}):bind('no')\n"
        "local w = {}; w.class({}):bind('no')\n"
        "function f(e) e.ground_class({}):bind('no') end\n"
        "local m=require('world'); m = fake; m.register_module('no',{})\n"
        "require('enemy').flight_class({}):bind(prefix .. 'one')\n"
        "-- w.class({}):bind('no')\n";
    g_scan[0] = 0;
    sh_mb_script_scan(kit_text, sizeof kit_text - 1, scan_cb, NULL);
    CHECK(!strcmp(g_scan,"2:enemy.class:guard|4:weapon.class:pistol|5:world.register_module:hall|10:enemy.class?:|"));

}

/* ---------------------------------------------- what a build takes from them */

static void test_build_feed(const char *top)
{
    char folder[MAX_PATH * 2];
    sh_mb_bundle b;
    const sh_mb_file *f;
    printf("-- a build: DOOM's decls a script names are its needs, its events ask for DOOM's banks\n");
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\feed", top);
    mt_write(folder, "mod.json", "{\"name\":\"Feed\"}");
    add_object(folder, "crate");
    mt_write(folder, "scripts\\crate.lua",
             "api = 1\n"
             "local W = require(\"weapon\")\n"
             "on.spawn(\"crate\", function(e)\n"
             "  entity.spawn(native(\"campaign/s3_boss\"), e:origin())\n"
             "  entity.spawn(native(\"campaign/s3_missing\"), e:origin())\n"
             "  local fx = native(\"fx/s3_boom\")\n"
             "  local mega = native(\"maps/game/sp/intro/intro/s3_mega.decl\")\n"
             "  decl(\"damage\", native(\"s3_claw\"))\n"
             "  e:play_sound(native(\"play_s3_alarm\"))\n"
             "  audio.post_event(\"play_s3_alarm\")\n"
             "  uses(e.prefix)\n"
             "end)\n"
             "W.register(\"weapon/player/s3_cannon\", {})\n"
             "on.camera(function() end)\non.weapon_fire(function() end)\non.hud_paint(function() end)\n");
    if (!build(folder, &b)) { sh_mb_free(&b); return; }
    f = file_of(&b, "scripts/crate.lua");
    CHECK(f != NULL);
    CHECK(needs(f, "entityDef", "campaign/s3_boss"));
    CHECK(!needs(f, "entityDef", "campaign/s3_missing"));             /* a name DOOM lacks is the runtime's to refuse */
    CHECK(needs(f, "fx", "fx/s3_boom") && needs(f, "material", "maps/game/sp/intro/intro/s3_mega.decl") &&
          f && f->need_count == 5);                                   /* with no type given: the type DOOM has it under */
    CHECK(needs(f, "damage", "s3_claw") && needs(f, "weapon", "weapon/player/s3_cannon"));
    CHECK(b.registries && strstr(b.registries, "\"banks\":[\"doom_alarms_sp\"]"));
    CHECK(b.scripts && strstr(b.scripts, "\"hooks\":[\"camera\",\"hud_paint\",\"weapon_fire\"]"));
    CHECK(warned(&b, "scripts\\crate.lua line 11: uses() does nothing here"));
    sh_mb_free(&b);
}

/* ------------------------------------------------- what a closure reaches */

static void write_sounds_pack(const char *folder)
{
    static const char *const fx_events[] = { "play_creak", "play_other", "play_boom" };
    static const char *const extra_events[] = { "play_unused" };
    static const char sound_decl[] = "{\n\tinherit = \"default\";\n\tedit = {\n\t}\n}\n";
    mt_write(folder, "mod.json", "{\"name\":\"Sounds\"}");
    add_object(folder, "crate");
    add_object(folder, "barrel");
    mt_write(folder, "sounds\\crate\\creak.decl", sound_decl);
    mt_write(folder, "sounds\\other.decl", sound_decl);
    put_bank(folder, "sounds\\fx.bnk", fx_events, 3, 100);
    put_bank(folder, "sounds\\extra.bnk", extra_events, 1, 200);
    put_bytes(folder, "sounds\\hit.wav", "RIFFhit-", 8);
    put_bytes(folder, "audio\\lines\\hello.wav", "RIFFhello-", 10);
    put_bytes(folder, "audio\\lines\\bye.wav", "RIFFbye-", 8);
    mt_write(folder, "materials\\loose_a.decl", "{\n}\n");
    mt_write(folder, "materials\\loose_b.decl", "{\n}\n");
    mt_write(folder, "materials\\other_a.decl", "{\n}\n");
    mt_write(folder, "entities\\gib.decl", "{\n\tinherit = \"snapmaps/props/crate\";\n\tedit = {\n\t}\n}\n");
    mt_write(folder, "decls\\damage\\claw.decl", "{\n}\n");
}

static void test_closure(const char *top)
{
    char folder[MAX_PATH * 2];
    sh_mb_bundle b;
    sh_unit u;
    printf("-- a closure: a script reaches what its calls name, and a bank comes without its other sounds\n");
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\closure", top);
    write_sounds_pack(folder);
    mt_write(folder, "scripts\\crate.lua",
             "api = 1\n"
             "on.spawn(\"crate\", function(e)\n"
             "  e:play_sound(\"crate/creak\")\n"
             "  audio.play_wav(\"hit.wav\")\n"
             "  audio.play_speech(\"lines/hello\")\n"
             "  uses(\"materials/loose_\")\n"
             "  local prefix = \"materials/other_\"\n"                /* a prefix in a string reaches nothing by itself */
             "  entity.spawn(\"gib\", e:origin())\n"
             "  decl(\"damage\", \"claw\")\n"
             "end)\n");
    mt_write(folder, "scripts\\barrel.lua",
             "api = 1\non.spawn(\"barrel\", function(e) audio.post_event(\"play_boom\") end)\n");
    if (!build(folder, &b)) { sh_mb_free(&b); return; }
    CHECK(!warned(&b, "plays the event") && !warned(&b, "each hold an event"));   /* every sound has its event */
    /* The bank reader traces both an indirect sound and a directly posted
     * event, without selecting an unrelated bank in the same pack. */
    sh_unit_bank_reader *reader = sh_unit_bank_open(&b, folder);
    CHECK(reader != NULL);
    const char *roots[] = { "mods/" SALT "/crate", "mods/" SALT "/barrel" };
    for (int i = 0; i < 2; ++i) {
        sh_unit trace = {0};
        CHECK(sh_unit_bank_trace(reader, roots[i], &trace, NULL));
        CHECK(trace.keep && kept(&b, &trace, "sounds/fx.bnk") == 1 && kept(&b, &trace, "sounds/extra.bnk") == 0);
        sh_unit_free(&trace);
    }
    sh_unit_bank_close(reader);
    if (unit(&b, folder, "mods/" SALT "/crate", &u)) {
        CHECK(kept(&b, &u, "scripts/crate.lua") == 1);
        CHECK(kept(&b, &u, "sounds/crate/creak.decl") == 1);         /* a sound by the name the runtime gives it */
        CHECK(kept(&b, &u, "sounds/fx.bnk") == 1);                   /* and the bank that holds its event */
        CHECK(kept(&b, &u, "sounds/other.decl") == 0);               /* which brings none of its other sounds */
        CHECK(kept(&b, &u, "sounds/extra.bnk") == 0);
        CHECK(kept(&b, &u, "sounds/hit.wav") == 1 && kept(&b, &u, "audio/lines/hello.wav") == 1);
        CHECK(kept(&b, &u, "audio/lines/bye.wav") == 0);
        CHECK(kept(&b, &u, "materials/loose_a.decl") == 1 && kept(&b, &u, "materials/loose_b.decl") == 1);   /* uses() */
        CHECK(kept(&b, &u, "materials/other_a.decl") == 0);
        CHECK(kept(&b, &u, "entities/gib.decl") == 1 && kept(&b, &u, "decls/damage/claw.decl") == 1);
        CHECK(kept(&b, &u, "scripts/barrel.lua") == 0);
        /* why a file is in: the file whose reference brought it */
        if (u.from) {
            size_t i, bank = 0, creak = 0;
            for (i = 0; i < b.file_count; i++) {
                if (!strcmp(b.files[i].path, "sounds/fx.bnk")) bank = i;
                if (!strcmp(b.files[i].path, "sounds/crate/creak.decl")) creak = i;
            }
            CHECK(u.from[bank] == (long)creak);
        }
        sh_unit_free(&u);
    }
    if (unit(&b, folder, "mods/" SALT "/barrel", &u)) {
        /* an event a script posts by name brings the bank, and nothing the bank's other events are for */
        CHECK(kept(&b, &u, "sounds/fx.bnk") == 1 && kept(&b, &u, "sounds/crate/creak.decl") == 0 &&
              kept(&b, &u, "sounds/other.decl") == 0 && kept(&b, &u, "sounds/hit.wav") == 0);
        sh_unit_free(&u);
    }
    {
        /* the view of a map that places the barrel is what its unit and the map's keep, the same way */
        const char *roots[1] = { "mods/" SALT "/barrel" };
        unsigned char *keep = NULL;
        char *why = NULL;
        CHECK(sh_unit_view(&b, folder, roots, 1, &keep, &why));
        if (keep) {
            size_t i;
            for (i = 0; i < b.file_count; i++) {
                if (!strcmp(b.files[i].path, "sounds/fx.bnk")) CHECK(keep[i] == 1);
                if (!strcmp(b.files[i].path, "sounds/other.decl") || !strcmp(b.files[i].path, "materials/loose_a.decl")) CHECK(keep[i] == 0);
            }
        }
        free(keep);
        free(why);
    }
    sh_mb_free(&b);

    /* A script registering map-wide hooks belongs to shared support even when it
     * also spawns a mod entityDef, while per-entity scripts stay scoped to their own entityDefs. */
    mt_write(folder, "entities\\beacon.decl", "{\n  class = \"idProp_Coop\";\n}\n");
    mt_write(folder, "scripts\\director.lua",
             "api = 1\n"
             "on.map_start(function() entity.spawn(\"beacon\", { x = 0, y = 0, z = 0 }) audio.play_speech(\"lines/bye\") end)\n");
    if (build(folder, &b)) {
        if (unit(&b, folder, SH_UNIT_ROOT_SUPPORT, &u)) {
            CHECK(kept(&b, &u, "scripts/director.lua") == 1);
            CHECK(kept(&b, &u, "entities/beacon.decl") == 1);
            CHECK(kept(&b, &u, "audio/lines/bye.wav") == 1);
            CHECK(kept(&b, &u, "scripts/crate.lua") == 0);
            CHECK(kept(&b, &u, "scripts/barrel.lua") == 0);
            sh_unit_free(&u);
        }
        sh_mb_free(&b);
    }
}

/* -------------------------------------------------------- the sound rules */

static int build_refused(const char *folder, const char *part)
{
    sh_mb_bundle b;
    int ok = !build_any(folder, &b) && sh_mb_first_cause(&b) && strstr(sh_mb_first_cause(&b), part) != NULL;
    if (!ok) fprintf(stderr, "  wanted a refusal with \"%s\", got: %s\n", part, sh_mb_first_cause(&b) ? sh_mb_first_cause(&b) : "(a build)");
    sh_mb_free(&b);
    return ok;
}

/* A file at a path too long for the narrow file calls. */
static void put_long(const char *folder, const char *rel, const char *text)
{
    char path[1200], *p;
    wchar_t *wide;
    HANDLE h;
    DWORD put = 0;
    _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\%s", folder, rel);
    for (p = path + strlen(folder) + 1; *p; p++) {
        if (*p != '\\') continue;
        *p = 0;
        if ((wide = sh_mb_wpath(path)) != NULL) { CreateDirectoryW(wide, NULL); free(wide); }
        *p = '\\';
    }
    wide = sh_mb_wpath(path);
    h = wide ? CreateFileW(wide, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL) : INVALID_HANDLE_VALUE;
    if (h == INVALID_HANDLE_VALUE) failures++;
    else { WriteFile(h, text, (DWORD)strlen(text), &put, NULL); CloseHandle(h); }
    free(wide);
}

static void test_sound_rules(const char *top)
{
    static const char sound_decl[] = "{\n\tinherit = \"default\";\n\tedit = {\n\t}\n}\n";
    static const char *const a_events[] = { "play_roar", "play_step", "stop_loop" };
    static const char *const b_events[] = { "play_roar" };
    char folder[MAX_PATH * 2], rel[600], dir[130];
    sh_mb_bundle b;
    printf("-- the sound rules: what would post another event stops the build, a silent sound is a warning\n");
    CHECK(sh_mb_fnv1_lower("play_roar_pk7salt1", 18) == sh_mb_sound_event(sh_mb_fnv1_lower("play_roar", 9), SALT));

    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\dot", top);
    mt_write(folder, "mod.json", "{\"name\":\"Dot\"}");
    mt_write(folder, "sounds\\boss.v2.decl", sound_decl);
    CHECK(build_refused(folder, "sounds/boss.v2.decl: a sound's file name can hold no '.'"));

    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\long", top);
    mt_write(folder, "mod.json", "{\"name\":\"Long\"}");
    memset(dir, 'a', 120);
    dir[120] = 0;
    _snprintf_s(rel, sizeof rel, _TRUNCATE, "sounds\\%s\\%s\\x.decl", dir, dir);
    put_long(folder, rel, sound_decl);
    CHECK(build_refused(folder, "this sound's name is too long for the game"));

    /* a sound whose event no bank holds is silent, and said: with no bank at all, with a bank that lacks it, and
     * with the two names an author most likely meant */
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\nobank", top);
    mt_write(folder, "mod.json", "{\"name\":\"No bank\"}");
    mt_write(folder, "sounds\\roar.decl", sound_decl);
    if (build(folder, &b)) CHECK(warned(&b, "sounds/roar.decl plays the event play_roar, and this mod has no sound bank"));
    sh_mb_free(&b);

    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\silent", top);
    mt_write(folder, "mod.json", "{\"name\":\"Silent\"}");
    mt_write(folder, "sounds\\roar.decl", sound_decl);
    mt_write(folder, "sounds\\growl.decl", sound_decl);
    mt_write(folder, "sounds\\play_step.decl", sound_decl);
    mt_write(folder, "sounds\\stop_loop.decl", sound_decl);
    mt_write(folder, "decls\\sound\\play_ui_click.decl", sound_decl);          /* one of DOOM's events: no bank of the mod's */
    put_bank(folder, "sounds\\a.bnk", a_events, 3, 100);
    if (build(folder, &b)) {
        CHECK(b.warnings == 3);
        CHECK(!warned(&b, "sounds/roar.decl") && !warned(&b, "play_ui_click"));
        CHECK(warned(&b, "sounds/growl.decl plays the event play_growl, which none of this mod's sound banks holds"));
        CHECK(warned(&b, "sounds/play_step.decl plays the event play_play_step") && warned(&b, "rename the file step.decl"));
        CHECK(warned(&b, "sounds/stop_loop.decl plays the event play_stop_loop") && warned(&b, "audio.post_event(\"stop_loop\")"));
    }
    sh_mb_free(&b);

    /* an event two banks hold: the same event in both is one event, made differently it is said */
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\twice", top);
    mt_write(folder, "mod.json", "{\"name\":\"Twice\"}");
    mt_write(folder, "sounds\\roar.decl", sound_decl);
    put_bank(folder, "sounds\\a.bnk", a_events, 3, 100);
    put_bank(folder, "sounds\\b.bnk", b_events, 1, 100);
    if (build(folder, &b)) CHECK(!b.warnings);
    sh_mb_free(&b);
    put_bank(folder, "sounds\\b.bnk", b_events, 1, 555);
    if (build(folder, &b)) CHECK(b.warnings == 1 && warned(&b, "sounds/a.bnk and sounds/b.bnk each hold an event of one name"));
    sh_mb_free(&b);
}

/* ------------------------------------------------- why each file travels */

static size_t index_of(const sh_mb_bundle *b, const char *path)
{
    size_t i;
    for (i = 0; i < b->file_count; i++) if (!strcmp(b->files[i].path, path)) return i;
    fprintf(stderr, "no file %s in the build\n", path);
    failures++;
    return 0;
}

static void test_reasons(const char *top)
{
    char folder[MAX_PATH * 2], *why = NULL;
    sh_mb_bundle b;
    sh_unit_reason *r = NULL;
    printf("-- why each file of a mod travels: its root, and the files that lead to it\n");
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\reasons", top);
    write_sounds_pack(folder);
    mt_write(folder, "scripts\\crate.lua", "api = 1\non.spawn(\"crate\", function(e) e:play_sound(\"crate/creak\") end)\n");
    mt_write(folder, "scripts\\everywhere.lua", "api = 1\non.map_start(function() uses(\"materials/loose_a\") end)\n");
    mt_write(folder, "player\\huds\\visor.decl", "{\n    type hud\n    name \"Combat Visor\"\n    script \"scripts/huds/visor.lua\"\n}\n");
    mt_write(folder, "scripts\\huds\\visor.lua", "api = 1\non.hud_draw(function() end)\n");
    mt_write(folder, "player\\crosshairs\\reticle.decl", "{\n    type crosshair\n    name \"Tri Reticle\"\n    material \"materials/reticle_mat\"\n}\n");
    mt_write(folder, "materials\\reticle_mat.decl", "{\n    type layered\n    alphatest 0.5\n}\n");
    if (!build(folder, &b)) { sh_mb_free(&b); return; }
    CHECK(sh_unit_reasons(&b, folder, &r, &why));
    if (r) {
        const sh_unit_reason *image = &r[index_of(&b, "images/crate_d.bimage")], *bank = &r[index_of(&b, "sounds/fx.bnk")];
        const sh_unit_reason *loose = &r[index_of(&b, "materials/loose_a.decl")], *none = &r[index_of(&b, "materials/other_a.decl")];
        const sh_unit_reason *row = &r[index_of(&b, "decls/snapeditorentitydef/crate_row.decl")];
        const sh_unit_reason *visor = &r[index_of(&b, "scripts/huds/visor.lua")];
        const sh_unit_reason *reticle = &r[index_of(&b, "materials/reticle_mat.decl")];
        /* the Toybox row is what a map places; the image follows the row's entity, its model and the material */
        CHECK(row->root && !strcmp(row->root, "decls/snapeditorentitydef/crate_row") && row->via_count == 0 && row->roots >= 1);
        CHECK(image->root && !strcmp(image->root, "decls/snapeditorentitydef/crate_row") && image->via_count == 4);
        if (image->via_count == 4) {
            CHECK(!strcmp(b.files[image->via[0]].path, "decls/snapeditorentitydef/crate_row.decl"));
            CHECK(!strcmp(b.files[image->via[1]].path, "entities/crate.decl"));
            CHECK(!strcmp(b.files[image->via[2]].path, "meshes/models/crate.bmodel"));
            CHECK(!strcmp(b.files[image->via[3]].path, "materials/crate_skin.decl"));
        }
        CHECK(image->roots == 2);                              /* the row's unit and the entity's own */
        /* the bank came for the sound the crate's script plays */
        CHECK(bank->root && bank->via_count >= 1 && !strcmp(b.files[bank->via[bank->via_count - 1]].path, "sounds/crate/creak.decl"));
        /* catalog HUD and crosshair choices claim their entry scripts and materials */
        CHECK(visor->root && !strcmp(visor->root, "asset/player_huds/visor") && visor->roots == 1 && visor->via_count == 0);
        CHECK(reticle->root && !strcmp(reticle->root, "asset/crosshairs/reticle") && reticle->roots == 1 && reticle->via_count == 0);
        /* an unowned script travels with shared support */
        CHECK(loose->root && !strcmp(loose->root, SH_UNIT_ROOT_SUPPORT) && loose->via_count == 1 &&
              !strcmp(b.files[loose->via[0]].path, "scripts/everywhere.lua"));
        CHECK(!none->root && !none->roots && !none->via_count);  /* nothing reaches it: no published map carries it */
    }
    sh_unit_reasons_free(r, b.file_count);
    free(why);
    sh_mb_free(&b);
}

/* ------------------------------------------------- speech, baked at build */

static int g_spoken;
/* The baker: a decl that begins `{ type speech` speaks its bytes back; `bad` in it is a mistake. */
static int fake_baker(const char *salt, const char *name, const char *path, const char *text, size_t len,
                      const char *cache_dir, unsigned char **wav, size_t *wav_len, char *why, size_t why_len)
{
    static const char head[] = "RIFF-spoken-";
    if (!name) return SH_LOOK_SAME;
    if (strcmp(salt, SALT) || !cache_dir || !strstr(cache_dir, "\\.build\\speech")) { failures++; return SH_LOOK_SAME; }
    if (len < 13 || strncmp(text, "{ type speech", 13)) return SH_LOOK_SAME;
    if (strstr(text, "bad")) {
        _snprintf_s(why, why_len, _TRUNCATE, "%s line 1: 'bad' is not a field of a speech.", path);
        return SH_LOOK_MISTAKE;
    }
    g_spoken++;
    *wav_len = sizeof head - 1 + strlen(name);
    if (!(*wav = (unsigned char *)malloc(*wav_len + 1))) return SH_LOOK_OOM;
    memcpy(*wav, head, sizeof head - 1);
    memcpy(*wav + sizeof head - 1, name, strlen(name) + 1);
    return SH_LOOK_CHANGED;
}

static void test_speech(const char *top)
{
    static const char sound_decl[] = "{\n\tinherit = \"default\";\n\tedit = {\n\t}\n}\n";
    static const char *const events[] = { "play_normal" };
    char folder[MAX_PATH * 2], plain[MAX_PATH * 2], *payload, *cause = NULL, hash[65] = "";
    unsigned char *bytes;
    size_t len = 0;
    sh_mb_bundle b, loaded;
    sh_unit u;
    printf("-- a speech decl is spoken at build: the mod's file is the line, and a unit carries the line alone\n");
    _snprintf_s(folder, sizeof folder, _TRUNCATE, "%s\\speech", top);
    mt_write(folder, "mod.json", "{\"name\":\"Speech\"}");
    add_object(folder, "crate");
    mt_write(folder, "sounds\\hello.decl", "{ type speech\n  text \"Welcome.\"\n}\n");
    mt_write(folder, "audio\\lines\\bye.decl", "{ type speech\n  text \"Goodbye.\"\n}\n");
    mt_write(folder, "sounds\\normal.decl", sound_decl);
    put_bank(folder, "sounds\\fx.bnk", events, 1, 100);
    mt_write(folder, "scripts\\crate.lua", "api = 1\non.spawn(\"crate\", function(e) audio.play_speech(\"hello\") end)\n");

    /* with no baker a decl in sounds/ is the sound decl it always was, and audio/ holds no decl */
    sh_mb_set_speech_baker(NULL);
    CHECK(build_refused(folder, "audio/lines/bye.decl: a speech decl is baked by Snapmap+"));

    sh_mb_set_speech_baker(fake_baker);
    g_spoken = 0;
    if (!build(folder, &b)) { sh_mb_free(&b); sh_mb_set_speech_baker(NULL); return; }
    CHECK(g_spoken == 2);
    CHECK(!file_of(&b, "sounds/hello.decl") && !file_of(&b, "audio/lines/bye.decl"));   /* the sources travel nowhere */
    CHECK(file_of(&b, "sounds/normal.decl") != NULL);
    CHECK(file_of(&b, "audio/hello.wav") && !strcmp(file_of(&b, "audio/hello.wav")->request, "mods/" SALT "/audio/hello.wav"));
    CHECK(file_of(&b, "audio/lines/bye.wav") && file_of(&b, "audio/lines/bye.wav")->size == 21);
    payload = sh_mb_payload_path(folder, "audio/hello.wav");
    bytes = payload ? sh_mb_read_file(payload, (size_t)-1, &len) : NULL;
    CHECK(payload && strstr(payload, "\\.build\\speech\\") && bytes && len == 17 && !memcmp(bytes, "RIFF-spoken-hello", 17));
    free(bytes);
    free(payload);
    memcpy(hash, b.hash, sizeof hash);
    CHECK(sh_mb_write(&b, folder, &cause));
    free(cause);
    CHECK(sh_mb_load_folder(folder, &loaded) && loaded.validated && !strcmp(loaded.hash, hash));
    sh_mb_free(&loaded);
    /* the crate's script plays hello: its unit carries that line, and no decl to speak */
    if (unit(&b, folder, "mods/" SALT "/crate", &u)) {
        CHECK(kept(&b, &u, "audio/hello.wav") == 1 && kept(&b, &u, "audio/lines/bye.wav") == 0);
        CHECK(u.manifest && strstr(u.manifest, "audio/hello.wav") && !strstr(u.manifest, "hello.decl"));
        sh_unit_free(&u);
    }
    sh_mb_free(&b);
    /* the same folder builds to the same build, whatever the baker's cache holds */
    if (build(folder, &b)) CHECK(!strcmp(b.hash, hash));
    sh_mb_free(&b);

    /* a mistake in a line stops the build with the baker's sentence; so does a decl in audio/ that is no speech,
     * and a file the author put where a line goes */
    mt_write(folder, "sounds\\hello.decl", "{ type speech\n  bad 1\n}\n");
    CHECK(build_refused(folder, "sounds/hello.decl line 1: 'bad' is not a field of a speech."));
    mt_write(folder, "sounds\\hello.decl", "{ type speech\n  text \"Welcome.\"\n}\n");
    mt_write(folder, "audio\\plain.decl", sound_decl);
    CHECK(build_refused(folder, "audio/plain.decl: audio/ holds .wav files and speech decls"));
    _snprintf_s(plain, sizeof plain, _TRUNCATE, "%s\\audio\\plain.decl", folder);
    DeleteFileA(plain);
    put_bytes(folder, "audio\\hello.wav", "RIFFmine", 8);
    CHECK(build_refused(folder, "audio/hello.wav and the speech decl sounds/hello.decl both make the mod's file audio/hello.wav"));
    sh_mb_set_speech_baker(NULL);
}

int main(void)
{
    char top[MAX_PATH];
    if (!mt_temp_dir("closure_rules", top, sizeof top)) { fprintf(stderr, "no temporary folder\n"); return 1; }
    sh_mb_set_script_check(script_ok);
    sh_mb_set_bank_need(bank_need);
    test_scan();
    test_build_feed(top);
    test_closure(top);
    test_sound_rules(top);
    test_reasons(top);
    test_speech(top);
    sh_unit_forget();
    mt_remove_tree(top);
    if (failures) {
        fprintf(stderr, "closure_rules_test: %d check(s) failed\n", failures);
        return 1;
    }
    printf("closure_rules_test: all checks passed\n");
    return 0;
}
