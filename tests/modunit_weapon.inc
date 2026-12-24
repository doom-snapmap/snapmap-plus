#include "hands_subweb.h"
#include "md6_registry.h"
#include "modauthor.h"

/* One physical fragment serves a typed root and a legacy pickup. An
 * unrelated fragment remains dormant and a listed empty set stays empty. */
static void test_weapon_references(const char *top)
{
    char folder[512], *why = NULL;
    snprintf(folder, sizeof folder, "%s\\weapon-links", top);
    const char *roots[] = {"entities/pistol", "entities/shared_pickup", "entities/other_pickup"};
    sh_unit units[3] = {0};
    sh_unit_env env = make_env();
    sh_mb_bundle b = {0};
    mt_write(folder, "mod.json", "{\"name\":\"Sources\"}");
    add_waw_weapon(folder, "shared");
    add_waw_weapon(folder, "other");
    mt_write(folder, "entities\\pistol.decl", "{type weapon, viewmodel \"meshes/shared/view.md6\", subweb \"waw_shared\","
             " description \"unused\"}");
    mt_write(folder, "decls\\hands_subweb\\unused.decl", "{subWebs {subWeb \"unused\" {}}}");
    mt_write(folder, "meshes\\common.md6.decl", "{ init { inherit \"player/fp_hands.md6\" }\n"
             "props { prop \"meshes/shared/view.md6\" { tag \"right_hand\" { parent \"righthandattach\" } } }\n"
             "events { anim \"animations/shared/fire.md6anim\" { event \"ae_fireWeaponRight\" { frame 0 } } } }");
    mt_write(folder, "animations\\shared\\fire.bmd6anim","clip");
    if (!build(folder, &b)) goto done;
    CHECK(b.registries && !strstr(b.registries, "unused") && strstr(b.registries, "waw_shared") &&
          strstr(b.registries, "waw_other") && strstr(b.registries, "clipEvents") && strstr(b.registries, "attachmentTags"));
    CHECK(!b.warnings);
    CHECK(sh_unit_of_many(&b, folder, roots, 3, &env, units, &why));
    for (int i = 0; i < 2; ++i)
        CHECK(units[i].manifest && strstr(units[i].manifest, "waw_shared") && strstr(units[i].manifest, "common.md6") &&
              strstr(units[i].manifest, "fire.bmd6anim") && !strstr(units[i].manifest, "waw_other") &&
              !strstr(units[i].manifest, "meshes/other/view.md6.decl") && !strstr(units[i].manifest, "unused.decl"));
    CHECK(units[2].manifest && !strstr(units[2].manifest, "common.md6") && !strstr(units[2].manifest, "waw_shared"));
    /* The Play view includes SUPPORT as well as the object. A generated
     * carrier for one pickup must not leak through support to its sibling. */
    for (int n = 0; n < 3; ++n) {
        unsigned char *keep = NULL;
        const char *row = roots[n == 1 ? 2 : 1];
        CHECK(sh_unit_view(&b, folder, &row, 1, &keep, &why) && keep);
        if (keep) {
            CHECK(keep_at(&b, keep, "meshes/common.md6.decl") == (n != 1));
            CHECK(keep_at(&b, keep, "animations/shared/fire.bmd6anim") == (n != 1));
            CHECK(keep_at(&b, keep, "decls/hands_subweb/waw_shared.decl") == (n != 1));
            CHECK(keep_at(&b, keep, "decls/hands_subweb/waw_other.decl") == (n == 1));
            free(keep);
        }
    }
    sh_mb_free(&b);
    mt_write(folder, "mod.json", "{\"name\":\"Explicit\",\"hands_subwebs\":[],\"attachment_tags\":[],\"animation_events\":[]}");
    CHECK(build(folder, &b));
    CHECK(!b.registries || (!strstr(b.registries, "handsSubwebs") && !strstr(b.registries, "clipEvents") &&
                             !strstr(b.registries, "attachmentTags")));
done:
    for (int i = 0; i < 3; ++i) sh_unit_free(&units[i]);
    if (why) { fprintf(stderr, "weapon references: %s\n", why); free(why); }
    sh_mb_free(&b);
}

