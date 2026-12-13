#include "../src/backend/grid_room.h"
#include "../src/backend/grid_room_decl.h"
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void close_to(float a, float b) { assert(fabsf(a-b) < .005f); }
static void put32(unsigned char *p, uint32_t v)
{ p[0]=(unsigned char)(v>>24); p[1]=(unsigned char)(v>>16); p[2]=(unsigned char)(v>>8); p[3]=(unsigned char)v; }
static void putf(unsigned char *p, float v) { uint32_t b; memcpy(&b,&v,4); put32(p,b); }
static float getf(const unsigned char *p)
{ uint32_t b=(uint32_t)p[0]<<24|(uint32_t)p[1]<<16|(uint32_t)p[2]<<8|p[3]; float f; memcpy(&f,&b,4); return f; }

static void geometry(void)
{
    const sh_grid_size sizes[] = {
        {SH_GRID_MODERN,{1536,1024,512}}, {SH_GRID_MODERN,{16384,15360,16384}},
        {SH_GRID_CLASSIC,{512,768,384}}, {SH_GRID_CLASSIC,{16384,12288,8192}}
    };
    unsigned i, axis, j;
    for (i=0;i<sizeof sizes/sizeof sizes[0];++i) {
        sh_grid_warp w; sh_grid_size parsed; char name[100];
        assert(sh_grid_warp_init(&sizes[i],&w));
        assert(sh_grid_name(&sizes[i],name,sizeof name));
        assert(sh_grid_parse_name(name,&parsed));
        assert(parsed.kind==sizes[i].kind && !memcmp(parsed.xyz,sizes[i].xyz,sizeof parsed.xyz));
        for (axis=0;axis<3;++axis) {
            float previous=sh_grid_coordinate(&w,axis,-20000);
            for (j=1;j<=40000;++j) {
                float v=sh_grid_coordinate(&w,axis,(float)j-20000);
                assert(v>previous); previous=v;
            }
        }
        /* All four corners of each opening must undergo one rigid translation. */
        for (axis=0;axis<2;++axis) {
            unsigned side, corner;
            if (sizes[i].kind==SH_GRID_MODERN && axis==0) continue;
            for (side=0;side<2;++side) {
                float delta[3]={0,0,0};
                for (corner=0;corner<4;++corner) {
                    float p[3],q[3],half=sizes[i].kind==SH_GRID_MODERN?256.0f:128.0f;
                    p[axis]=sizes[i].kind==SH_GRID_MODERN?(side?3840.0f:-1280.0f):(side?1280.0f:-1280.0f);
                    p[1-axis]=corner&1?half:-half;
                    p[2]=corner&2?(sizes[i].kind==SH_GRID_MODERN?256.0f:192.0f):0;
                    sh_grid_point(&w,p,q);
                    for(j=0;j<3;++j) {
                        if(!corner)delta[j]=q[j]-p[j];
                        close_to(q[j]-p[j],delta[j]);
                    }
                }
            }
        }
    }
    {
        sh_grid_warp a,b; float point[3]={-2560,3840,3392}, before[3],after[3];
        assert(sh_grid_warp_init(&sizes[0],&a)); sh_grid_point(&a,point,before);
        assert(sh_grid_warp_init(&sizes[1],&b)); sh_grid_point(&a,point,after);
        assert(!memcmp(before,after,sizeof before));
        assert(sh_grid_coordinate(&a,0,-2560)!=sh_grid_coordinate(&b,0,-2560));
    }
}

static void identities(void)
{
    const char *bad[] = {
        "maps/modules/ind_dlc/ind_big_blank_room_4x", "maps/modules/classic/classic_blank_room_extra",
        "maps/modules/smpgrid/v1/m/1536_1024_512/../other", "maps/modules/smpgrid/v1/m/01536_1024_512",
        "maps/modules/smpgrid/v1/m/1536_1024_512.decl.extra", "maps/modules/smpgrid/v2/m/1536_1024_512",
        "maps/modules/smpgrid/v1/m/999999999999999_1024_512", "maps/modules/smpgrid/v1/m/512_512_128",
        "maps/modules/smpgrid/v1/m/1536_-1_512", "maps/modules/smpgrid/v1/m/1536_1024_nan"
    };
    sh_grid_size s; sh_grid_warp w; unsigned i; char tiny[2];
    for(i=0;i<sizeof bad/sizeof bad[0];++i) {
        assert(!sh_grid_stock_kind(bad[i])); assert(!sh_grid_parse_name(bad[i],&s));
    }
    assert(sh_grid_stock_kind("maps/modules/classic/classic_blank_room.decl")==SH_GRID_CLASSIC);
    assert(sh_grid_default(SH_GRID_MODERN,&s));
    assert(!sh_grid_name(&s,tiny,sizeof tiny) && !tiny[0]);
    s.xyz[2]=20000; assert(sh_grid_warp_init(&s,&w));
    s.xyz[2]=32768; assert(!sh_grid_warp_init(&s,&w));
    {float requested[]={-10,500,20000};
        assert(sh_grid_clamp(SH_GRID_MODERN,requested,&s));
        assert(s.xyz[0]==864&&s.xyz[1]==500&&s.xyz[2]==20000&&sh_grid_warp_init(&s,&w));
        assert(sh_grid_clamp(SH_GRID_CLASSIC,requested,&s));
        assert(s.xyz[0]==416&&s.xyz[1]==500&&s.xyz[2]==20000&&sh_grid_warp_init(&s,&w));
        requested[0]=requested[1]=requested[2]=1e20f;
        assert(sh_grid_clamp(SH_GRID_MODERN,requested,&s));
        assert(s.xyz[0]==65342&&s.xyz[1]==62846&&s.xyz[2]==32767);
        requested[0]=INFINITY;assert(!sh_grid_clamp(SH_GRID_MODERN,requested,&s));
        assert(!sh_grid_clamp(SH_GRID_NONE,requested,&s));
    }
}

