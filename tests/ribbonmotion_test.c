#include <math.h>
#include <stdio.h>
#include <string.h>
#define SH_RIBBON_MOTION_TEST
#include "../src/backend/ribbonmotion.c"

static int failures, called, same_edge, original_args;
static const float *sent_a, *sent_b, *sent_v;
static float got_a[3], got_b[3], got_v[3];

#define CHECK(x) do { if (!(x)) { puts("FAIL " #x); ++failures; } } while (0)
static int close3(const float a[3], const float b[3])
{
    return fabsf(a[0]-b[0]) < .0015f && fabsf(a[1]-b[1]) < .0015f && fabsf(a[2]-b[2]) < .0015f;
}

static struct knot { int at; float x, y; } knots[160];
static int knot_count;

static void record(void *instance, int at, const float *p, const float *q, const float *axis,
                   const float *velocity, const float *colour)
{
    (void)axis; (void)velocity; (void)colour;
    CHECK(p == q && knot_count < 160);
    if (knot_count < 160) knots[knot_count++] = (struct knot){at, p[0], p[1]};
    char *data = instance;
    int head = (*(int *)(data + 0x20) + 1) & 127;
    *(int *)(data + 0x20) = head;
    ++*(int *)(data + 0x1c);
    memcpy(data + 0x60 + head*0x78, p, sizeof(float)*3);
    *(int *)(data + 0xac + head*0x78) = at;
}

static void trail(int frame_ms, float mode, float period, float count, int until)
{
    __declspec(align(8)) char decl[0x120] = {0}, instance[0x3c68] = {0};
    *(const char **)(decl + 8) = "mods/gxrib005/sampled";
    *(const char **)(instance + 0x48) = decl;
    *(float *)(decl + 0xd4) = mode;
    *(float *)(decl + 0xdc) = period;
    *(float *)(decl + 0xe0) = count;
    *(float *)(decl + 0xe4) = mode == SH_RIBBON_DISTANCE_KNOTS ? 50 : 5;
    *(int *)(instance + 0x10) = 1000;
    *(int *)(instance + 0x2c) = -1;
    *(int *)(instance + 0x20) = -1;
    original_birth = record;
    knot_count = 0;
    for (int t = 0;; t += frame_ms) {
        if (t > until) t = until;
        float point[3] = { .1f*t, .0003f*t*t, 0 }, velocity[3] = {0};
        ribbon_birth(instance, 1000+t, point, point, NULL, velocity, NULL);
        *(int *)(instance + 0x2c) = 1000+t;
        memcpy(instance + 0x30, point, sizeof point);
        if (t == until) break;
    }
}

/* The native manager's add-point wrapper forwards equal edge pointers, then updates its last input. */
static void add_center_point(void *manager, int time, const float *point, const float *axis,
                             const float *velocity, const float *colour)
{
    char *instance = *(char **)manager;
    ribbon_birth(instance, time, point, point, axis, velocity, colour);
    *(int *)(instance + 0x2c) = time;
    memcpy(instance + 0x30, point, sizeof(float) * 3);
}

static void explicit_points(void)
{
    __declspec(align(8)) char decl[0x120] = {0}, instance[0x3c68] = {0};
    char *current = instance;
    const float points[3][3] = {{100,10,0}, {130,20,0}, {160,30,0}};
    *(const char **)(decl + 8) = "mods/gxrib005/distance";
    *(float *)(decl + 0xd4) = SH_RIBBON_DISTANCE_KNOTS;
    *(float *)(decl + 0xdc) = 20;
    *(float *)(decl + 0xe0) = 100;
    *(float *)(decl + 0xe4) = 25;
    *(const char **)(instance + 0x48) = decl;
    *(int *)(instance + 0x10) = 1000;
    original_birth = record;
    for (int scripted = 0; scripted < 2; ++scripted) {
        *(int *)(instance + 0x1c) = 0;
        *(int *)(instance + 0x20) = *(int *)(instance + 0x2c) = -1;
        knot_count = 0;
        if (scripted) {
            sh_ribbon_submit_points(&current, current, 1000, points, 3, NULL, NULL, NULL, add_center_point);
            CHECK(knot_count == 3 && knots[0].x == 100 && knots[1].x == 130 && knots[2].x == 160);
            CHECK(explicit_centerline == NULL);
        } else {
            for (int i = 0; i < 3; ++i) add_center_point(&current, 1000, points[i], NULL, NULL, NULL);
            CHECK(knot_count == 1);
        }
    }
}