static void wr_clip_file(const char *folder, const char *id, const char *name, unsigned frames)
{
    char path[MAX_PATH * 2];
    unsigned char r1[96] = {0x26, 2, 0x41, 0x4d};
    r1[43] = 52; /* no skeleton name in fixture, 52 bytes of AnimBlob */
    r1[61] = (unsigned char)frames;
    r1[63] = 20;
    snprintf(path, sizeof path, "%s\\animations\\%s\\%s.bmd6anim", folder, id, name);
    mt_mkdirs_for(path);
    FILE *file;
    if (fopen_s(&file, path, "wb")) { CHECK(0); return; }
    CHECK(fwrite(r1, 1, sizeof r1, file) == sizeof r1);
    fclose(file);
}

static void wr_weapon_file(const char *folder, const char *id)
{
    char path[200], text[1600];
    snprintf(path, sizeof path, "meshes\\%s\\view.md6.decl", id);
    mt_write(folder, path, "{ init { inherit \"player/fp_hands.md6\" } }");
    snprintf(path, sizeof path, "entities\\%s.decl", id);
    snprintf(text, sizeof text,
        "{ type weapon, name \"%s\", viewmodel {\n"
        " model \"meshes/%s/view.md6\", attach righthandattach, muzzle tag_flash\n"
        " clip idle { animation \"animations/%s/idle.md6anim\", loop yes }\n"
        " clip bringup { animation \"animations/%s/raise.md6anim\" }\n"
        " clip shoot { animation \"animations/%s/fire.md6anim\", fps 30,\n"
        "             view_animation \"animations/%s/bolt.md6anim\",\n"
        "             at 1 sound \"decls/sound/common\", at 1 fire, at 2 hide mag,\n"
        "             at 3 show mag, at 4 fx FX_CINEMATIC_5, at 5 event done }\n"
        " clip reload { animation \"animations/%s/reload.md6anim\", at 8 reload }\n"
        "} }",id,id,id,id,id,id,id);
    mt_write(folder, path, text);
    snprintf(path, sizeof path, "scripts\\%s.lua", id);
    snprintf(text, sizeof text, "api = 1\nowns(\"entities/%s\")\n", id);
    mt_write(folder, path, text);
    wr_clip_file(folder, id, "idle", 8);
    wr_clip_file(folder, id, "raise", 8);
    wr_clip_file(folder, id, "fire", 8);
    wr_clip_file(folder, id, "bolt", 8);
    wr_clip_file(folder, id, "reload", 8);
}

static void wr_check_graph(const char *fragment, size_t n)
{
    const char *stock = "{\n props {\n  modelInfos {\n   \"player/fp_hands.md6\" \"\"\n  }\n }\n"
                        " states { state \"idle\" { } }\n subWebs {\n  subWeb \"other\" {\n"
                        "   node \"idle\" { }\n   node \"bringup\" { }\n   node \"bringdown\" { }\n  }\n }\n}\n";
    char *out = NULL;
    size_t len;
    sh_hs_stats stats = {0};
    CHECK(strstr(fragment, "rate 1.5") && strstr(fragment, "WRAP_REPEAT") && strstr(fragment, "modelIndex 1"));
    size_t en = 0;
    char *engine = sh_ma_text(SALT, fragment, n, NULL, NULL, &en);
    const char *resolved = engine;
    CHECK(engine && sh_hands_subweb_compose(stock, strlen(stock), &resolved, &en, 1, &out, &len, &stats) == 1);
    CHECK(stats.subwebs_added == 1 && stats.models_added == 1 && stats.switch_edges_added >= 2);
    CHECK(out && strstr(out, "toState \"idle\"") && strstr(out, "toSubWeb \"other\""));
    CHECK(out && strstr(out, "mods/" SALT "/_rig/") && strstr(out, "md6/mods/" SALT "/alpha/bolt.md6anim"));
    CHECK(out && strstr(out, "node \"reloadfromempty\"") && strstr(out, "node \"shoot_again\""));
    free(engine);
    free(out);
}