static void lights(void)
{
    sh_grid_size s={SH_GRID_MODERN,{1536,1024,512}}; sh_grid_warp w;
    float p[3]={0,1264,1436},r[3]={3535.165527f,3459.952637f,2556.275879f},c[3]={0,0,1568};
    float o[3],nr[3],nc[3];
    assert(sh_grid_warp_init(&s,&w)); assert(sh_grid_light_axes(&w,p,r,c,NULL,1,o,nr,nc));
    close_to(o[1],1276.8f); close_to(o[2]+nc[2],348);
    close_to(nr[0],1060.5496581f); assert(o[2]>0 && o[2]<464 && nr[2]>0);
    r[0]=-1; assert(!sh_grid_light_axes(&w,p,r,c,NULL,1,o,nr,nc));
}

static void near_rel(float a, float b) { assert(fabsf(a-b) <= .0005f*fmaxf(1,fabsf(b))); }

/* Synthetic modern-room light fixture with the stock geometry roles: a probe,
 * a quarter-turn static point light, an unrotated fill light and the
 * roof-anchored dynamic point. Values are illustrative, not game data. */
static const char light_module[] =
    "{edit={module={name=\"modules/ind_dlc/ind_totally_blank_room_4x.map\";"
    "bounds={b={b[0]={x=-2560;y=-1280;z=0;}b[1]={x=2560;y=3840;z=3392;}}}"
    "portals={num=0;}entities={num=5;"
    "item[0]={name=\"probe_a\";text=\"{inherit=\\\"light/probe\\\";edit={spawnPosition={y=1248;z=1659;}lightRadius={x=2696;y=2699;z=1850;}}}\";}"
    "item[1]={name=\"point_turned\";text=\"{inherit=\\\"light/point\\\";edit={spawnPosition={x=2;y=1264;z=1600;}"
        "spawnOrientation={mat={mat[0]={x=0;y=-1;}mat[1]={x=1;y=0;}}}lightRadius={x=2500;y=2900;z=2300;}maxShadowVisibleRange=2500;}}\";}"
    "item[2]={name=\"point_fill\";text=\"{inherit=\\\"light/point\\\";edit={spawnPosition={x=-1280;z=1600;}lightRadius={x=1536;y=1536;z=2048;}}}\";}"
    "item[3]={name=\"room_light\";text=\"{inherit=\\\"snapmaps/light/dynamic_point\\\";edit={spawnPosition={y=1264;z=1436;}"
        "lightRadius={x=3535;y=3460;z=2556;}lightCenter={z=1568;}maxVisibleRange=10000;maxShadowVisibleRange=6000;}}\";}"
    "item[4]={name=\"not_a_light\";text=\"{inherit=\\\"info/cover\\\";edit={spawnPosition={x=-1024;}}}\";}"
    "}}}}";

static const sh_grid_builtin_light *find_light(const sh_grid_builtin_light *l, size_t n, const char *name)
{ size_t i; for (i=0;i<n;++i) if (!strcmp(l[i].name,name)) return &l[i]; assert(0); return NULL; }

