// run-tests: ..\src\backend\script\script_api_reflect.c ..\src\backend\script\script_reflect.c
#include "script_pose_test.c"

static uint8_t tree_vt[0x40], skin_list[0x68], skins[32], mesh[0x38], table[32];
static void *meshes[] = {mesh};
static void *base[] = {NULL, "base"}, *alt[] = {NULL, "alt"};
static void *materials(const char *type, const char *name)
{
    if (strcmp(type, "material")) return NULL;
    return !strcmp(name,"alt") ? alt : !strcmp(name,"base") ? base : NULL;
}
static void *get_skins(void *t) { CHECK(t == tree); return skin_list; }
static int skin_index(void *p, const char *name) { CHECK(p == skin_list); return !strcmp(name, "scar") ? 0 : -1; }
static void skin(void *t, const char *name, int unused, float weight)
{
    CHECK(t == tree && !name && !unused);
    ANIM_AT(float, t, 0xef8) = weight;
}
static const char *joint_name(void *decl, int i)
{
    CHECK(decl == md6 && i >= 0 && i < 2);
    return i ? "jaw" : "origin";
}
static void material(void *t, int i, void *mat)
{
    CHECK(t == tree && !i && mat);
    ANIM_PTR(table, 0) = mat;
    ANIM_AT(int, table, 8) = i;
    ANIM_AT(int, t, 0xed8) = 1;
}
int main(void)
{
    ANIM_PTR(tree, 0) = tree_vt;
    ANIM_PTR(tree_vt, 0x38) = (void *)get_skins;
    ANIM_PTR(skin_list, 0x58) = skins;
    ANIM_AT(int, skin_list, 0x60) = 1;
    ANIM_PTR(skins, 0) = "scar";
    ANIM_AT(int16_t, tree, 0xefe) = -1;
    ANIM_AT(float, tree, 0xef8) = 0.25f;
    ANIM_PTR(tree, 0xed0) = table;
    ANIM_AT(uint64_t, tree, 0xee8) = 5;
    ANIM_PTR(model, 0x98) = meshes;
    ANIM_AT(int, model, 0xa0) = 1;
    ANIM_PTR(mesh, 0x10) = "body";
    ANIM_PTR(mesh, 0x30) = base;
    engine.decl = materials;
    setup();
    BIND(AnimJointName, joint_name);
    BIND(AnimSetMeshMaterial, material);
    BIND(AnimSkinIndex, skin_index);
    BIND(AnimSetDamageSkin, skin);
    run("api = 1\nlocal e=ent(); local a=e:joints()\n"
        "assert(#a==2 and a[1].parent==-1 and a[2].index==1 and a[2].name=='jaw' and a[2].parent==0)\n"
        "local p,f,l,u=e:joint_transform('Jaw',{space='local'})\n"
        "assert(p.x==2 and p.y==3 and p.z==4 and f.x==1 and l.y==1 and u.z==1)\n"
        "p,f=e:joint_transform(1,{space='model'}); assert(p.x==-4 and f.y==1)\n"
        "p,f=e:joint_transform(1); assert(p.x==5 and p.y==16 and p.z==38 and f.x==-1)\n"
        "assert(e:joint_transform(2)==nil and not pcall(function() e:joint_transform(0,{space='bad'}) end))\n"
        "local s=e:surfaces()[1]; assert(s.visible and s.index==0 and s.material=='base' and s.name=='body')\n"
        "assert(e:is_surface_visible(0) and not e:set_surface_visible('missing',true))\n"
        "assert(e:set_surface_visible('BODY',false) and e:is_surface_visible(0)==false)\n"
        "assert(e:set_surface_visible(0,true) and e:set_surface_visible(0,false))\n"
        "assert(not e:set_surface_material(0,'bad') and e:surface_material(-1)==nil)\n"
        "assert(e:set_surface_material('body','alt')); local n,o=e:surface_material(0); assert(n=='alt' and o)\n"
        "assert(e:set_surface_material(0,nil) and e:surface_material('body')=='base')\n"
        "assert(e:set_surface_material(0,'alt') and e:surfaces()[1].material=='alt')\n"
        "local name,w,names=e:damage_skin(); assert(name==nil and w==0.25 and names[1]=='scar')\n"
        "assert(not e:set_damage_skin('missing') and not pcall(function() e:set_damage_skin('scar',{weight=2}) end))\n"
        "assert(e:set_damage_skin('scar') and e:set_damage_skin(nil) and e:damage_skin()==nil)\n"
        "assert(e:set_damage_skin('scar',{weight=0.75})); name,w=e:damage_skin(); assert(name=='scar' and w==0.75)\n");
    CHECK(ANIM_AT(uint64_t, tree, 0xee8) == 4 && ANIM_AT(int, tree, 0xed8) == 1);
    CHECK(sh_script_teardown_open(SH_API_TEARDOWN_ENTITY, SALT) == 3);
    sh_script_map_end();
    CHECK(ANIM_AT(uint64_t, tree, 0xee8) == 5 && !ANIM_AT(int, tree, 0xed8));
    CHECK(ANIM_AT(int16_t, tree, 0xefe) == -1 && ANIM_AT(float, tree, 0xef8) == 0.25f);
    sh_script_set_realm(SH_API_REALM_CLIENT);
    run("api = 1\nlocal e=ent(); assert(e:joints()[2].name=='jaw' and e:joint_transform(1))\n"
        "assert(e:set_surface_visible(0,false) and not e:surfaces()[1].visible)\n"
        "assert(e:set_damage_skin('scar') and e:damage_skin()=='scar')\n"
        "assert(e:set_surface_material(0,'alt') and e:surface_material(0)=='alt')\n");
    sh_script_map_end();
    sh_script_set_realm(SH_API_REALM_SERVER);
    CHECK(ANIM_AT(uint64_t, tree, 0xee8) == 5 && !ANIM_AT(int, tree, 0xed8));
    CHECK(ANIM_AT(int16_t, tree, 0xefe) == -1 && ANIM_AT(float, tree, 0xef8) == 0.25f);
    ANIM_AT(int, skin_list, 0x60) = 0;
    run("api = 1\nlocal e=ent(); local ok,why=e:set_damage_skin(nil,{weight=0.375})\n"
        "assert(ok==false and why=='the model has no damage skins')\n");
    sh_script_map_end();
    ANIM_AT(int, skin_list, 0x60) = 1;
    run("api = 1\nlocal e=ent(); assert(e:set_surface_visible(0,false)); remove_actor()\n"
        "assert(not e:joints() and not e:joint_transform(1) and not e:surfaces())\n"
        "assert(e:is_surface_visible(0)==nil and not e:set_surface_visible(0,true))\n"
        "assert(not e:surface_material(0) and not e:set_surface_material(0,'alt'))\n"
        "assert(not e:damage_skin() and not e:set_damage_skin('scar'))\n");
    sh_script_tick(5.02, 0.02);
    CHECK(!sh_script_teardown_open(SH_API_TEARDOWN_ENTITY, SALT));
    CHECK(ANIM_AT(uint64_t, tree, 0xee8) == 4); /* never touch a recycled object */
    return finish();
}