static void wr_check_registries(const sh_mb_bundle *b, int both)
{
    sh_md6_registry tags = {0}, events = {0};
    CHECK(sh_md6_registry_add(&tags, SH_MD6_ATTACHMENT_TAGS, SALT, "Rig", b->registries, NULL, NULL) == (both ? 4 : 2));
    CHECK(sh_md6_registry_add(&events, SH_MD6_CLIP_EVENTS, SALT, "Rig", b->registries, NULL, NULL) == (both ? 8 : 4));
    sh_md6_registry_seal(&tags);
    sh_md6_registry_seal(&events);
    sh_md6_row *fire = sh_md6_registry_find(&events, "md6/mods/" SALT "/alpha/fire.md6anim");
    sh_md6_row *bolt = sh_md6_registry_find(&events, "md6/mods/" SALT "/alpha/bolt.md6anim");
    sh_md6_row *body = sh_md6_registry_find(&tags, "mods/" SALT "/alpha/view.md6");
    CHECK(fire && !strcmp(fire->base, "player/fp_hands.md6") && strstr(fire->carrier,"/hands.md6"));
    CHECK(bolt && !strcmp(bolt->base, "mods/" SALT "/alpha/view.md6") && strstr(bolt->carrier, "/view.md6"));
    CHECK(body && strstr(body->carrier, "/body.md6") && strstr(body->base, "mp_uac_striker.md6"));
    sh_md6_row *view = bolt ? sh_md6_registry_find(&tags, bolt->carrier) : NULL;
    CHECK(view && fire && !strcmp(view->carrier, fire->carrier));
    CHECK(!!sh_md6_registry_find(&events, "md6/mods/" SALT "/bravo/fire.md6anim") == both);
    sh_md6_registry_free(&tags);
    sh_md6_registry_free(&events);
}

