#define PHYSICS_FIXTURE
#include "script_api_physics_math_test.c"

static int cast(const ph_query *q, ph_trace *t)
{
    t->fraction=0.25f;
    t->contact.contents=q->mask;
    t->contact.surface_type=q->rotate;
    t->contact.surface_flags=q->box;
    t->contact.feature=q->count;
    t->contact.body=-4;
    t->contact.spawn_id=g_ents[0].id;
    t->contact.normal[2]=1;
    memcpy(t->end,q->start,12);
    return 1;
}
static int visible(const float *v) { return v[0]>1; }
static int material(const char *name, ph_surface *v)
{
    v->contents=42; v->flags=16; v->type=7;
    return !strcmp(name,"stone");
}
static int global_field(lua_State *L, const char *path)
{
    lua_pushboolean(L,!strcmp(path,"clip.world.enabled"));
    return 1;
}
static void feature(lua_State *L, const ph_contact *c, void *ent)
{
    (void)c;
    CHECK(ent==g_ents);
    lua_pushstring(L,"stone"); lua_setfield(L,-2,"material");
}

int sh_physics_clip_read_polygon(void *model, int feature, float (*out)[5], int cap);

typedef struct {
    const void *const *vt;
    int count;
    int pad0;
    float (*points)[5];
    int capacity;
    int pad1;
} test_winding;

static unsigned char fake_get_polygon(void *model, int feature, void *w)
{
    test_winding *tw = (test_winding *)w;
    void (*clear_fn)(void *) = (void (*)(void *))(tw->vt ? tw->vt[1] : NULL);
    unsigned char (*realloc_fn)(void *, int, unsigned char) =
        (unsigned char (*)(void *, int, unsigned char))(tw->vt ? tw->vt[2] : NULL);
    (void)model;
    CHECK(feature == 7 && clear_fn != NULL && realloc_fn != NULL);
    tw->count = 99;
    clear_fn(tw);
    CHECK(tw->count == 0 && tw->capacity == 255 && realloc_fn(tw, 300, 1) == 0);
    for (int i = 0; i < 3; i++) {
        tw->points[i][0] = (float)(i + 1);
        tw->points[i][1] = (float)(i + 2);
        tw->points[i][2] = (float)(i + 3);
        tw->count++;
    }
    return 1;
}

#ifndef PHYSICS_WORLD
int main(void)
{
    static const ph_engine adapter={NULL,cast,material,visible,global_field,feature};
    {
        const void *vt[23] = {0};
        struct { const void *const *vt; } fake_model = { vt };
        float pts[255][5] = {{0}};
        vt[22] = (const void *)fake_get_polygon;
        CHECK(sh_physics_clip_read_polygon(&fake_model, 7, pts, 255) == 3);
        CHECK(pts[2][0] == 3.0f && pts[2][1] == 4.0f && pts[2][2] == 5.0f);
    }
    start_physics(&k_engine);
    ph_host=&adapter;
    verify("local r=physics.trace_box(z,u,-u,u,{ignore={e,ent(0)},mask='CONTENTS_WATER'})\n"
           "assert(r.material=='stone' and r.entity==ent(0) and r.joint==3 and r.fraction==0.25)\n"
           "assert(r.content_flags==4 and r.model_feature==2 and r.surface_flags==1)\n"
           "r=physics.sweep_rotation(z,u,u,25,{mins=-u,maxs=u})\n"
           "assert(r.surface_type==1 and r.surface_flags==1)\n"
           "assert(physics.point_contents(e,{mask=17})==17 and physics.box_contents(z,u,{mask=3})==3)\n"
           "assert(physics.in_pvs(e) and not physics.in_pvs(z))\n"
           "assert(physics.world('clip.world.enabled') and not pcall(physics.world,'other.field'))\n"
           "assert(physics.material_surface('stone').content_flags==42 and not physics.material_surface('unknown'))\n"
           "assert(not pcall(physics.sweep_rotation,z,u,z,25) and not pcall(physics.box_contents,u,z))\n"
           "assert(not pcall(physics.trace_box,z,u,z,u,{junk=1}))");
    sh_script_map_end();
    return g_fail;
}
#endif
