#include "mod_test_util.h"

static int enemy_game(void *ctx, const char *request)
{
    (void)ctx;
    return !strstr(request, "mods/");
}

static void enemy_sdk_bundle(const char *source)
{
    char folder[MAX_PATH], path[MAX_PATH * 2];
    const sh_mb_resolver resolver = { enemy_game, NULL };
    sh_mb_bundle b = { 0 };
    FILE *file;
    const char *name = "md6/mods/abcdefgh/guard.md6skl";
    unsigned char mesh[64] = { 0x2b, 2, 'M', 'M' }, skl[38] = { 14, 2, 'S', 'M' };
    int created = mt_temp_dir("sdk_enemy", folder, sizeof folder);
    CHECK(created);
    if (!created) return;
    mt_write(folder, "mod.json", "{\"name\":\"Gate\"}");
    mt_write(folder, "entities\\city\\guard.decl", source);
    mt_write(folder, "meshes\\guard.md6.decl", "{\n init {\n mesh \"meshes/guard.md6mesh\"\n }\n}\n");
    mesh[12] = (unsigned char)strlen(name);
    memcpy(mesh + 16, name, strlen(name));
    snprintf(path, sizeof path, "%s\\meshes\\guard.bmd6model", folder);
    if (!fopen_s(&file, path, "wb")) {
        CHECK(fwrite(mesh, 1, sizeof mesh, file) == sizeof mesh);
        fclose(file);
    }
    skl[11] = 18;
    skl[15] = 1;
    skl[30] = 4;
    memcpy(skl + 34, "head", 4);
    snprintf(path, sizeof path, "%s\\meshes\\guard.bmd6skl", folder);
    if (!fopen_s(&file, path, "wb")) {
        CHECK(fwrite(skl, 1, sizeof skl, file) == sizeof skl);
        fclose(file);
    }
    sh_mb_set_sdk_compiler(sh_sdk_build_compile);
    CHECK(sh_mb_build(folder, "abcdefgh", &resolver, &b) && !b.errors && sh_mb_placeable(&b));
    if (b.errors) fprintf(stderr, "SDK enemy build: %s\n", sh_mb_first_cause(&b));
    sh_mb_set_sdk_compiler(NULL);
    sh_mb_free(&b);
    mt_remove_tree(folder);
}

static int enemy_label(void *ctx, const char *key, const char *text)
{
    unsigned *bits = ctx;
    CHECK(key && !strncmp(key, "sh_enemy_", 9));
    if (has(key, "_title") && !strcmp(text, "Gate Guard")) *bits |= 1;
    if (has(key, "_description") && !strcmp(text, "Guards a gate.")) *bits |= 2;
    if (has(key, "_category") && !strcmp(text, "Guards")) *bits |= 4;
    if (has(key, "_tab") && !strcmp(text, "Sentinels")) *bits |= 8;
    return 1;
}

static int enemy_decl(void *ctx, const struct sh_modserve_gen_decl *decl)
{
    (void)ctx;
    (void)decl;
    CHECK(0);  /* a built enemy already carries its files */
    return 0;
}

static void test_enemy_sdk(void)
{
    const char *path = "generated/decls/entitydef/mods/abcdefgh/city/guard.decl";
    const char *example =
        "{\n type enemy\n name \"Gate Guard\"\n standin hellknight\n toybox yes\n"
        " category Guards\n tab Sentinels\n description \"Guards a gate.\"\n icon textures/guard\n"
        " model meshes/guard.md6\n head_joint head\n headshot_scale 2.5\n}\n";
    const char *manual =
        "{\n type enemy\n model meshes/guard.md6\n head_joint head\n damage custom/head\n targeting custom/aim\n toybox no\n}\n";
    unsigned labels = 0;
    enemy_sdk_bundle(example);
    res x = compile(path, example);
    CHECK(x.r == SH_LOOK_CHANGED);
    CHECK(has(x.out, "entityDamage = \"mods/abcdefgh/_enemy/city/guard\";"));
    CHECK(has(x.out, "targetingDecl = \"mods/abcdefgh/_enemy/city/guard\";"));
    CHECK(has(x.out, "model = \"mods/abcdefgh/_enemy/city/guard.md6\";"));
    release(&x);
    sh_sdk_entity_rows("abcdefgh", "Pack", NULL, path, example, strlen(example), enemy_decl, enemy_label, &labels);
    CHECK(labels == 15);
    labels = 0;
    sh_sdk_entity_rows("abcdefgh", "Pack", NULL, path, manual, strlen(manual), enemy_decl, enemy_label, &labels);
    CHECK(!labels);
    const char *tagged = "{ type enemy\n name \"#str_my_guard\"\n toybox yes\n category \"#str_snapentity_category_demons\"\n}\n";
    sh_sdk_entity_rows("abcdefgh", "Pack", NULL, path, tagged, strlen(tagged), enemy_decl, enemy_label, &labels);
    CHECK(!labels);
    x = compile(path, manual);
    CHECK(x.r == SH_LOOK_CHANGED && has(x.out, "entityDamage = \"custom/head\";") &&
          has(x.out, "targetingDecl = \"custom/aim\";") && !has(x.out, "_enemy/"));
    release(&x);
    x = compile(path, "{ type enemy\n model meshes/guard.md6\n head_joint head\n damage custom/head\n}\n");
    CHECK(x.r == SH_LOOK_CHANGED && has(x.out, "entityDamage = \"custom/head\";") &&
          has(x.out, "targetingDecl = \"mods/abcdefgh/_enemy/city/guard\";"));
    release(&x);
    x = compile(path, "{ type enemy\n toybox never\n}\n");
    CHECK(x.r == SH_LOOK_MISTAKE && has(x.why, "toybox"));
    release(&x);
    x = compile(path, "{ type enemy\n toybox yes\n toybox no\n}\n");
    CHECK(x.r == SH_LOOK_MISTAKE && has(x.why, "only once"));
    release(&x);
    x = compile(path, "{ type enemy\n head_joint head\n headshot_scale -1\n}\n");
    CHECK(x.r == SH_LOOK_MISTAKE && has(x.why, "positive"));
    release(&x);
    x = compile(path, "{ type enemy\n headshot_scale 1\n}\n");
    CHECK(x.r == SH_LOOK_MISTAKE && has(x.why, "head_joint"));
    release(&x);
    x = compile(path, "{ type enemy\n head_joint head\n}\n");
    CHECK(x.r == SH_LOOK_MISTAKE && has(x.why, "model"));
    release(&x);
}