static void light_cases(void)
{
    sh_grid_size stock, s; sh_grid_warp w;
    const float p[3]={0,1264,1436}, r[3]={3535,3460,2556}, c[3]={0,0,1568};
    float o[3], nr[3], nc[3];
    sh_grid_default(SH_GRID_MODERN,&stock);
    /* Stock size is the identity, including the roof anchor. */
    assert(sh_grid_warp_init(&stock,&w)&&sh_grid_light_axes(&w,p,r,c,NULL,1,o,nr,nc));
    near_rel(o[1],1264); near_rel(o[2],1436); near_rel(nr[0],3535); near_rel(nr[2],2556); near_rel(nc[2],1568);
    /* X only: X coverage doubles, height and depth are untouched. */
    s=stock; s.xyz[0]=10240; assert(sh_grid_warp_init(&s,&w)&&sh_grid_light_axes(&w,p,r,c,NULL,1,o,nr,nc));
    near_rel(nr[0],7070); near_rel(nr[1],3460); near_rel(nr[2],2556); near_rel(o[2]+nc[2],3004);
    /* Y only: depth scales about the modern Y pivot 1280. */
    s=stock; s.xyz[1]=2560; assert(sh_grid_warp_init(&s,&w)&&sh_grid_light_axes(&w,p,r,c,NULL,1,o,nr,nc));
    near_rel(o[1],1272); near_rel(nr[1],1730); near_rel(nr[0],3535); near_rel(o[2]+nc[2],3004);
    /* Z only: height follows the interior (height-48), the effective point
     * keeps its 340-unit stock clearance below the ceiling. */
    s=stock; s.xyz[2]=6736; assert(sh_grid_warp_init(&s,&w)&&sh_grid_light_axes(&w,p,r,c,NULL,1,o,nr,nc));
    near_rel(o[2],2872); near_rel(nr[2],5112); near_rel(nr[0],3535); near_rel(o[2]+nc[2],6688-340);
    /* All three axes together equal the per-axis composition. */
    s.xyz[0]=10240; s.xyz[1]=2560; assert(sh_grid_warp_init(&s,&w)&&sh_grid_light_axes(&w,p,r,c,NULL,1,o,nr,nc));
    near_rel(nr[0],7070); near_rel(nr[1],1730); near_rel(nr[2],5112); near_rel(o[1],1272); near_rel(o[2]+nc[2],6348);
    /* Shrink below stock: the clearance is limited to a quarter of the height. */
    s.xyz[0]=864; s.xyz[1]=272; s.xyz[2]=432; assert(sh_grid_warp_init(&s,&w)&&sh_grid_light_axes(&w,p,r,c,NULL,1,o,nr,nc));
    assert(o[2]>0&&o[2]<384&&o[2]+nc[2]<384); near_rel(o[2]+nc[2],384-96); near_rel(nr[0],3535.f*864/5120);
    /* Extreme: the format maximum still yields finite, contained geometry. */
    assert(sh_grid_maximum(SH_GRID_MODERN,&s)&&sh_grid_warp_init(&s,&w)&&sh_grid_light_axes(&w,p,r,c,NULL,1,o,nr,nc));
    near_rel(o[2]+nc[2],32719-340); assert(nr[0]>40000&&o[1]>-30000&&o[1]<33000);
    /* Classic: no pivot offset, no ceiling margin, no anchor. */
    sh_grid_default(SH_GRID_CLASSIC,&s); s.xyz[2]=4096;
    {const float cp[3]={0,0,1024},cr[3]={1296,1296,1040},cc[3]={0,0,0};
        assert(sh_grid_warp_init(&s,&w)&&sh_grid_light_axes(&w,cp,cr,cc,NULL,0,o,nr,nc));
        near_rel(o[2],2048); near_rel(nr[2],2080); near_rel(nr[0],1296); near_rel(nc[2],0);}
    /* A quarter-turn light's X extent follows room Y and vice versa. */
    {const float axis[9]={0,-1,0, 1,0,0, 0,0,1},pr[3]={2500,2900,2300},zero[3]={0,0,0},pp[3]={2,1264,1600};
        s=stock; s.xyz[0]=10240; assert(sh_grid_warp_init(&s,&w));
        assert(sh_grid_light_axes(&w,pp,pr,zero,axis,0,o,nr,nc));
        near_rel(nr[0],2500); near_rel(nr[1],5800); near_rel(nr[2],2300);
        s=stock; s.xyz[1]=2560; assert(sh_grid_warp_init(&s,&w)&&sh_grid_light_axes(&w,pp,pr,zero,axis,0,o,nr,nc));
        near_rel(nr[0],1250); near_rel(nr[1],2900);
        {const float bad[9]={2,0,0, 0,1,0, 0,0,1}; assert(!sh_grid_light_axes(&w,pp,pr,zero,bad,0,o,nr,nc));}}
    /* Distance cutoffs grow with the largest ratio and never shrink. */
    s=stock; s.xyz[2]=432; near_rel(sh_grid_light_range_scale(&s),1);
    s.xyz[0]=20480; near_rel(sh_grid_light_range_scale(&s),4);
}

/* Map load and live resize must converge: the generated variant declaration
 * (what a saved map loads and Play spawns) carries exactly the values the
 * editor writes when the same room is resized. */
static void light_convergence(void)
{
    const sh_grid_size sizes[] = {
        {SH_GRID_MODERN,{10240,5120,3392}}, {SH_GRID_MODERN,{5120,2560,3392}},
        {SH_GRID_MODERN,{5120,5120,6736}}, {SH_GRID_MODERN,{16384,15360,16384}},
        {SH_GRID_MODERN,{864,272,432}}, {SH_GRID_MODERN,{5120,5120,3392}}
    };
    sh_grid_size stock; unsigned i, k, a;
    sh_grid_default(SH_GRID_MODERN,&stock);
    for (i=0;i<sizeof sizes/sizeof sizes[0];++i) {
        sh_grid_builtin_light resize[16], loaded[16]; size_t n=0, m=0, bytes; char *variant;
        assert(sh_grid_decl_lights(&sizes[i],light_module,strlen(light_module),resize,16,&n));
        assert(n==4); /* probe, two static points, dynamic point; cover ignored */
        variant=sh_grid_decl(&sizes[i],light_module,strlen(light_module),0,NULL,NULL,&bytes);
        assert(variant);
        assert(sh_grid_decl_light_values(variant,bytes,loaded,16,&m)&&m==n);
        for (k=0;k<n;++k) {
            const sh_grid_builtin_light *l=find_light(loaded,m,resize[k].name);
            assert(!strcmp(l->inherit,resize[k].inherit)&&l->has_radius==resize[k].has_radius);
            for (a=0;a<3;++a) {
                near_rel(l->origin[a],resize[k].origin[a]);
                near_rel(l->radius[a],resize[k].radius[a]);
                assert(l->origin[a]==resize[k].origin[a]&&l->radius[a]==resize[k].radius[a]);
                assert(l->center[a]==resize[k].center[a]);
            }
            assert(l->visible_range==resize[k].visible_range&&l->shadow_range==resize[k].shadow_range);
        }
        {const sh_grid_builtin_light *t=find_light(resize,n,"point_turned");
            near_rel(t->radius[0],2500.f*sizes[i].xyz[1]/5120); near_rel(t->radius[1],2900.f*sizes[i].xyz[0]/5120);}
        free(variant);
    }
}

