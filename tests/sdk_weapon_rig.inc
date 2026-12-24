#include "modbundle.h"
#include "mod_test_util.h"

static int wr_resolve(void *ctx, const char *request)
{
    (void)ctx;
    return strstr(request, "mods/") ? 0 : 1;
}

static void test_rig(void)
{
    const char *path = "generated/decls/entitydef/mods/abcd1234/sidearms/pistol.decl";
    const char *src = "{ type weapon, viewmodel {\n"
        " model \"meshes/pistol.md6\", hands \"meshes/arms.md6\", body \"meshes/suit.md6\"\n"
        " clip shoot { animation \"animations/fire.md6anim\", at 1 fire }\n"
        "}\n edit { altFire = true; }\n mod red { name \"Red\" }\n}";
    sh_weapon_result a, b;
    char why[384] = "", *needs = NULL;
    CHECK(sh_sdk_weapon_build(path, src, strlen(src), &a, why, sizeof why, &needs) == SH_LOOK_CHANGED);
    CHECK(has(a.weapon_text, "snapWeaponFamily = \"wpn_") && has(a.weapon_text, "subweb_normal = \"wpn_"));
    CHECK(has(a.weapon_text, "handsModelMD6 = \"mods/abcd1234/_rig/") && has(a.weapon_text, "altFire = true;"));
    CHECK(has(needs, "handsSubweb mods/abcd1234/hands_subweb/_rig/") && has(needs, "/hands.md6") && has(needs, "/body.md6"));
    CHECK(a.nvariants == 1 && !has(a.variants[0].weapon_text, "snapWeaponFamily"));
    free(needs);
    const char *other = "generated/decls/entitydef/mods/abcd1234/rifles/pistol.decl";
    CHECK(sh_sdk_weapon_build(other, src, strlen(src), &b, why, sizeof why, NULL) == SH_LOOK_CHANGED);
    if (a.weapon_text && b.weapon_text) {
        const char *f = strstr(a.weapon_text, "snapWeaponFamily"), *g = strstr(b.weapon_text, "snapWeaponFamily");
        CHECK(f && g && strncmp(f, g, strlen("snapWeaponFamily = \"wpn_")+16));
    }
    sh_sdk_weapon_free(&a);
    sh_sdk_weapon_free(&b);
    const char *bad[] = {
        "at 0 fire", "at 2.5 fire", "fps 0", "fps -5", "loop maybe", "at 1 sound", "at 1 fire foo",
        "at 1 reload yes", "at 1 hide", "at 1 fx missing", "at 1 event", "at 1 command foo",
        "animation \"animations/again.md6anim\"", "fps 10, fps 20"
    };
    char buf[640];
    for (size_t i = 0; i < _countof(bad); ++i) {
        snprintf(buf, sizeof buf, "{type weapon,viewmodel { model \"meshes/pistol.md6\","
                 "clip fire {animation \"animations/fire.md6anim\", %s} }}", bad[i]);
        CHECK(sh_sdk_weapon_build(path, buf, strlen(buf), &a, why, sizeof why, NULL) == SH_LOOK_MISTAKE);
        CHECK(has(why, "pistol.decl line"));
        sh_sdk_weapon_free(&a);
    }
    const char *other_bad[] = {
        "{type weapon, viewmodel {model \"meshes/gun.md6\"}}",
        "{type weapon, viewmodel {clip shoot {animation \"animations/a.md6anim\"}}}",
        "{type weapon, viewmodel {model \"meshes/gun.md6\", clip shoot {fps 10}}}",
        "{type weapon, viewmodel {model \"meshes/gun.md6\", clip shoot {animation \"animations/a.md6anim\"},"
        " clip shoot {animation \"animations/b.md6anim\"}}}",
        "{type weapon, viewmodel {model \"meshes/gun.md6\", clip shoot {animation \"animations/a.md6anim\"}}, subweb a}"
    };
    for (size_t i = 0; i < _countof(other_bad); ++i) {
        CHECK(sh_sdk_weapon_build(path, other_bad[i], strlen(other_bad[i]), &a, why, sizeof why, NULL) == SH_LOOK_MISTAKE);
        sh_sdk_weapon_free(&a);
    }
    char folder[MAX_PATH];
    if (!mt_temp_dir("sdk_rig", folder, sizeof folder)) { CHECK(0); return; }
    sh_mb_bundle bundle = {0};
    const sh_mb_resolver game = { wr_resolve, NULL };
    sh_mb_set_sdk_compiler(sh_sdk_build_compile);
    mt_write(folder, "mod.json", "{\"name\":\"Test\"}");
    mt_write(folder, "entities\\sidearms\\pistol.decl", src);
    mt_write(folder, "meshes\\pistol.md6.decl", "{}");
    mt_write(folder, "meshes\\arms.md6.decl", "{}");
    mt_write(folder, "meshes\\suit.md6.decl", "{}");
    CHECK(!sh_mb_build(folder, "abcd1234", &game, &bundle) && has(sh_mb_first_cause(&bundle), "fire.md6anim"));
    sh_mb_free(&bundle);
    mt_write(folder, "animations\\fire.bmd6anim", "clip without R1 header");
    if (!sh_mb_build(folder, "abcd1234", &game, &bundle)) {
        printf("typed rig: %s\n", sh_mb_first_cause(&bundle));
        CHECK(0);
    }
    CHECK(has(bundle.registries, "clipEvents") && has(bundle.registries, "attachmentTags") && has(bundle.registries,"handsSubwebs"));
    sh_mb_free(&bundle);
    const char *numeric = "{type weapon, family 120, viewmodel \"meshes/pistol.md6\"}";
    mt_write(folder, "entities\\sidearms\\pistol.decl", numeric);
    CHECK(sh_mb_build(folder, "abcd1234", &game, &bundle));
    CHECK(has(bundle.first_warning, "reserved for stock weapons"));
    CHECK(sh_sdk_weapon_build(path, numeric, strlen(numeric), &a, why, sizeof why, NULL) == SH_LOOK_CHANGED);
    CHECK(has(a.weapon_text, "snapWeaponFamily = \"120\""));
    sh_sdk_weapon_free(&a);
    sh_mb_free(&bundle);
    sh_mb_set_sdk_compiler(NULL);
    mt_remove_tree(folder);
}