static double camera_range;
static double camera(const float *point) { (void)point; return camera_range; }

typedef struct { void **methods; float origin[3]; } test_view;
typedef struct { void **methods; int ready; fx_views views; } test_world;
static unsigned char game_ready(void *w) { return (unsigned char)((test_world *)w)->ready; }
static const fx_views *game_views(void *w) { return &((test_world *)w)->views; }
static void view_pose(void *v, float *origin, float *axis)
{
    memcpy(origin, ((test_view *)v)->origin, 3*sizeof(float));
    memset(axis, 0, 9*sizeof(float));
}

static void camera_views(void)
{
    void *game_methods[106] = {0}, *view_methods[5] = {0};
    test_view nearby = {view_methods, {8,5,4}}, distant = {view_methods, {200,0,0}};
    void *both[] = {&distant, NULL, &nearby};
    test_world game = {game_methods, 1, {both,3,3}};
    float point[] = {5,1,4};
    game_methods[0x38/8] = (void *)game_ready; game_methods[0x348/8] = (void *)game_views;
    view_methods[0x20/8] = (void *)view_pose;
    CHECK(distance_to_views(&game, point) == 5);
    game.ready = 0;
    CHECK(distance_to_views(&game, point) == 0);
    game.ready = 1; game.views.count = 0;
    CHECK(distance_to_views(&game, point) == 0);
}

static void sampling(void)
{
    for (int n = 13; n <= 33; n += 20) {
        struct knot reference[33];
        trail(9, SH_RIBBON_TIMED_KNOTS, 500, (float)n, 720);
        CHECK(knot_count == n);
        memcpy(reference, knots, (size_t)n * sizeof *knots);
        trail(34, SH_RIBBON_TIMED_KNOTS, 500, (float)n, 720);
        CHECK(knot_count == n);
        for (int i = 0; i < n; ++i) {
            double t = 500.0*i/(n-1);
            CHECK(knots[i].at == 1000+(int)round(t) && knots[i].at == reference[i].at);
            CHECK(fabs(knots[i].x - .1*t) < .001);
            CHECK(fabs(knots[i].y - .0003*t*t) < .09);
            CHECK(fabs(knots[i].y - reference[i].y) < .09);
        }
        trail(11, SH_RIBBON_TIMED_KNOTS, 500, (float)n, 400);
        CHECK(knot_count == (n == 13 ? 10 : 26));
    }
    view_distance = camera;
    /* Counts differ with the source's frame-by-frame accumulation. Each insertion fills up to the new pose. */
    const int frames[] = {9, 34};
    const int near9[] = {0,54,108,153,198,243,279,315,351,387}, near34[] = {0,102,204,272,340,400};
    for (int i = 0; i < 2; ++i) {
        const int *expected = i ? near34 : near9;
        camera_range = 0;
        trail(frames[i], SH_RIBBON_DISTANCE_KNOTS, 15.748032f, 1049.86877f, 400);
        CHECK(knot_count == (i ? 6 : 10));
        for (int j = 0; j < knot_count; ++j) CHECK(knots[j].at == 1000+expected[j]);
        camera_range = 25;
        trail(frames[i], SH_RIBBON_DISTANCE_KNOTS, 15.748032f, 1049.86877f, 400);
        CHECK(knot_count == (i ? 1 : 2));
        if (!i) CHECK(knots[1].at == 1288);
        camera_range = 100;
        trail(frames[i], SH_RIBBON_DISTANCE_KNOTS, 15.748032f, 1049.86877f, 400);
        CHECK(knot_count == (i ? 1 : 2));
        if (!i) CHECK(knots[1].at == 1387);
    }
    trail(400, SH_RIBBON_DISTANCE_KNOTS, 1, 0, 400);
    CHECK(knot_count == 17 && knots[8].at == 1200 && knots[16].at == 1400);
    view_distance = NULL;
    beam_segment strip[12] = {0};
    render_list rows = {(char *)strip, 3, 12};
    const float y[] = {0, 2, 2, 0};
    for (int i = 0; i < 3; ++i) {
        strip[i].start[0] = (float)i; strip[i].end[0] = (float)i+1;
        strip[i].start[1] = y[i]; strip[i].end[1] = y[i+1];
        strip[i].u[0] = (float)i/3; strip[i].u[1] = (float)(i+1)/3;
    }
    smooth_beam(&rows, 4);
    CHECK(rows.count == 12 && strip[6].start[1] == 2.25f);
    CHECK(strip[0].u[0] == 0 && strip[11].u[1] == 1 && strip[6].u[0] == .5f);
    for (int i = 0; i < 11; ++i) CHECK(close3(strip[i].end, strip[i+1].start));
}