/* Flight volumes. The engine boxes a volume/flight entity as its origin plus and minus half its clip bounds' size,
 * moves a flyer to the nearest box as it spawns, and flies only where boxes overlap. The layouts are the installed
 * rooms' (origin, half extents); no game bytes are stored. A resized box follows the room warp, and a face near
 * the shell keeps the smaller of its stock and its warped distance from the wall. */
typedef struct flight { float origin[3], half[3]; } flight;
static const flight modern_flight[] = {
    {{1208,104,1644},{1224,1192,1556}}, {{-1208,104,1644},{1224,1192,1556}},
    {{1208,2456,1644},{1224,1192,1556}}, {{-1208,2456,1644},{1224,1192,1556}},
    {{0,3744,96},{8,128,8}}, {{0,-1184,96},{8,128,8}}
};
static const flight classic_flight[] = {
    {{536,536,1472},{552,552,480}}, {{-536,536,1472},{552,552,480}},
    {{-536,-536,1472},{552,552,480}}, {{536,-536,1472},{552,552,480}},
    {{536,536,556},{552,552,468}}, {{-536,536,556},{552,552,468}},
    {{-536,-536,556},{552,552,468}}, {{536,-536,556},{552,552,468}},
    {{0,1184,96},{8,128,8}}, {{0,-1184,96},{8,128,8}}, {{1184,0,96},{128,8,8}}, {{-1184,0,96},{128,8,8}}
};
static int flight_near(float a, float b) { return fabsf(a-b) <= .02f + 6e-6f*fmaxf(fabsf(a),fabsf(b)); }
/* Where a stock face belongs in the resized room, from the shell's own planes. */
static float flight_expect(const sh_grid_warp *w, unsigned a, float v)
{
    const sh_grid_axis *x=&w->axis[a]; float low=x->source[0], high=x->source[x->count-1];
    float new_low=x->target[0], new_high=x->target[x->count-1], warped=sh_grid_coordinate(w,a,v);
    float gap=fminf(high-v,v-low), wall=high-v<v-low?new_high:new_low, side=high-v<v-low?-1.f:1.f, warped_gap;
    if (gap >= (high-low)*.25f) return warped;                    /* the room's middle: the room warp */
    warped_gap=(warped-wall)*side;
    return wall+side*fminf(gap,warped_gap);                       /* the shell: never farther than in the stock room */
}
/* The box the engine builds: the resized entity's origin and half the size of the warped clip model's bounds. */
static void engine_box(const sh_grid_warp *room, const flight *f, const float offset[3], float lo[3], float hi[3])
{
    unsigned char src[69]={0}, out[69]; float bounds[6], center[3], warped[6]; sh_grid_warp local; unsigned a;
    for (a=0;a<3;++a) { bounds[a]=offset[a]-f->half[a]; bounds[a+3]=offset[a]+f->half[a]; }
    assert(sh_grid_flight_box(room,f->origin,bounds,center,&local));
    memcpy(src,"BCM8",4); memcpy(src+65,"BCM8",4);
    for (a=0;a<6;++a) putf(src+25+a*4,bounds[a]);
    assert(sh_grid_bcm_bounds(src,sizeof src,warped) && !memcmp(warped,bounds,sizeof bounds));
    assert(sh_grid_bcm(&local,src,sizeof src,out) && sh_grid_bcm_bounds(out,sizeof out,warped));
    for (a=0;a<3;++a) {
        float half=(warped[a+3]-warped[a])*.5f;
        /* The clip model stays centered on its origin, so no part of the box depends on the offset the engine drops. */
        assert(flight_near(warped[a]+warped[a+3],0));
        lo[a]=center[a]-half; hi[a]=center[a]+half;
    }
}
static void flight_layout(sh_grid_kind kind, const flight *volumes, unsigned count,
                          const sh_grid_size *sizes, unsigned size_count)
{
    static const float offsets[2][3] = {{0,0,0},{37,-21,5}};
    sh_grid_size stock; unsigned s, i, j, a, o;
    assert(sh_grid_default(kind,&stock));
    for (s=0;s<size_count;++s) {
        sh_grid_warp w; float lo[16][3], hi[16][3], reach_lo[3], reach_hi[3];
        assert(count<=16 && sizes[s].kind==kind && sh_grid_warp_init(&sizes[s],&w));
        for (i=0;i<count;++i) for (o=0;o<2;++o) {
            float l[3], h[3];
            engine_box(&w,&volumes[i],offsets[o],l,h);
            for (a=0;a<3;++a) {
                float stock_lo=volumes[i].origin[a]-volumes[i].half[a], stock_hi=volumes[i].origin[a]+volumes[i].half[a];
                float wall_lo=w.axis[a].source[0], wall_hi=w.axis[a].source[w.axis[a].count-1];
                float new_lo=w.axis[a].target[0], new_hi=w.axis[a].target[w.axis[a].count-1];
                assert(flight_near(l[a],flight_expect(&w,a,stock_lo)) && flight_near(h[a],flight_expect(&w,a,stock_hi)));
                assert(h[a]>l[a]);
                /* A face only ever moves toward the wall it is near, never into the room. */
                if (wall_hi-stock_hi < 256) assert(h[a] >= sh_grid_coordinate(&w,a,stock_hi)-.02f-6e-6f*fabsf(h[a]));
                if (stock_lo-wall_lo < 256) assert(l[a] <= sh_grid_coordinate(&w,a,stock_lo)+.02f+6e-6f*fabsf(l[a]));
                /* A larger room leaves a flyer its stock clearance from the shell, and no more. */
                if (sizes[s].xyz[a] >= stock.xyz[a]) {
                    if (wall_hi-stock_hi < 256) assert(flight_near(new_hi-h[a],wall_hi-stock_hi));
                    if (stock_lo-wall_lo < 256) assert(flight_near(l[a]-new_lo,stock_lo-wall_lo));
                }
                /* A smaller room never leaves more than the stock clearance. */
                if (wall_hi-stock_hi < 256) assert(new_hi-h[a] <= wall_hi-stock_hi+.02f);
                if (stock_lo-wall_lo < 256) assert(l[a]-new_lo <= stock_lo-wall_lo+.02f);
                /* Inside the shell; a doorway volume reaches its stock 32 units into the opening. */
                assert(l[a] >= w.axis[a].target[0]-32.05f && h[a] <= w.axis[a].target[w.axis[a].count-1]+32.05f);
                if (!memcmp(sizes[s].xyz,stock.xyz,sizeof stock.xyz)) {
                    assert(flight_near(l[a],volumes[i].origin[a]-volumes[i].half[a]));
                    assert(flight_near(h[a],volumes[i].origin[a]+volumes[i].half[a]));
                }
            }
            if (!o) { memcpy(lo[i],l,sizeof l); memcpy(hi[i],h,sizeof h); }
            else for (a=0;a<3;++a) assert(flight_near(l[a],lo[i][a]) && flight_near(h[a],hi[i][a]));
        }
        for (i=0;i<count;++i) {
            /* A flyer placed where the room warp carries a point of a stock volume is inside a volume: it spawns
             * where it was placed. */
            unsigned n;
            for (n=0;n<125;++n) {
                float p[3]; unsigned inside=0, v;
                for (a=0;a<3;++a) {
                    float t=(float)((n/(a==0?1:a==1?5:25))%5)/4;
                    p[a]=sh_grid_coordinate(&w,a,volumes[i].origin[a]+(2*t-1)*volumes[i].half[a]);
                }
                for (v=0;v<count&&!inside;++v) {
                    float lv[3], hv[3]; const float zero[3]={0,0,0};
                    engine_box(&w,&volumes[v],zero,lv,hv);
                    inside=1;
                    for (a=0;a<3;++a)
                        if (p[a] < lv[a]-.05f-6e-6f*fabsf(p[a]) || p[a] > hv[a]+.05f+6e-6f*fabsf(p[a])) inside=0;
                }
                assert(inside);
            }
            /* Volumes that overlap in the stock room still overlap: the flight graph keeps every connection. */
            for (j=i+1;j<count;++j) {
                unsigned stock_overlap=1, overlap=1;
                for (a=0;a<3;++a) {
                    if (fminf(volumes[i].origin[a]+volumes[i].half[a],volumes[j].origin[a]+volumes[j].half[a]) <=
                        fmaxf(volumes[i].origin[a]-volumes[i].half[a],volumes[j].origin[a]-volumes[j].half[a])) stock_overlap=0;
                    if (fminf(hi[i][a],hi[j][a]) <= fmaxf(lo[i][a],lo[j][a])) overlap=0;
                }
                assert(stock_overlap==overlap);
            }
        }
        /* Together the volumes follow the room: at stock size or larger they reach as near the shell as the stock
         * volumes do, whatever the room's size. */
        for (a=0;a<3;++a) {
            float stock_lo=volumes[0].origin[a]-volumes[0].half[a], stock_hi=volumes[0].origin[a]+volumes[0].half[a];
            reach_lo[a]=lo[0][a]; reach_hi[a]=hi[0][a];
            for (i=1;i<count;++i) {
                reach_lo[a]=fminf(reach_lo[a],lo[i][a]); reach_hi[a]=fmaxf(reach_hi[a],hi[i][a]);
                stock_lo=fminf(stock_lo,volumes[i].origin[a]-volumes[i].half[a]);
                stock_hi=fmaxf(stock_hi,volumes[i].origin[a]+volumes[i].half[a]);
            }
            if (sizes[s].xyz[a] >= stock.xyz[a])
                assert(flight_near(reach_hi[a]-reach_lo[a],(float)sizes[s].xyz[a]-((float)stock.xyz[a]-(stock_hi-stock_lo))));
        }
    }
}

