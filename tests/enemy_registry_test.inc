/* Co-load two independent source builds, including identical local IDs.
 * Exercise the normal index, saved map, pin and play-time rewrite paths. */
static int enemy_known_request(void *context, const char *request)
{
    (void)context;
    (void)request;
    return 1;
}

static void test_enemy_registry(void)
{
    static const char *salt[] = { "portaaaa", "portbbbb" };
    static const char *enc[] = {
        "generated/decls/snapaiencounter/mods/portaaaa/guard.decl",
        "generated/decls/snapaiencounter/mods/portaaaa/scout.decl",
        "generated/decls/snapaiencounter/mods/portbbbb/guard.decl"
    };
    const sh_mb_resolver resolver = { enemy_known_request, NULL };
    sh_mb_bundle builds[2] = { 0 };
    char root[MAX_PATH], folder[MAX_PATH], path[MAX_PATH], text[8192];
    const char *list[] = { builds[0].hash, builds[1].hash };
    char *saved = NULL;
    size_t len = 0;
    set_ops();
    sh_modserve_scope_enable(1);
    sh_modmanifest_reset();
    sprintf_s(root, sizeof root, "%s\\typed\\mods", g_top);
    for (int i = 0; i < 2; ++i) {
        sh_mb_bundle *b = &builds[i];
        sprintf_s(folder, sizeof folder, "%s\\%s", root, salt[i]);
        sprintf_s(path, sizeof path, "%s\\mod.json", folder);
        write_file(path, i ? "{\"name\":\"Pack B\"}" : "{\"name\":\"Pack A\"}");
        sprintf_s(path, sizeof path, "%s\\entities\\guard.decl", folder);
        write_file(path, "{\n type enemy\n name Guard\n standin hellknight\n toybox yes\n}\n");
        if (!i) {
            sprintf_s(path, sizeof path, "%s\\entities\\scout.decl", folder);
            write_file(path, "{\n type enemy\n name Scout\n toybox yes\n}\n");
        }
        CHECK(sh_mb_build(folder, salt[i], &resolver, b) && !b->errors && b->edits);
        if (b->errors) { fprintf(stderr, "enemy registry: %s\n", sh_mb_first_cause(b)); goto done; }
        CHECK(sh_mb_write(b, folder, NULL));
    }
    CHECK(sh_modserve_index_build(root) == 2);
    for (int i = 0; i < 2; ++i) {
        sh_modmanifest_row row = { 0 };
        strcpy_s(row.salt, sizeof row.salt, salt[i]);
        strcpy_s(row.build, sizeof row.build, list[i]);
        row.size = builds[i].total_size;
        CHECK(sh_modmanifest_current_use_map(&row) >= 0);
    }
    CHECK(sh_modserve_scope_set(list, 2, 1) >= 1);
    CHECK(open_text(REQ_CONDUCTOR, text, sizeof text) == 1 &&
          strstr(text, "mods/portaaaa/guard") && strstr(text, "mods/portaaaa/scout") &&
          strstr(text, "mods/portbbbb/guard"));
    CHECK(strstr(text, "globalAIMods = {\r\n\t\t\tnum = 4;"));
    CHECK(member_type(enc[0], "524288") && member_type(enc[1], "1048576") && member_type(enc[2], "2097152"));
    saved = save_map(&len);
    CHECK(saved && strstr(saved, "spawnAIType_t/19/mods/portaaaa/guard") &&
          strstr(saved, "spawnAIType_t/20/mods/portaaaa/scout") && strstr(saved, "spawnAIType_t/21/mods/portbbbb/guard"));
    load_map(saved, len);
    list[0] = builds[1].hash;
    list[1] = builds[0].hash;
    CHECK(sh_modserve_scope_set(list, 2, 1) >= 1);
    CHECK(member_type(enc[0], "524288") && member_type(enc[1], "1048576") && member_type(enc[2], "2097152"));
    {
        sh_modserve_view view = { 0 };
        const char *off[] = {
            "generated/decls/entitydef/mods/portaaaa/scout.decl",
            "generated/decls/entitydef/mods/portaaaa/_encounter/scout.decl", enc[1],
            "generated/decls/snapeditorentitydef/mods/portaaaa/_encounter/scout.decl"
        };
        view.hash = builds[0].hash;
        view.off = off;
        view.noff = 4;
        view.play = 1;
        sh_modserve_scope_views(&view, 1);
        (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_PLAY);
        CHECK(open_text(REQ_CONDUCTOR, text, sizeof text) == 1 && !strstr(text, "/scout") &&
              strstr(text, "mods/portaaaa/guard") && strstr(text, "mods/portbbbb/guard"));
        CHECK(strstr(text, "globalAIMods = {\r\n\t\t\tnum = 3;"));
        (void)sh_modserve_scope_mode(SH_MODSERVE_MODE_EDITOR);
        sh_modserve_scope_views(NULL, 0);
    }
done:
    free(saved);
    CHECK(sh_modserve_scope_set(NULL, 0, 0) >= 0);
    sh_modmanifest_reset();
    sh_modserve_scope_enable(0);
    sh_mb_set_stock_ops(NULL);
    sh_mb_free(&builds[0]);
    sh_mb_free(&builds[1]);
}