static __declspec(align(8)) char model[0xeb0], beams[2 * 0x3a28], nodes[2 * 0x74];
static int produce;

static void draw(void *instance, int time, void *target, const float *a, const float *b)
{
    render_list *list = (render_list *)(model + 0xe90);
    render_list *fresh = (render_list *)(beams + 0x3a28);
    (void)instance; (void)time; (void)a; (void)b;
    CHECK(target == model);
    if (!produce) return;
    ++list->count;
    fresh->data = nodes;
    fresh->count = fresh->capacity = 2;
    *(float *)(nodes + 0x4c) = 4;
    *(float *)(nodes + 0x74 + 0x4c) = 8;
}

static void widths(void)
{
    __declspec(align(8)) char decl[0x120] = {0}, instance[0x50] = {0};
    __declspec(align(8)) char earlier_node[0x74] = {0};
    const char *name = "mods/gxrib005/width";
    render_list *list = (render_list *)(model + 0xe90);
    sh_ribbon_noise *p = (sh_ribbon_noise *)(decl + 0xf4);
    *(const char **)(decl + 8) = name;
    *(void **)(instance + 0x48) = decl;
    *(int *)(instance + 0x10) = 4000;
    p->marker = SH_RIBBON_WIDTH_ENVELOPE;
    p->magic[1] = 1000;
    p->magic[3] = 1.5f;
    original_draw = draw;
    produce = 1;
    list->data = beams;
    list->capacity = 2;
    render_list *earlier = (render_list *)beams;
    earlier->data = earlier_node;
    earlier->count = earlier->capacity = 1;
    *(float *)(earlier_node + 0x4c) = 3;
    const int times[] = {4000, 4250, 4500, 5000, 6000};
    const float factors[] = {0, .375f, .75f, 1.5f, 1.5f};
    for (int i = 0; i < 5; ++i) {
        list->count = 1;
        ribbon_draw(instance, times[i], model, NULL, NULL);
        CHECK(*(float *)(nodes + 0x4c) == 4 * factors[i]);
        CHECK(*(float *)(nodes + 0x74 + 0x4c) == 8 * factors[i]);
        CHECK(*(float *)(earlier_node + 0x4c) == 3);
    }
    produce = 0;
    list->count = 1;
    ribbon_draw(instance, 4000, model, NULL, NULL);
    CHECK(*(float *)(nodes + 0x4c) == 6);
    produce = 1;
    *(const char **)(decl + 8) = "ribbon/stock";
    ribbon_draw(instance, 4000, model, NULL, NULL);
    CHECK(*(float *)(nodes + 0x4c) == 4);
    list->count = 1;
    *(const char **)(decl + 8) = name;
    p->marker = 0;
    ribbon_draw(instance, 4000, model, NULL, NULL);
    CHECK(*(float *)(nodes + 0x4c) == 4);
    list->count = 1;
    p->marker = SH_RIBBON_WIDTH_ENVELOPE;
    p->magic[3] = NAN;
    ribbon_draw(instance, 4000, model, NULL, NULL);
    CHECK(*(float *)(nodes + 0x4c) == 4);
}

static void observed(void *ribbon, int time, const float *a, const float *b, const float *axis,
                     const float *speed, const float *colour)
{
    (void)ribbon; (void)time; (void)axis; (void)colour;
    ++called;
    same_edge = a == b;
    original_args = a == sent_a && b == sent_b && speed == sent_v;
    memcpy(got_a, a, sizeof got_a);
    memcpy(got_b, b, sizeof got_b);
    memcpy(got_v, speed, sizeof got_v);
}