static const char flight_module[] =
    "{edit={module={name=\"modules/ind_dlc/ind_totally_blank_room_4x.map\";"
    "bounds={b={b[0]={x=-2560;y=-1280;z=0;}b[1]={x=2560;y=3840;z=3392;}}}"
    "portals={num=0;}entities={num=5;"
    "item[0]={name=\"volume_flight_2\";text=\"{inherit=\\\"volume/flight\\\";edit={spawnPosition={x=1208;y=104;z=1644;}"
        "renderModelInfo={model=\\\"maps/modules/ind_dlc/ind_totally_blank_room_4x/volume_flight_2\\\";}"
        "clipModelInfo={clipModelName=\\\"maps/modules/ind_dlc/ind_totally_blank_room_4x/volume_flight_2\\\";}}}\";}"
    "item[1]={name=\"volume_flight_3\";text=\"{inherit=\\\"volume/flight\\\";edit={spawnPosition={y=3744;z=96;}"
        "renderModelInfo={model=\\\"maps/modules/ind_dlc/ind_totally_blank_room_4x/volume_flight_3\\\";}"
        "clipModelInfo={clipModelName=\\\"maps/modules/ind_dlc/ind_totally_blank_room_4x/volume_flight_3\\\";}}}\";}"
    "item[2]={name=\"cover\";text=\"{inherit=\\\"info/cover\\\";edit={spawnPosition={x=-1024;}}}\";}"
    "item[3]={name=\"Edge Disconnect Fix #01\";text=\"{inherit=\\\"target/example\\\";edit={spawnPosition={x=2592;}}}\";}"
    "item[4]={name=\"sibling\";text=\"{inherit=\\\"info/cover\\\";edit={spawnPosition={y=-1296;z=3400;}}}\";}"
    "}}}}";