/* A manual conductor in the same source already uses guard's first local
 * number. Keep the native rows and probe a different number before slicing. */
static void test_enemy_manual(void)
{
    const sh_mb_resolver resolver = { enemy_known_request, NULL };
    sh_mb_bundle b = { 0 };
    char root[MAX_PATH], folder[MAX_PATH], path[MAX_PATH], text[8192];
    const char *list[] = { b.hash };
    set_ops();
    sh_modserve_scope_enable(1);
    sh_modmanifest_reset();
    sprintf_s(root, sizeof root, "%s\\mixed\\mods", g_top);
    sprintf_s(folder, sizeof folder, "%s\\both", root);
    sprintf_s(path, sizeof path, "%s\\mod.json", folder);
    write_file(path, "{\"name\":\"Both\"}");
    sprintf_s(path, sizeof path, "%s\\entities\\guard.decl", folder);
    write_file(path, "{ type enemy\n standin baron\n toybox yes\n}\n");
    sprintf_s(path, sizeof path, "%s\\entities\\manual.decl", folder);
    write_file(path, "{ type enemy\n standin imp\n}\n");
    sprintf_s(path, sizeof path, "%s\\decls\\snapaiencounter\\manual.decl", folder);
    write_file(path, "{ edit = { memberList = { num = 1; item[0] = { memberType = \"2078383746\"; } } } }");
    sprintf_s(path, sizeof path, "%s\\native\\generated\\decls\\entitydef\\ai\\conductor\\coop\\snapmap_default.decl", folder);
    write_file(path, BOSS_CONDUCTOR("3", CITEM(2, "SPAWN_AI_TYPE_IMP 2078383746", "entities/manual")));
    CHECK(sh_mb_build(folder, "portaaaa", &resolver, &b) && !b.errors && b.edits && b.edit_files == 1);
    if (b.errors) fprintf(stderr, "mixed enemy registry: %s\n", sh_mb_first_cause(&b));
    else {
        CHECK(b.edits && strstr(b.edits, "SPAWN_AI_TYPE_BARON 2078383747") &&
              strstr(b.edits, "SPAWN_AI_TYPE_IMP 2078383746"));
        CHECK(sh_mb_write(&b, folder, NULL));
        CHECK(sh_modserve_index_build(root) == 1);
        CHECK(sh_modserve_scope_set(list, 1, 1) >= 1);
        CHECK(open_text(REQ_CONDUCTOR, text, sizeof text) == 1 &&
              strstr(text, "mods/portaaaa/guard") && strstr(text, "mods/portaaaa/manual") &&
              !strstr(text, "2078383746") && !strstr(text, "2078383747"));
        CHECK(member_type("generated/decls/snapaiencounter/mods/portaaaa/guard.decl", "524288") &&
              member_type("generated/decls/snapaiencounter/mods/portaaaa/manual.decl", "1048576"));
    }
    CHECK(sh_modserve_scope_set(NULL, 0, 0) >= 0);
    sh_modmanifest_reset();
    sh_modserve_scope_enable(0);
    sh_mb_set_stock_ops(NULL);
    sh_mb_free(&b);
}