static void owner_fade(void)
{
    __declspec(align(8)) char decl[0x120] = {0}, instance[0x3c68] = {0};
    render_list *list = (render_list *)(model + 0xe90);
    beam_segment *strip = (beam_segment *)nodes;
    *(const char **)(decl + 8) = "mods/gxrib005/fade";
    *(const char **)(instance + 0x48) = decl;
    *(int *)(instance + 0x10) = 1000;
    *(float *)(decl + 0xd4) = SH_RIBBON_TIMED_KNOTS;
    *(float *)(decl + 0xe4) = 1;
    *(float *)(decl + 0xe8) = 400;
    *(float *)(decl + 0xec) = -750;
    original_draw = draw;
    list->data = beams;
    list->capacity = 2;
    produce = 1;
    const int times[] = {1399,1400,1500,1575,1749,1750,1900};
    const int expected[] = {255,255,182,128,1,0,0};
    for (int i = 0; i < 7; ++i) {
        list->count = 1;
        memset(nodes, 0x36, sizeof nodes);
        ribbon_draw(instance, times[i], model, NULL, NULL);
        for (int j = 0; j < 2; ++j) {
            for (int k = 0; k < 4; ++k) {
                CHECK(strip[j].tangent[k][0] == expected[i]);
                CHECK(strip[j].tangent[k][1] == 0x36);
            }
            CHECK(strip[j].colour[3] == 0x36);
        }
    }
    *(int *)instance = 1;
    list->count = 1;
    ribbon_draw(instance, 1200, model, NULL, NULL);
    CHECK(strip[0].tangent[0][0] == 0);
    *(int *)instance = 0;
    *(int *)(instance + 0x10) = 3000;
    list->count = 1;
    ribbon_draw(instance, 3000, model, NULL, NULL);
    CHECK(strip[0].tangent[0][0] == 255);
    *(float *)(decl + 0xd8) = 11;
    *(float *)(decl + 0xe8) = 350;
    *(float *)(decl + 0xec) = -1050;
    list->count = 1;
    ribbon_draw(instance, 3700, model, NULL, NULL);
    CHECK(strip[0].tangent[0][0] == 191);
}

static struct table_fixture {
    unsigned char decl[120];
    unsigned char data[560];
} path_tables[20];
static int table_reads;
static float path_eye[3];
static float path_left[64][3], path_right[64][3];
static float path_tint[64][4];
static int capture_tint;
static int path_n;