typedef struct flight_clips { unsigned calls; int fail; } flight_clips;
static int flight_clip(void *context, const char *clip_model, float bounds[6])
{
    flight_clips *c=(flight_clips*)context; const flight *f; unsigned a;
    ++c->calls;
    if (c->fail) return 0;
    if (!strcmp(clip_model,"maps/modules/ind_dlc/ind_totally_blank_room_4x/volume_flight_2")) f=&modern_flight[0];
    else if (!strcmp(clip_model,"maps/modules/ind_dlc/ind_totally_blank_room_4x/volume_flight_3")) f=&modern_flight[4];
    else return 0;
    for (a=0;a<3;++a) { bounds[a]=-f->half[a]; bounds[a+3]=f->half[a]; }
    return 1;
}
/* The three numbers of the spawnPosition that follows `from` in a generated declaration, in any member order. */
static const char *spawn_position(const char *from, float v[3])
{
    static const char axes[] = "xyz"; unsigned a;
    const char *block=strstr(from,"spawnPosition"), *close; assert(block);
    close=strchr(block,'}'); assert(close);
    for (a=0;a<3;++a) {
        const char *p=block; char *end;
        for (;;) { p=memchr(p,axes[a],(size_t)(close-p)); assert(p); ++p; while (*p==' ') ++p; if (*p=='=') break; }
        v[a]=(float)strtod(p+1,&end); assert(end!=p+1 && end<=close);
    }
    return close;
}
static unsigned occurrences(const char *text, const char *word)
{ unsigned n=0; for (text=strstr(text,word);text;text=strstr(text+1,word)) ++n; return n; }
static void flight_declaration(void)
{
    const sh_grid_size sizes[] = {
        {SH_GRID_MODERN,{5120,5120,3392}}, {SH_GRID_MODERN,{15360,15360,10176}},
        {SH_GRID_MODERN,{864,272,432}}, {SH_GRID_MODERN,{2048,9000,700}}
    };
    const char *stock="maps/modules/ind_dlc/ind_totally_blank_room_4x/volume_flight_";
    unsigned i, a, k;
    for (i=0;i<sizeof sizes/sizeof sizes[0];++i) {
        flight_clips clips={0,0}; size_t bytes; sh_grid_warp w; const char *at; char room[100], name[200];
        char *variant=sh_grid_decl(&sizes[i],flight_module,strlen(flight_module),0,flight_clip,&clips,&bytes);
        assert(variant && clips.calls==2 && sh_grid_warp_init(&sizes[i],&w) && sh_grid_name(&sizes[i],room,sizeof room));
        /* Both names of a volume are the room's own, under maps/, so the engine opens <name>.bcm itself; the
         * installed name and the dimension-prefixed alias the engine would look for under generated/cm/ are gone. */
        snprintf(name,sizeof name,"smpgrid/%s/maps/",room+strlen("maps/modules/smpgrid/"));
        assert(!strstr(variant,stock) && !strstr(variant,name));
        for (k=2;k<=3;++k) {
            snprintf(name,sizeof name,"\\\"%s/volume_flight_%u\\\"",room,k);
            assert(occurrences(variant,name)==2);
        }
        at=variant;
        for (k=0;k<2;++k) {
            const flight *f=&modern_flight[k?4:0]; float bounds[6], center[3], got[3], shifted[3];
            sh_grid_warp local, served;
            for (a=0;a<3;++a) { bounds[a]=-f->half[a]; bounds[a+3]=f->half[a]; }
            assert(sh_grid_flight_box(&w,f->origin,bounds,center,&local));
            at=spawn_position(at,got);
            for (a=0;a<3;++a) assert(flight_near(got[a],center[a]));
            /* The served collision model is warped about the same origin. */
            snprintf(name,sizeof name,"%s%u.bcm",stock,k+2);
            assert(sh_grid_flight_warp(&sizes[i],flight_module,strlen(flight_module),name,bounds,&served));
            assert(!memcmp(&served,&local,sizeof local));
            /* An off-center box straddling a knot is why the origin is not the warped stock origin. */
            sh_grid_point(&w,f->origin,shifted);
            if (i==1&&!k) assert(fabsf(shifted[0]-center[0])>300 && fabsf(shifted[2]-center[2])>200);
            if (!i) for (a=0;a<3;++a) assert(flight_near(center[a],f->origin[a]));
        }
        /* Every other entity keeps the point warp. */
        {float cover[3]; at=spawn_position(at,cover); assert(flight_near(cover[0],sh_grid_coordinate(&w,0,-1024)));}
        /* Synthetic exterior template helpers follow their wall, regardless of label.
         * A mapper's launch destination is a placement, outside this declaration. */
        {float v[3];
            at=spawn_position(at,v);
            assert(flight_near(v[0],sizes[i].xyz[0]*.5f+32));
            spawn_position(at,v);
            assert(flight_near(v[1],1280-sizes[i].xyz[1]*.5f-16));
            assert(flight_near(v[2],(float)sizes[i].xyz[2]+8));
        }
        free(variant);
    }
    {flight_clips clips={0,0}; size_t bytes; char *text, *bad, *p; char alias[768]; float bounds[6]={-8,-8,-8,8,8,8};
        sh_grid_warp local;
        /* A volume whose box cannot be read fails the room rather than leaving a wrong box. */
        assert(!sh_grid_decl(&sizes[1],flight_module,strlen(flight_module),0,NULL,NULL,&bytes));
        clips.fail=1;
        assert(!sh_grid_decl(&sizes[1],flight_module,strlen(flight_module),0,flight_clip,&clips,&bytes));
        clips.fail=0;
        /* A rotated volume and one naming another module's collision are refused. */
        bad=(char*)malloc(sizeof flight_module+64); assert(bad);
        p=strstr(flight_module,"renderModelInfo"); assert(p);
        memcpy(bad,flight_module,(size_t)(p-flight_module));
        strcpy(bad+(p-flight_module),"spawnOrientation={mat={mat[0]={x=0;y=1;}mat[1]={x=-1;y=0;}}}");
        strcat(bad,p);
        assert(!sh_grid_decl(&sizes[1],bad,strlen(bad),0,flight_clip,&clips,&bytes));
        assert(!sh_grid_flight_warp(&sizes[1],bad,strlen(bad),
            "maps/modules/ind_dlc/ind_totally_blank_room_4x/volume_flight_2.bcm",bounds,&local));
        strcpy(bad,flight_module); p=strstr(bad,"ind_totally_blank_room_4x/volume_flight_2\\\";}}}"); assert(p);
        memcpy(p,"ind_totally_blank_room_9x",25);
        assert(!sh_grid_decl(&sizes[1],bad,strlen(bad),0,flight_clip,&clips,&bytes));
        free(bad);
        /* The module catalog has no entities and needs no reader. */
        text=sh_grid_decl(&sizes[1],light_module,strlen(light_module),0,NULL,NULL,&bytes); assert(text); free(text);
        assert(sh_grid_resource_name(&sizes[1],"maps/modules/ind_dlc/ind_totally_blank_room_4x/volume_flight_2",alias,sizeof alias));
        assert(!strcmp(alias,"maps/modules/smpgrid/v1/m/15360_15360_10176/volume_flight_2"));
        assert(sh_grid_resource_name(&sizes[1],"maps/modules/ind_dlc/ind_totally_blank_room_4x/volume_flight_2.bcm",alias,sizeof alias));
        assert(!strcmp(alias,"smpgrid/v1/m/15360_15360_10176/maps/modules/ind_dlc/ind_totally_blank_room_4x/volume_flight_2.bcm"));
        assert(!sh_grid_resource_name(&sizes[1],"maps/modules/ind_dlc/other_room/volume_flight_2",alias,sizeof alias));
        assert(!sh_grid_resource_name(&sizes[1],"maps/modules/ind_dlc/ind_totally_blank_room_4x/volume_flight_x",alias,sizeof alias));
    }
}
static void flight_volumes(void)
{
    sh_grid_size modern[9] = {
        {SH_GRID_MODERN,{5120,5120,3392}}, {SH_GRID_MODERN,{15360,15360,10176}},
        {SH_GRID_MODERN,{12800,5120,3392}}, {SH_GRID_MODERN,{5120,12800,3392}}, {SH_GRID_MODERN,{5120,5120,9000}},
        {SH_GRID_MODERN,{864,272,432}}, {SH_GRID_MODERN,{2048,1536,1024}}, {SH_GRID_MODERN,{1536,9000,700}}
    };
    sh_grid_size classic[8] = {
        {SH_GRID_CLASSIC,{2560,2560,2048}}, {SH_GRID_CLASSIC,{7680,7680,6144}},
        {SH_GRID_CLASSIC,{6000,2560,2048}}, {SH_GRID_CLASSIC,{2560,6000,2048}}, {SH_GRID_CLASSIC,{2560,2560,6000}},
        {SH_GRID_CLASSIC,{416,416,304}}, {SH_GRID_CLASSIC,{512,768,384}}
    };
    float bounds[6]={-8,-8,-8,8,8,8}, origin[3]={0,0,96}, center[3]; sh_grid_warp w;
    assert(sh_grid_maximum(SH_GRID_MODERN,&modern[8]) && sh_grid_maximum(SH_GRID_CLASSIC,&classic[7]));
    flight_layout(SH_GRID_MODERN,modern_flight,sizeof modern_flight/sizeof modern_flight[0],modern,9);
    flight_layout(SH_GRID_CLASSIC,classic_flight,sizeof classic_flight/sizeof classic_flight[0],classic,8);
    assert(sh_grid_warp_init(&modern[1],&w));
    assert(sh_grid_flight_box(&w,origin,bounds,center,NULL));
    bounds[3]=-8; assert(!sh_grid_flight_box(&w,origin,bounds,center,NULL));           /* empty box */
    bounds[3]=8; origin[1]=NAN; assert(!sh_grid_flight_box(&w,origin,bounds,center,NULL));
    origin[1]=0; assert(!sh_grid_flight_box(NULL,origin,bounds,center,NULL));
    {unsigned char src[69]={0}; float read[6];
        memcpy(src,"BCM8",4); putf(src+25,1); assert(!sh_grid_bcm_bounds(src,69,read));  /* min above max */
        putf(src+25,-1); assert(sh_grid_bcm_bounds(src,69,read) && !sh_grid_bcm_bounds(src,68,read));
        src[0]='X'; assert(!sh_grid_bcm_bounds(src,69,read));}
    flight_declaration();
}