static void test_weapon_rigs(const char *top)
{
    char folder[512], dest[512], ws[512], *why = NULL, *rig_path = NULL;
    sh_mb_bundle b = {0}, loaded = {0}, composed = {0};
    sh_unit units[4] = {0}, release = {0}, replay[4] = {0};
    sh_unit_env env = make_env();
    const char *roots[] = {"entities/alpha", "entities/bravo", "asset/player_skins/marine", SH_UNIT_ROOT_SUPPORT};
    snprintf(folder, sizeof folder, "%s\\weapon-rigs", top);
    snprintf(dest, sizeof dest, "%s\\composed-rigs", top);
    snprintf(ws, sizeof ws, "%s\\workshop-rigs", top);
    mt_write(folder, "mod.json", "{\"name\":\"Rig test\",\"snapmap-plus\":{\"format\":2,\"salt\":\"" SALT "\"}}");
    mt_write(folder, "player\\skins\\marine.decl", "{type player_skin, name Marine, first_person \"meshes/suit.md6\"}");
    mt_write(folder, "meshes\\suit.md6.decl", "{init { inherit \"player/fp_hands.md6\" }}");
    mt_write(folder, "decls\\sound\\common.decl", "{}");
    wr_weapon_file(folder, "alpha");
    wr_weapon_file(folder, "bravo");
    wr_clip_file(folder, "alpha", "reload", 7);
    CHECK(!sh_mb_build(folder, SALT, &g_game, &b) && strstr(sh_mb_first_cause(&b), "only 7 frames"));
    sh_mb_free(&b);
    wr_clip_file(folder, "alpha", "reload", 8);
    if (!build(folder, &b)) goto done;
    CHECK(b.registries && strstr(b.registries, "handsSubwebs") && strstr(b.registries, "clipEvents") &&
          strstr(b.registries, "attachmentTags") && strstr(b.registries, "alpha/bolt") && strstr(b.registries, "bravo/fire"));
    CHECK(sh_mb_write(&b, folder, &why));
    CHECK(sh_mb_load_folder(folder, &loaded));
    wr_check_registries(&loaded, 1);
    CHECK(sh_unit_of_many(&loaded, folder, roots, 4, &env, units, &why));
    if (!units[0].manifest || !units[1].manifest || !units[2].manifest) goto done;
    for (int i = 0; i < 2; ++i) {
        const char *manifest = units[i].manifest;
        CHECK(strstr(manifest, i ? "bravo.lua" : "alpha.lua") && !strstr(manifest, i ? "alpha" : "bravo"));
        CHECK(strstr(manifest, "hands_subweb") && strstr(manifest, "hands.md6") && strstr(manifest, "body.md6"));
        CHECK(strstr(manifest, "sound/common") && strstr(manifest, "/view.md6") && strstr(manifest, "/fire.bmd6anim"));
        CHECK(strstr(manifest, "bolt.bmd6anim") && !strstr(manifest, "suit.md6") && !strstr(manifest, "marine"));
    }
    CHECK(!strstr(units[2].manifest, "_rig") && !strstr(units[2].manifest,"common") && units[3].empty);
    int carriers = 0;
    for (size_t i = 0; i < b.file_count; ++i) {
        const char *name = b.files[i].path;
        if (!strstr(name, "_rig/") || !strstr(units[0].manifest, name)) continue;
        char *file = sh_mb_payload_path(folder, name);
        size_t len = 0;
        char *text = file ? (char *)sh_mb_read_file(file, 1u<<20, &len) : NULL;
        CHECK(text && strstr(file, ".build"));
        if (text && strstr(name, "hands_subweb/")) {
            wr_check_graph(text, len);
            rig_path = _strdup(file);
        } else if (text && strstr(name, "hands.md6")) {
            CHECK(strstr(text, "ae_fireWeaponRight") && strstr(text, "ae_notify") && !strstr(text, "ae_hideMesh"));
            CHECK(strstr(text, "frame 0") && strstr(text, "row 1") && strstr(text, "frame 7"));
            CHECK(strstr(text, "ae_reloadWeaponRight") && strstr(text, "righthandattach"));
            CHECK(strstr(text, "ae_equipNextWeaponRight") && strstr(text, "ae_setInterruptible"));
        } else if (text && strstr(name, "view.md6")) {
            CHECK(strstr(text, "ae_hideMesh") && strstr(text, "ae_showMesh") && strstr(text, "ae_startFX"));
            CHECK(strstr(text, "tag_flash") && !strstr(text, "ae_fireWeaponRight"));
        } else CHECK(text && strstr(text, "weapon_left") && strstr(text, "weapon_right"));
        ++carriers;
        free(file);
        free(text);
    }
    CHECK(carriers == 4);
    if (rig_path) {
        CHECK(DeleteFileA(rig_path));
        sh_mb_free(&loaded);
        CHECK(build(folder, &loaded) && !strcmp(loaded.hash, b.hash));
    }
    const char *part = units[0].manifest;
    size_t part_len = units[0].manifest_len;
    CHECK(sh_unit_compose(&part, &part_len, 1, hud_source, folder, SALT, "Rig", &g_game, dest, &composed, &why));
    CHECK(composed.registries && strstr(composed.registries, "alpha/bolt") && !strstr(composed.registries, "bravo"));
    wr_check_registries(&composed, 0);
    sh_mb_free(&composed);
    CHECK(sh_unit_release(&b, folder, &env, &release, &why));
    CHECK(sh_unit_materialize_release(release.manifest, release.manifest_len, hud_source, folder, &g_game, ws, &composed, &why));
    CHECK(sh_unit_of_many(&composed, ws, roots, 4, &env, replay, &why));
    for (int i = 0; i < 4; ++i) CHECK(!strcmp(units[i].hash, replay[i].hash));
done:
    if (why) { fprintf(stderr, "weapon rigs: %s\n", why); free(why); }
    for (int i = 0; i < 4; ++i) { sh_unit_free(&units[i]); sh_unit_free(&replay[i]); }
    free(rig_path);
    sh_unit_free(&release);
    sh_mb_free(&b);
    sh_mb_free(&loaded);
    sh_mb_free(&composed);
}