static void *test_table(const char *name)
{
    const char *suffixes[]={"_x","_y","_z","_width","_amplitude","_config","_x2","_y2","_z2","_width2","_amplitude2",
                            "_motion","_growth","_diameter","_gain","_alpha","_growth2","_camera","_radiance","_opacity"};
    ++table_reads;
    const char *suffix=strrchr(name,'_');
    for (size_t i=0;i<_countof(suffixes);++i) if (suffix && !strcmp(suffix,suffixes[i])) return path_tables[i].decl;
    return NULL;
}
static void init_table(int n,const float *values,struct table_fixture *f)
{
    char *t=(char *)f->data;
    *(char **)(f->decl+96)=t;
    *(float *)(t+8)=1;
    *(int *)(t+524)=n;
    for (int i=0;i<n;++i) { ((float *)(t+12))[i]=(float)i/(n-1); ((float *)(t+268))[i]=values[i]; }
}
static int test_eye(const float *point,float *eye)
{
    (void)point; memcpy(eye,path_eye,sizeof path_eye); return 1;
}
static void path_birth(void *instance,int at,const float *left,const float *right,const float *axis,
                       const float *velocity,const float *colour)
{
    (void)at;(void)velocity;(void)colour;(void)axis;
    CHECK(path_n<64 && left!=right);
    if (capture_tint) memcpy(path_tint[path_n],colour,sizeof path_tint[path_n]);
    memcpy(path_left[path_n],left,sizeof path_eye); memcpy(path_right[path_n++],right,sizeof path_eye);
    ++*(int *)((char *)instance+0x1c);
}
static void view_paths(void)
{
    char decl[0x120]={0},instance[128]={0};
    const char *name="mods/gxrib005/flight/test";
    const float rows[5][3]={{0,1,2},{0,0,0},{0,0,0},{1,2,-1},{0,100,200}};
    const float cfg[]={8,8,24,.1f,8,2,2,50,1000},zero[3]={0},axis[]={0,1,0,-1,0,0,0,0,1};
    const float origin[]={100,200,300};
    for(int i=0;i<5;i++) init_table(3,rows[i],&path_tables[i]);
    init_table(9,cfg,&path_tables[5]);
    *(float *)(decl+0xd4)=SH_RIBBON_LOCAL_PATH;
    memcpy(decl+8,&name,sizeof name);
    *(char **)(instance+0x48)=decl;
    *(int *)(instance+0x10)=1000;
    path_table=test_table; path_view=test_eye; original_birth=path_birth;
    memcpy(path_eye,origin,sizeof path_eye); path_eye[2]+=40;
    path_n=0; ribbon_birth(instance,1100,origin,origin,axis,zero,zero);
    CHECK(path_n==3 && *(int *)(instance+0x1c)==3);
    const float p[]={98,201,300},q[]={102,201,300};
    CHECK(close3(path_left[1],p) && close3(path_right[1],q));
    float first[3]; memcpy(first,path_left[1],sizeof first);
    path_n=0; path_eye[2]-=80; ribbon_birth(instance,1200,origin,origin,axis,zero,zero);
    CHECK(path_n==3 && *(int *)(instance+0x1c)==3 && close3(path_right[1],first));
    path_n=0; path_eye[0]+=1001; ribbon_birth(instance,1300,origin,origin,axis,zero,zero);
    CHECK(path_n==3 && !close3(path_right[1],first));
    const rb_path *profile=rb_profile(decl);
    sh_ribbon_knot before[64]={0},after[64]={0}; float v[2],v2[2];
    rb_uv(profile,123,0,before,v); rb_uv(profile,123,42,after,v2);
    CHECK(fabsf(before[2].u-before[0].u-.125f)<.0001f && fabsf(v[1]-v[0]-.125f)<.0001f);
    CHECK(before[1].u!=after[1].u || v[0]!=v2[0]);
    CHECK(before[0].flipbook == 0);
    rb_path blended = *profile;
    blended.frame_blending = 1;
    unsigned start = rb_hash(126) % 64;
    for (int ms = 0; ms < 2700; ms += 7) {
        double phase = ms * .024;
        unsigned cell = (start + (unsigned)phase) % 64;
        rb_uv(&blended,123,ms,after,v2);
        CHECK(((after[0].flipbook >> 16) & 255) == cell);
        CHECK(fabs((after[0].flipbook & 65535) / 65535. - (phase - floor(phase))) < .000009);
        CHECK(fabsf(after[0].u - (cell % 8) / 8.f) < .00001f && fabsf(v2[0] - (cell / 8) / 8.f) < .00001f);
    }
    blended.reverse_u = 1;
    blended.flip = 2;
    for (unsigned seed = 0; seed < 32; ++seed) {
        rb_uv(&blended,seed,0,after,v2);
        CHECK(after[0].u > after[2].u);
        CHECK((v2[0] > v2[1]) == ((rb_hash(seed+8) & 2) != 0));
    }
    char first_decl[sizeof decl], second_decl[sizeof decl];
    char camera_decl[sizeof decl]; memcpy(camera_decl,decl,sizeof decl);
    float camera_cfg[]={8,8,24,.1f,8,2,2,50,1000,3,3,0,0,0,0,0,16}, pivot[]={2,0,0,-8};
    init_table(17,camera_cfg,&path_tables[5]); init_table(4,pivot,&path_tables[17]);
    const rb_path *camera=rb_profile(camera_decl);
    CHECK(camera && camera->camera[3]==-8);
    if (camera) {
        sh_ribbon_knot shifted[3], unshifted[3];
        float views[3][3]={{100,242,300},{100,162,300},{100,202,300}};
        for (int view=0;view<3;view++) {
            rb_knots(camera,0,1000,0,origin,axis,views[view],shifted);
            rb_knots(profile,0,1000,0,origin,axis,views[view],unshifted);
            for (int i=0;i<3;i++) for (int j=0;j<3;j++) {
                float change=.5f*(shifted[i].left[j]+shifted[i].right[j]-unshifted[i].left[j]-unshifted[i].right[j]);
                float expected=j==1 ? (view==0 ? 8.f : view==1 ? -8.f : 0.f) : 0.f;
                CHECK(fabsf(change-expected)<.001f);
            }
        }
    }
    char facing_decl[sizeof decl]; memcpy(facing_decl,decl,sizeof decl);
    float facing_cfg[]={8,8,24,.1f,8,2,2,100,1000,3,3,0,0,0,0,0,0,0};
    const float source_tint[]={.25f,.5f,.75f,.8f};
    init_table(18,facing_cfg,&path_tables[5]);
    *(void **)(instance+0x48)=facing_decl;
    capture_tint=1;
    for (int sample=0;sample<3;sample++) {
        const float y[]={0,30,40}, z[]={40,40,1};
        path_eye[0]=100; path_eye[1]=201+y[sample]; path_eye[2]=300+z[sample];
        path_n=0;
        ribbon_birth(instance,1200,origin,origin,axis,zero,source_tint);
        CHECK(path_n==3);
        float gain=z[sample]/sqrtf(y[sample]*y[sample]+z[sample]*z[sample]+4.f);
        for (int channel=0;channel<4;channel++)
            CHECK(fabsf(path_tint[1][channel]-source_tint[channel]*gain)<.0002f);
    }
    char plateau_decl[sizeof decl]; memcpy(plateau_decl,decl,sizeof decl);
    facing_cfg[17]=.5f; init_table(18,facing_cfg,&path_tables[5]);
    *(void **)(instance+0x48)=plateau_decl;
    path_eye[1]=231; path_eye[2]=340; path_n=0;
    ribbon_birth(instance,1200,origin,origin,axis,zero,source_tint);
    for (int channel=0;channel<4;channel++) CHECK(path_tint[1][channel]==source_tint[channel]);
    capture_tint=0; *(void **)(instance+0x48)=decl;
    memcpy(first_decl,decl,sizeof decl); memcpy(second_decl,decl,sizeof decl);
    float segmented[]={8,8,24,.1f,8,2,2,50,1000,126,133,0,0,2,543};
    init_table(15,segmented,&path_tables[5]);
    for (int c=0;c<5;++c) {
        float samples[126];
        for (int i=0;i<126;i++) samples[i]=c==0?(float)i:c==3?1:c==4?2:0;
        init_table(63,samples,&path_tables[c]); init_table(63,samples+63,&path_tables[6+c]);
    }
    const rb_path *first_path=rb_profile(first_decl);
    CHECK(first_path && first_path->visible==124);
    segmented[9]=12; segmented[11]=121; segmented[12]=2; segmented[13]=0;
    init_table(15,segmented,&path_tables[5]);
    for (int c=0;c<5;++c) {
        float samples[12];
        for (int i=0;i<12;i++) samples[i]=c==0?(float)(121+i):c==3?1:c==4?2:0;
        init_table(12,samples,&path_tables[c]);
    }
    const rb_path *second_path=rb_profile(second_decl);
    CHECK(second_path && second_path->visible==10);
    if (first_path && second_path) {
        sh_ribbon_knot a[RB_PATH_KNOTS], b[RB_PATH_KNOTS];
        unsigned sa=rb_seed(instance,first_path), sb=rb_seed(instance,second_path);
        rb_knots(first_path,sa,1300,300,origin,axis,path_eye,a); rb_knots(second_path,sb,1300,300,origin,axis,path_eye,b);
        rb_uv(first_path,sa,300,a,v); rb_uv(second_path,sb,300,b,v2);
        CHECK(sa==sb && close3(a[123].left,b[2].left) && close3(a[123].right,b[2].right));
        CHECK(a[123].u==b[2].u && v[0]==v2[0] && v[1]==v2[1]);
    }
    char finite_decl[sizeof decl]; memcpy(finite_decl,decl,sizeof decl);
    float finite_cfg[]={8,8,32,.1f,8,2,2,50,1000,3,3,0,0,0,0,2}, motion[]={1.25f,0,0,0,0};
    init_table(16,finite_cfg,&path_tables[5]); init_table(5,motion,&path_tables[11]);
    for(int i=0;i<5;i++) init_table(3,rows[i],&path_tables[i]);
    float ramp[]={1,1,0,1.25f,0,1,0}, sharp[]={1,1,.587f,.589f,0,1,4};
    for(int i=12;i<16;i++) init_table(7,ramp,&path_tables[i]);
    init_table(7,sharp,&path_tables[13]);
    float long_law[62]={1,13}, extra[]={0,1.25f,0,1,0};
    for (int i=0;i<12;++i) { float *f=long_law+2+5*i; f[1]=f[2]=f[3]=1; }
    init_table(62,long_law,&path_tables[12]); init_table(5,extra,&path_tables[16]);
    const rb_path *finite=rb_profile(finite_decl);
    CHECK(finite && finite->finite);
    if (finite) {
        CHECK(rb_track(finite,1,586)==0 && fabsf(rb_track(finite,1,588)-.875f)<.0001f &&
              rb_track(finite,1,590)==1 && rb_track(finite,2,625)==.5f && rb_track(finite,3,1500)==1);
        CHECK(rb_track(finite,0,625)==.5f);
        sh_ribbon_knot at_birth[RB_PATH_KNOTS];
        memcpy(path_eye,origin,sizeof path_eye); path_eye[2]+=40;
        rb_knots(finite,0,1000,0,origin,axis,path_eye,at_birth);
        CHECK(close3(at_birth[0].left,origin) && close3(at_birth[2].right,origin));
    }
    char glowing[sizeof decl]; memcpy(glowing,decl,sizeof decl);
    float glow_cfg[17], gains[]={7.5f,3.f,0.f,2.f}, opacity[]={0.f,.25f,1.f};
    memcpy(glow_cfg,finite_cfg,sizeof finite_cfg); glow_cfg[16]=32+64;
    init_table(17,glow_cfg,&path_tables[5]);
    init_table(4,gains,&path_tables[18]); init_table(3,opacity,&path_tables[19]);
    *(void **)(instance+0x48)=glowing;
    path_n=0; capture_tint=1;
    ribbon_birth(instance,1625,origin,origin,axis,zero,source_tint);
    CHECK(path_n==3);
    for (int ch=0;ch<3;ch++) {
        float ratio=(1+gains[ch]*.5f)/(1+gains[ch]);
        CHECK(fabsf(path_tint[1][ch]-source_tint[ch]*.5f*.25f*ratio*ratio)<1.e-5f);
    }
    CHECK(fabsf(path_tint[1][3]-source_tint[3]*.5f*.25f)<1.e-5f);
    init_table(16,finite_cfg,&path_tables[5]);
    char active[100][sizeof decl];
    for (int i=0;i<100;++i) { memcpy(active[i],finite_decl,sizeof decl); CHECK(rb_profile(active[i])!=NULL); }
    int reads_before=table_reads;
    for (int i=0;i<100;++i) CHECK(rb_profile(active[i])!=NULL);
    CHECK(table_reads==reads_before);
    rb_cache *cache=FlsGetValue(rb_cache_slot);
    rb_sweep(cache,GetTickCount64()+5100,0);
    for (size_t i=0;i<_countof(cache->buckets);++i) CHECK(!cache->buckets[i]);
    path_table=NULL; path_view=NULL;
}