static void buffers(void)
{
    sh_grid_size s={SH_GRID_MODERN,{1536,1024,512}}; sh_grid_warp w;
    unsigned char src[512]={0},out[512]; size_t i;
    const size_t vertex=80, n=266;
    assert(sh_grid_warp_init(&s,&w));
    put32(src,0x1a4c4d42); put32(src+8,1); /* empty material name */
    put32(src+28,3); put32(src+32,3); put32(src+36,0x1801f);
    putf(src+vertex,-2560); putf(src+vertex+4,-1280);
    putf(src+vertex+48,2560); putf(src+vertex+52,-1280);
    putf(src+vertex+96,2560); putf(src+vertex+100,3840);
    src[227]=1;src[229]=2;
    putf(src+230,-2560);putf(src+234,-1280);putf(src+242,2560);putf(src+246,3840);
    put32(src+258,0x1a4c4d42);
    assert(sh_grid_bmodel(&w,src,n,out));
    close_to(getf(out+vertex),-768);close_to(getf(out+vertex+4),768);
    close_to(getf(out+vertex+48),768);close_to(getf(out+vertex+100),1792);
    for(i=0;i<n;++i) assert(!sh_grid_bmodel(&w,src,i,out));
    src[229]=3;assert(!sh_grid_bmodel(&w,src,n,out));src[229]=2;
    put32(src+28,0xffffffff);assert(!sh_grid_bmodel(&w,src,n,out));
    memset(src,0,sizeof src);memcpy(src,"BCM8",4);memcpy(src+65,"BCM8",4);
    assert(sh_grid_bcm(&w,src,69,out));
    for(i=0;i<69;++i)assert(!sh_grid_bcm(&w,src,i,out));
    src[56]=1;assert(!sh_grid_bcm(&w,src,69,out));
}

