/* Generated enemies use the same manifests as hand-authored encounters. */
static int enemy_text_has(const char *folder, const char *path, const char *part)
{
    char *file = sh_mb_payload_path(folder, path);
    FILE *stream = NULL;
    char text[4096] = "";
    if (file && !fopen_s(&stream, file, "rb")) {
        size_t n = fread(text, 1, sizeof text - 1, stream);
        text[n] = '\0';
        fclose(stream);
    }
    free(file);
    return strstr(text, part) != NULL;
}

static void enemy_rig(const char *folder)
{
    unsigned char skeleton[48] = { 0 };
    put_be32_u(skeleton, 0x0e02534d);
    put_be32_u(skeleton + 8, 18);
    skeleton[15] = 2;
    put_le32_u(skeleton + 30, 4);
    memcpy(skeleton + 34, "root", 4);
    put_le32_u(skeleton + 38, 4);
    memcpy(skeleton + 42, "head", 4);
    write_bin_file(folder, "meshes\\guard.bmd6skl", skeleton, sizeof skeleton);
    write_test_bmd6model(folder, "meshes\\guard.bmd6model", "md6/mods/" SALT "/guard.md6skl", "stone");
    mt_write(folder, "meshes\\guard.md6.decl", "{\n init {\n mesh \"meshes/guard.md6mesh\"\n }\n}\n");
}