int main(void)
{
    owner_fade();
    __declspec(align(8)) unsigned char decl[0x120] = {0}, instance[0x50] = {0};
    sh_ribbon_noise m = { .01905f, SH_RIBBON_NOISE, 1.0f, { .191f/.01905f, .100f/.01905f, .85f/.01905f, 1 } };
    const float centre[] = {-460, -1944, 80}, moving[] = {10, 100, 20}, a[] = {-460,-1945,80}, b[] = {-460,-1943,80};
    const float normal[] = {4.018821f,-1.065205f,-9.534164f}, initial[] = {-1.886745f,-.546484f,-3.280557f};
    float offset[3], drift[3], zero[3] = {0}, expected[3], edge[3];
    const char *name = "mods/gxrib005/swipe";
    uint32_t spawn = 0x1234;
    int i;
    CHECK(sh_ribbon_motion_owned(name));
    CHECK(!sh_ribbon_motion_owned("ai/tyrant/swipe"));
    CHECK(!sh_ribbon_motion_owned("mods/"));
    CHECK(!sh_ribbon_motion_owned("mods/gxrib005/"));
    CHECK(!sh_ribbon_motion_owned("mods/wrong/smoke"));
    CHECK(sh_ribbon_motion_sample(&m, centre, spawn, 375, 0, offset, drift));
    CHECK(close3(offset, zero) && close3(drift, normal));
    m.marker = SH_RIBBON_NOISE_AT_BIRTH;
    CHECK(sh_ribbon_motion_sample(&m, centre, spawn, 375, 1, offset, drift));
    CHECK(close3(offset, initial) && close3(drift, initial));
    m.velocity = 2;
    CHECK(sh_ribbon_motion_sample(&m, centre, spawn, 375, 0, offset, drift));
    for (i = 0; i < 3; ++i) expected[i] = normal[i] * 2;
    CHECK(close3(offset, normal) && close3(drift, expected));

    original_birth = observed;
    memcpy(instance + 0x10, &spawn, sizeof spawn);
    *(int *)(instance + 0x1c) = 1;
    *(void **)(instance + 0x48) = decl;
    memcpy(decl + 8, &name, sizeof name);
    memcpy(decl + 0xf4, &m, sizeof m);
    sent_a = a; sent_b = b; sent_v = moving;
    ribbon_birth(instance, 375, a, b, NULL, moving, NULL);
    CHECK(called == 1 && !same_edge && !original_args);
    for (i = 0; i < 3; ++i) {
        expected[i] = moving[i] + 2*normal[i];
        edge[i] = a[i] + normal[i];
    }
    CHECK(close3(got_v, expected) && close3(got_a, edge));
    for (i = 0; i < 3; ++i) edge[i] = b[i] + normal[i];
    CHECK(close3(got_b, edge));
    sent_b = sent_a = centre;
    m.marker = SH_RIBBON_NOISE;
    memcpy(decl + 0xf4, &m, sizeof m);
    ribbon_birth(instance, 375, centre, centre, NULL, moving, NULL);
    CHECK(called == 2 && same_edge && close3(got_a, centre) && close3(got_v, expected));

    name = "ribbon/stock";
    memcpy(decl + 8, &name, sizeof name);
    ribbon_birth(instance, 375, centre, centre, NULL, moving, NULL);
    CHECK(called == 3 && original_args);
    name = "mods/gxrib005/ordinary";
    memcpy(decl + 8, &name, sizeof name);
    m.marker = 0;
    memcpy(decl + 0xf4, &m, sizeof m);
    ribbon_birth(instance, 375, centre, centre, NULL, moving, NULL);
    CHECK(called == 4 && original_args);
    m.marker = SH_RIBBON_NOISE;
    m.magic[2] = NAN;
    memcpy(decl + 0xf4, &m, sizeof m);
    ribbon_birth(instance, 375, centre, centre, NULL, moving, NULL);
    CHECK(called == 5 && original_args);
    {
        static char model[0xea0], records[0x3a28 * 2];
        beam_segment first[2] = {0}, next[2] = {0};
        sh_ribbon_knot knots[3] = {0};
        float v[] = {.25f, .375f};
        *(render_list *)(model+0xe90) = (render_list){records, 2, 2};
        *(render_list *)records = (render_list){(char *)first, 2, 2};
        *(render_list *)(records+0x3a28) = (render_list){(char *)next, 2, 2};
        CHECK(sh_ribbon_segment_count(model, 1) == 2);
        CHECK(sh_ribbon_segment_count(model, 2) == 0);
        knots[0].u = .5f; knots[1].u = .55f; knots[2].u = .625f;
        CHECK(sh_ribbon_strip_uv(model, 1, knots, 3, v));
        CHECK(first[0].u[0] == 0 && next[0].u[0] == .5f && next[1].u[0] == .55f && next[1].u[1] == .625f);
        CHECK(next[0].v[0] == .25f && next[1].v[1] == .375f);
        knots[0].flipbook = knots[1].flipbook = sh_ribbon_frame(63,.5f);
        knots[1].width = -3.f; knots[2].width = 6.f;
        CHECK(sh_ribbon_strip_uv(model, 1, knots, 3, v));
        for (int i=0;i<4;i++) CHECK(next[0].tangent[i][0]==63 && next[1].tangent[i][1]==128 && next[1].tangent[i][2]==0);
        for (int j=0;j<4;j++) {
            CHECK(next[0].tangent[j][3] == (j<2 ? 128 : 1));
            CHECK(next[1].tangent[j][3] == (j<2 ? 64 : 255));
        }
        CHECK(!sh_ribbon_strip_uv(model, 0, knots, 3, v));
        /* Subdivided arc ribbons (strip->count > count - 1) interpolate UVs across segments. */
        knots[0].u = .5f; knots[1].u = .6f;
        CHECK(sh_ribbon_strip_uv(model, 1, knots, 2, v));
        CHECK(fabsf(next[0].u[0] - .5f) < 1e-6f && fabsf(next[0].u[1] - .55f) < 1e-6f);
        CHECK(fabsf(next[1].u[0] - .55f) < 1e-6f && fabsf(next[1].u[1] - .6f) < 1e-6f);
        {
            sh_ribbon_knot knots4[4] = {0};
            CHECK(!sh_ribbon_strip_uv(model, 1, knots4, 4, v));
        }
        *(render_list *)(records+0x3a28) = (render_list){(char *)next, 0, 2};
        CHECK(sh_ribbon_segment_count(model, 1) == 0);
        *(render_list *)(records+0x3a28) = (render_list){NULL, 2, 2};
        CHECK(sh_ribbon_segment_count(model, 1) == 0);
        *(render_list *)(records+0x3a28) = (render_list){(char *)next, 3, 2};
        CHECK(sh_ribbon_segment_count(model, 1) == 0);
    }
    widths();
    camera_views();
    sampling();
    explicit_points();
    view_paths();
    puts(failures ? "ribbonmotion_test: FAIL" : "ribbonmotion_test: PASS");
    return failures != 0;
}