/* A flight volume's clip bounds from the extraction the module declaration was read from. */
static int extracted_clip(void *context, const char *clip_model, float bounds[6])
{
    char path[2048]; unsigned char bytes[69]; FILE *f; int ok;
    if (snprintf(path,sizeof path,"%s/%s.bcm",(const char*)context,clip_model) >= (int)sizeof path) return 0;
    f=fopen(path,"rb"); if(!f) return 0;
    ok=fread(bytes,1,sizeof bytes,f)==sizeof bytes && sh_grid_bcm_bounds(bytes,sizeof bytes,bounds);
    fclose(f); return ok;
}
/* Optional read-only test against a player's extracted file, never a fixture
 * stored in the product. Exit nonzero for an unhandled format or deformation. A module declaration is read
 * from <root>/maps/modules/..., beside the collision models its flight volumes name. */
static int asset(const char *path, const char *kind)
{
    FILE *f=fopen(path,"rb");long length;unsigned char *s,*d;int ok;
    sh_grid_size size={SH_GRID_MODERN,{1536,1024,512}};sh_grid_warp w;
    if(!strncmp(kind,"classic",7)){size.kind=SH_GRID_CLASSIC;size.xyz[0]=512;size.xyz[1]=768;size.xyz[2]=384;}
    if(!f)return 2;
    fseek(f,0,SEEK_END);length=ftell(f);rewind(f);
    if(length<0||length>64*1024*1024){fclose(f);return 2;}
    s=(unsigned char*)malloc((size_t)length);d=(unsigned char*)malloc((size_t)length);
    if(!s||!d){fclose(f);free(s);free(d);return 2;}
    ok=fread(s,1,(size_t)length,f)==(size_t)length;fclose(f);
    if(ok){assert(sh_grid_warp_init(&size,&w));
        if(length>0&&s[0]=='{'){
            size_t bytes;char root[2048],*text;const char *cut=strstr(path,"maps/modules/");
            snprintf(root,sizeof root,"%.*s",cut&&cut>path?(int)(cut-path-1):1,cut&&cut>path?path:".");
            text=sh_grid_decl(&size,(const char*)s,(size_t)length,strstr(kind,"info")!=NULL,extracted_clip,root,&bytes);
            ok=text!=NULL;free(text);
        }else ok=length>=4&&!memcmp(s,"BCM8",4)?
            sh_grid_bcm(&w,s,(size_t)length,d):sh_grid_bmodel(&w,s,(size_t)length,d);}
    printf("%s %s\n",ok?"PASS":"REFUSED",path);free(s);free(d);return ok?0:1;
}

int main(int argc,char **argv)
{
    if(argc==3)return asset(argv[1],argv[2]);
    identities();geometry();lights();light_cases();light_convergence();flight_volumes();buffers();
    puts("grid_room_test: passed");return 0;
}