static void test_enemy_placement(const char *top)
{
    char folder[MAX_PATH * 2], dest[MAX_PATH * 2];
    sh_mb_bundle b, back = { 0 };
    sh_unit u;
    snprintf(folder, sizeof folder, "%s\\actors", top);
    snprintf(dest, sizeof dest, "%s\\actors_comp", top);
    mt_write(folder, "mod.json", "{\"name\":\"Actors\"}");
    mt_write(folder, "entities\\helper.decl", "{ type enemy\n name Helper\n toybox no\n}\n");
    mt_write(folder, "entities\\wolf.decl", "{ type enemy\n standin pinky\n}\n");
    if (!build(folder, &b)) { sh_mb_free(&b); return; }
    CHECK(!sh_mb_placeable(&b) && !b.edits && b.file_count == 2);
    sh_mb_free(&b);
    enemy_rig(folder);
    mt_write(folder, "entities\\guard.decl", "{ type enemy\n model meshes/guard.md6\n head_joint spine\n}\n");
    (void)sh_mb_build(folder, SALT, &g_game, &b);
    CHECK(b.errors && sh_mb_first_cause(&b) && strstr(sh_mb_first_cause(&b), "spine") &&
          strstr(sh_mb_first_cause(&b), "guard.decl"));
    sh_mb_free(&b);
    mt_write(folder, "entities\\guard.decl", "{ type enemy\n model meshes/guard.md6\n head_joint head\n}\n");
    if (!build(folder, &b)) { sh_mb_free(&b); return; }
    CHECK(!sh_mb_placeable(&b) && !b.edits);
    CHECK(enemy_text_has(folder, "decls/entitydamage/_enemy/guard.decl", "damageScale = 2;"));
    CHECK(enemy_text_has(folder, "decls/targeting/_enemy/guard.decl", "tagName = \"sh_aim_head\""));
    CHECK(enemy_text_has(folder, "meshes/_enemy/guard.md6.decl", "parent \"head\""));
    sh_mb_free(&b);
    mt_write(folder, "entities\\guard.decl",
             "{\n type enemy\n name \"Gate Guard\"\n standin hellknight\n toybox yes\n"
             " category Guards\n tab Sentinels\n description \"Guards a gate.\"\n icon textures/guard\n"
             " model meshes/guard.md6\n head_joint head\n headshot_scale 2.5\n}\n");
    mt_write(folder, "entities\\scout.decl", "{ type enemy\n name Scout\n toybox yes\n}\n");
    mt_write(folder, "scripts\\guard.lua", "api = 1\nowns(\"entities/guard\")\n");
    mt_write(folder, "scripts\\scout.lua", "api = 1\nowns(\"entities/scout\")\n");
    if (!build(folder, &b)) { sh_mb_free(&b); return; }
    CHECK(sh_mb_placeable(&b) && b.edit_files == 1 && b.scope_support == 4);
    CHECK(b.edits && count_of(b.edits, "aiTypeList") == 2 && count_of(b.edits, "globalAIMods") == 2 &&
          strstr(b.edits, "SPAWN_AI_TYPE_HELL_KNIGHT") && strstr(b.edits, "SPAWN_AI_TYPE_IMP") &&
          strstr(b.edits, "mods/" SALT "/guard") && strstr(b.edits, "mods/" SALT "/scout") &&
          !strstr(b.edits, "helper") && !strstr(b.edits, "wolf"));
    CHECK(enemy_text_has(folder, "decls/entitydamage/_enemy/guard.decl", "damageScale = 2.5;"));
    CHECK(enemy_text_has(folder, "decls/entitydamage/_enemy/guard.decl", "headShot = true;"));
    CHECK(enemy_text_has(folder, "decls/snapeditorentitydef/_encounter/guard.decl", "demons/hellknight_enc"));
    CHECK(enemy_text_has(folder, "decls/snapeditorentitydef/_encounter/guard.decl", "textures/guard"));
    CHECK(enemy_text_has(folder, "entities/_encounter/guard.decl", "idPlaceableSnapAIEncounter"));
    CHECK(enemy_text_has(folder, "decls/snapaiencounter/guard.decl", "numToSpawn = 1;"));
    CHECK(sh_mb_write(&b, folder, NULL));
    CHECK(sh_mb_load_folder(folder, &back));
    CHECK(b.edits && back.edits && !strcmp(b.edits, back.edits));
    sh_mb_free(&back);
    if (unit(&b, folder, "mods/" SALT "/_encounter/guard", &u)) {
        CHECK(kept(&b, &u, "entities/_encounter/guard.decl") == 1);
        CHECK(kept(&b, &u, "decls/snapeditorentitydef/_encounter/guard.decl") == 1);
        CHECK(kept(&b, &u, "decls/snapaiencounter/guard.decl") == 1);
        CHECK(kept(&b, &u, "entities/guard.decl") == 1);
        CHECK(kept(&b, &u, "decls/entitydamage/_enemy/guard.decl") == 1);
        CHECK(kept(&b, &u, "decls/targeting/_enemy/guard.decl") == 1);
        CHECK(kept(&b, &u, "meshes/_enemy/guard.md6.decl") == 1);
        CHECK(kept(&b, &u, "meshes/guard.md6.decl") == 1);
        CHECK(kept(&b, &u, "meshes/guard.bmd6skl") == 1);
        CHECK(kept(&b, &u, "meshes/guard.bmd6model") == 1);
        CHECK(kept(&b, &u, "scripts/guard.lua") == 1);
        CHECK(kept(&b, &u, "scripts/scout.lua") == 0);
        CHECK(!strstr(u.manifest, "scout") && !strstr(u.manifest, "helper") && !strstr(u.manifest, "wolf"));
        const char *manifest = u.manifest;
        char *why = NULL;
        sh_mb_bundle composed = { 0 };
        CHECK(sh_unit_compose(&manifest, &u.manifest_len, 1, hud_source, folder, SALT, "Placed", &g_game, dest, &composed, &why));
        if (why) fprintf(stderr, "enemy composition: %s\n", why);
        CHECK(composed.edits && strstr(composed.edits, "/guard") && !strstr(composed.edits, "/scout"));
        free(why);
        sh_mb_free(&composed);
        sh_unit_free(&u);
    } else failures++;
    if (unit(&b, folder, "mods/" SALT "/scout", &u)) {
        CHECK(kept(&b, &u, "entities/scout.decl") == 1);
        CHECK(kept(&b, &u, "decls/snapaiencounter/scout.decl") == 1);
        CHECK(kept(&b, &u, "entities/_encounter/scout.decl") == 1);
        CHECK(kept(&b, &u, "decls/snapeditorentitydef/_encounter/scout.decl") == 1);
        CHECK(kept(&b, &u, "scripts/scout.lua") == 1);
        CHECK(!strstr(u.manifest, "guard"));
        sh_unit_free(&u);
    } else failures++;
    char *cache = sh_mb_payload_path(folder, "decls/snapaiencounter/guard.decl");
    CHECK(cache && strstr(cache, ".build") && DeleteFileA(cache));
    free(cache);
    if (build(folder, &back)) {
        CHECK(!strcmp(b.hash, back.hash));
        CHECK(enemy_text_has(folder, "decls/snapaiencounter/guard.decl", "numToSpawn = 1;"));
    }
    sh_mb_free(&back);
    sh_mb_free(&b);
}
