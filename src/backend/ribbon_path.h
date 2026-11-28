#ifndef SNAPMAP_PLUS_RIBBON_PATH_H
#define SNAPMAP_PLUS_RIBBON_PATH_H

#include <stdio.h>
#include <stdlib.h>

/* Longer paths split each channel across two of the engine's 64-key tables. */
#define RB_PATH_KNOTS 128
enum { RB_LAW_CHUNK = 12, RB_LAW_WIDTH = 5 };
typedef struct rb_law_chunk {
    struct rb_law_chunk *next;
    int count;
    float values[RB_LAW_CHUNK * RB_LAW_WIDTH];
} rb_law_chunk;
typedef struct {
    float base;
    rb_law_chunk first;
} rb_law;
typedef struct {
    const void *decl;
    char name[512];
    int count, total, offset, skip, visible;
    uint32_t group;
    float value[6][RB_PATH_KNOTS], config[18], motion[5];
    float camera[4], radiance[4];
    float view_angle_fade;
    rb_law timeline[4];
    int finite, frame_blending, flip, reverse_u, knot_opacity;
} rb_path;
typedef struct rb_cached {
    struct rb_cached *next;
    ULONGLONG used;
    rb_path profile;
} rb_cached;
typedef struct {
    rb_cached *buckets[64];
    ULONGLONG swept;
} rb_cache;

typedef void *(*rb_table_reader)(const char *);
static rb_table_reader path_table;
static int (*path_view)(const float *, float *);

static int rb_table(const char *base, const char *channel, float *out, int capacity)
{
    char name[540];
    if (snprintf(name, sizeof name, "%s_%s", base, channel) >= (int)sizeof name) return 0;
    const char *d = path_table ? path_table(name) : NULL;
    const char *t = d ? *(const char *const *)(d + 96) : NULL;
    if (!t) return 0;
    const float *x = (const float *)(t + 12), *y = x + 64;
    int n = *(const int *)(t + 524);
    float low = *(const float *)(t + 4), high = *(const float *)(t + 8);
    if (n < 2 || n > 64 || n > capacity || !isfinite(low) || !isfinite(high)) return 0;
    for (int i = 0; i < n; i++) {
        if (fabsf(x[i] - (float)i/(n-1)) > .0001f) return 0;
        out[i] = low + (high-low)*y[i];
        if (!isfinite(out[i])) return 0;
    }
    return n;
}

static void rb_free_law(rb_law *law)
{
    rb_law_chunk *chunk=law->first.next;
    while (chunk) { rb_law_chunk *next=chunk->next; free(chunk); chunk=next; }
    law->first.next=NULL;
}

static int rb_load_law(const char *name, const char *channel, rb_law *law)
{
    float values[64];
    int n=rb_table(name,channel,values,64);
    if (n<2 || values[1]<-.001f || values[1]>16777215.f || fabsf(values[1]-roundf(values[1]))>.01f) return 0;
    int left=(int)roundf(values[1]);
    law->base=values[0];
    rb_law_chunk *chunk=&law->first;
    for (int group=1;;++group) {
        const float *terms=values;
        if (group==1) { terms+=2; n-=2; }
        else {
            char suffix[32];
            snprintf(suffix,sizeof suffix,"%s%d",channel,group);
            n=rb_table(name,suffix,values,64);
        }
        int count=left>RB_LAW_CHUNK ? RB_LAW_CHUNK : left;
        if (n != count * RB_LAW_WIDTH) return 0;
        for (int i=0;i<count;++i) {
            const float *t=terms+i*RB_LAW_WIDTH;
            if (t[1]<t[0] || t[4]<-.001f || t[4]>17.001f || fabsf(t[4]-roundf(t[4]))>.01f) return 0;
        }
        if (group>1) {
            chunk->next=(rb_law_chunk *)calloc(1,sizeof *chunk);
            if (!chunk->next) return 0;
            chunk=chunk->next;
        }
        chunk->count=count;
        memcpy(chunk->values,terms,n*sizeof *terms);
        left-=count;
        if (!left) return 1;
    }
}

static const rb_path *rb_read_profile(rb_path *p, const char *d, const char *name)
{
    static const char *const names[] = {"x","y","z","width","amplitude","opacity"};
    int config_count = rb_table(name,"config",p->config,18);
    if (config_count != 9 && config_count != 10 && (config_count < 15 || config_count > 18)) return NULL;
    const float *c = p->config;
    for (int k = 9; k < config_count && k < 17; ++k)
        if (c[k] < -.001f || c[k] > 16777215.f || fabsf(c[k]-roundf(c[k])) > .01f) return NULL;
    int expected = config_count > 9 ? (int)roundf(c[9]) : 0;
    if (config_count > 9 && (expected < 2 || expected > RB_PATH_KNOTS)) return NULL;
    if (roundf(c[0]) < 1 || roundf(c[1]) < 1 || fabsf(c[0]-roundf(c[0])) > .001f || fabsf(c[1]-roundf(c[1])) > .001f ||
        roundf(c[0])*roundf(c[1]) > 256 || c[2] <= 0 || c[3] <= 0 || c[4] < .999f || c[4] > 16.001f || c[8] <= c[7]) return NULL;
    int flags = config_count >= 17 ? (int)roundf(c[16]) : 0;
    p->knot_opacity = flags & 64;
    for (int k = 0; k < (p->knot_opacity ? 6 : 5); ++k) {
        int n = rb_table(name,names[k],p->value[k],64);
        if (expected > 64) {
            char second[20];
            snprintf(second,sizeof second,"%s2",names[k]);
            if (n != (expected+1)/2) return NULL;
            int more = rb_table(name,second,p->value[k]+n,RB_PATH_KNOTS-n);
            if (n + more != expected) return NULL;
            n += more;
        }
        if (n < 2 || (expected && n != expected) || (k && n != p->count)) return NULL;
        p->count = n;
    }
    p->total = p->count; p->offset = p->skip = 0; p->visible = p->count; p->group = 0;
    if (config_count >= 15) {
        p->total = (int)roundf(c[10]); p->offset = (int)roundf(c[11]); p->skip = (int)roundf(c[12]);
        int tail = (int)roundf(c[13]);
        p->visible = p->count - p->skip - tail;
        if (p->total < p->count || p->offset > p->total-p->count || p->skip > 2 || tail > 2 || p->visible < 2) return NULL;
        if (p->total != p->count) p->group = 1u + (uint32_t)roundf(c[14]);
    }
    if (config_count >= 17 && ((flags == 0 && config_count == 17) || flags > 127 || (roundf(c[15]) != 0 && roundf(c[15]) != 2))) return NULL;
    if (config_count == 18 && (c[17]<-.0001f || c[17]>1.0001f)) return NULL;
    p->view_angle_fade = config_count == 18 ? fmaxf(0,fminf(1,c[17])) : 1.f;
    if ((flags & 16) && rb_table(name,"camera",p->camera,4) != 4) return NULL;
    p->frame_blending = flags & 1;
    p->flip = (flags >> 1) & 3;
    p->reverse_u = (flags >> 3) & 1;
    p->finite = config_count == 16 || (config_count >= 17 && roundf(c[15]) == 2);
    if (flags & 32) {
        if (!p->finite || rb_table(name,"radiance",p->radiance,4) != 4 ||
            (p->radiance[3] != 1.f && p->radiance[3] != 2.f)) return NULL;
        for (int i=0;i<3;i++) if (p->radiance[i] < 0) return NULL;
    } else p->radiance[3]=0;
    if (p->finite) {
        static const char *const track[]={"growth","diameter","gain","alpha"};
        if (roundf(c[15]) != 2 || rb_table(name,"motion",p->motion,5) != 5 || p->motion[0] <= 0 ||
            p->motion[4] < -.001f || p->motion[4] > 3.001f) return NULL;
        for (int i=0;i<4;++i) if (!rb_load_law(name,track[i],&p->timeline[i])) return NULL;
    }
    strcpy_s(p->name,sizeof p->name,name);
    p->decl = d;
    return p;
}

static DWORD rb_cache_slot=FLS_OUT_OF_INDEXES;
static INIT_ONCE rb_cache_init=INIT_ONCE_STATIC_INIT;

static void rb_discard(rb_cached *entry)
{
    for (int i=0;i<4;++i) rb_free_law(&entry->profile.timeline[i]);
    free(entry);
}

static void rb_sweep(rb_cache *cache, ULONGLONG now, int all)
{
    for (size_t i=0;i<_countof(cache->buckets);++i) {
        rb_cached **link=&cache->buckets[i];
        while (*link) {
            rb_cached *entry=*link;
            if (all || now-entry->used > 5000) { *link=entry->next; rb_discard(entry); }
            else link=&entry->next;
        }
    }
    cache->swept=now;
}

static void CALLBACK rb_thread_exit(void *data)
{
    rb_cache *cache=(rb_cache *)data;
    if (cache) { rb_sweep(cache,0,1); free(cache); }
}

static BOOL CALLBACK rb_init_cache(INIT_ONCE *once, void *unused, void **context)
{
    (void)once; (void)unused; (void)context;
    rb_cache_slot=FlsAlloc(rb_thread_exit);
    return rb_cache_slot!=FLS_OUT_OF_INDEXES;
}

static const rb_path *rb_profile(const char *d)
{
    if (!d || *(const float *)(d+0xd4)!=SH_RIBBON_LOCAL_PATH) return NULL;
    const char *name=*(const char *const *)(d+8);
    if (!sh_ribbon_motion_owned(name) || strlen(name)>=sizeof(((rb_path *)0)->name)) return NULL;
    if (!InitOnceExecuteOnce(&rb_cache_init,rb_init_cache,NULL,NULL)) return NULL;
    rb_cache *cache=FlsGetValue(rb_cache_slot);
    if (!cache) {
        cache=calloc(1,sizeof *cache);
        if (!cache || !FlsSetValue(rb_cache_slot,cache)) { free(cache); return NULL; }
    }
    size_t bucket=(((uintptr_t)d>>4)^((uintptr_t)d>>11))%_countof(cache->buckets);
    ULONGLONG now=GetTickCount64();
    for (rb_cached *e=cache->buckets[bucket];e;e=e->next) {
        if (e->profile.decl==d && !strcmp(e->profile.name,name)) { e->used=now; return &e->profile; }
    }
    /* A miss retires dormant paths. Visible paths remain cached together on this rendering thread. */
    if (now-cache->swept > 5000) rb_sweep(cache,now,0);
    rb_cached *entry=calloc(1,sizeof *entry);
    if (!entry) return NULL;
    if (!rb_read_profile(&entry->profile,d,name)) { rb_discard(entry); return NULL; }
    entry->used=now;
    entry->next=cache->buckets[bucket];
    cache->buckets[bucket]=entry;
    return &entry->profile;
}

static float rb_dot(const float a[3], const float b[3]) { return a[0]*b[0]+a[1]*b[1]+a[2]*b[2]; }
static void rb_cross(float o[3], const float a[3], const float b[3])
{
    o[0]=a[1]*b[2]-a[2]*b[1]; o[1]=a[2]*b[0]-a[0]*b[2]; o[2]=a[0]*b[1]-a[1]*b[0];
}
static void rb_normalize(float a[3])
{
    float n=sqrtf(rb_dot(a,a));
    if (n>1e-8f) for (int j=0;j<3;j++) a[j]/=n;
}

static uint32_t rb_hash(uint32_t n)
{
    n=(n^61u)^(n>>16); n*=9; n^=n>>4; n*=668265261u; return n^(n>>15);
}
static double rb_lattice(double x, double y)
{
    double h=10000*sin(17*x+.1*y)*(.1+fabs(sin(13*y+x)));
    return h-floor(h);
}
static double rb_noise(double x, double y)
{
    double ix=floor(x),iy=floor(y),u=x-ix,v=y-iy;
    u=u*u*(3-2*u); v=v*v*(3-2*v);
    double a=rb_lattice(ix,iy), b=rb_lattice(ix,iy+1);
    a+=u*(rb_lattice(ix+1,iy)-a); b+=u*(rb_lattice(ix+1,iy+1)-b);
    return 2*(a+v*(b-a))-1;
}

static uint32_t rb_seed(const void *instance, const rb_path *p)
{
    uintptr_t a=(uintptr_t)instance;
    uint32_t t=*(const uint32_t *)((const char *)instance+0x10);
    if (p->group) return rb_hash(t ^ rb_hash(p->group));
    return rb_hash((uint32_t)(a>>4)^t^(uint32_t)(uintptr_t)p->decl);
}

static float rb_ease(int shape, float t)
{
    const float s=1-t;
    switch (shape) {
    case 1: return t*t;
    case 2: return 1-s*s;
    case 3: return t*t*t;
    case 4: return 1-s*s*s;
    case 5: return 1-cosf(t*1.57079632679f);
    case 6: return sinf(t*1.57079632679f);
    case 7: return t==0 ? 0 : exp2f(10*t-10);
    case 8: return t==1 ? 1 : 1-exp2f(-10*t);
    case 9: return t*t*t*t;
    case 10: return 1-s*s*s*s;
    case 11: return t*t*t*t*t;
    case 12: return 1-s*s*s*s*s;
    case 13: return t<.5f ? 4*t*t*t : 1-4*s*s*s;
    case 14: return t*t*(3-2*t);
    case 15: return t*t*t*(10+t*(6*t-15));
    case 16: return t*t*t*t*(35+t*(-84+t*(70-20*t)));
    case 17: {
        if (s<1.f/2.75f) return 1-7.5625f*s*s;
        if (s<2.f/2.75f) { float x=s-1.5f/2.75f; return .25f-7.5625f*x*x; }
        if (s<2.5f/2.75f) { float x=s-2.25f/2.75f; return .0625f-7.5625f*x*x; }
        float x=s-2.625f/2.75f; return .015625f-7.5625f*x*x;
    }
    default: return t;
    }
}

static float rb_track(const rb_path *p, int channel, int age)
{
    if (!p->finite) return 1.f;
    const rb_law *law=&p->timeline[channel];
    float at=age*.001f, result=law->base;
    for (const rb_law_chunk *group=&law->first;group;group=group->next) {
        for (int i=0;i<group->count;++i) {
            const float *v=group->values + i*RB_LAW_WIDTH;
            float u=at<=v[0]?0.f:at>=v[1]?1.f:(at-v[0])/(v[1]-v[0]);
            result *= v[2]+(v[3]-v[2])*rb_ease((int)roundf(v[4]),u);
        }
    }
    return result;
}

static void rb_knots(const rb_path *p, uint32_t seed, int now, int age, const float origin[3], const float axis[9],
                     const float eye[3], sh_ribbon_knot *out)
{
    float delta[3], centres[RB_PATH_KNOTS][3];
    float shifted[3] = {origin[0], origin[1], origin[2]};
    for (int j=0;j<3;j++) delta[j]=eye[j]-origin[j];
    float noise_gain=fmaxf(0,fminf(1,(sqrtf(rb_dot(delta,delta))-p->config[7])/(p->config[8]-p->config[7])));
    if (p->camera[3] != 0) {
        float pivot[3], shift[3];
        for (int j=0;j<3;j++)
            pivot[j]=origin[j]+p->camera[0]*axis[j]+p->camera[1]*axis[j+3]+p->camera[2]*axis[j+6];
        sh_ribbon_view_shift(pivot,eye,p->camera[3],shift);
        for (int j=0;j<3;j++) shifted[j]+=shift[j];
    }
    double clock=now*.001, z[2];
    for (int k=0;k<2;k++) z[k]=3600.*rb_hash(seed+(unsigned)k)/4294967296.*fmax(1.,fabs(p->config[5+k]));
    int n=p->count;
    float growth=rb_track(p,0,age), width=rb_track(p,1,age);
    for (int i=0;i<n;i++) {
        float pos[3]={p->value[0][i],p->value[1][i],p->value[2][i]};
        if (p->finite) for (int j=0;j<3;j++) pos[j]=p->motion[1+j]+growth*(pos[j]-p->motion[1+j]);
        if (noise_gain>0 && p->value[4][i]!=0) {
            float dir[3], first[3]={0,1,0}, second[3];
            int a=i?i-1:i, b=i+1<n?i+1:i;
            for (int j=0;j<3;j++) dir[j]=p->value[j][b]-p->value[j][a];
            rb_normalize(dir);
            if (fabsf(dir[1])>=.9999f) { first[0]=1; first[1]=0; }
            float d=rb_dot(first,dir);
            for (int j=0;j<3;j++) first[j]-=d*dir[j];
            rb_normalize(first); rb_cross(second,first,dir);
            double u=(double)(p->offset+i)/(p->total-1)+clock*p->config[5], v=clock*p->config[6]*.2;
            double f=p->config[3]*10., amp=p->value[4][i]*noise_gain, dx=0,dy=0;
            for (int o=0;o<(int)roundf(p->config[4]);o++) {
                dx+=amp*rb_noise((u+z[0])*f,(v+z[0])*f);
                dy+=amp*rb_noise((u+z[1])*f,(v+z[1])*f);
                f*=2; amp*=.5;
            }
            for (int j=0;j<3;j++) pos[j]+=(float)(first[j]*dx+second[j]*dy);
        }
        for (int j=0;j<3;j++) centres[i][j]=shifted[j]+pos[0]*axis[j]+pos[1]*axis[j+3]+pos[2]*axis[j+6];
    }
    for (int i=0;i<n;i++) {
        float tangent[3], view[3], edge[3];
        int a=i?i-1:i,b=i+1<n?i+1:i;
        for(int j=0;j<3;j++) { tangent[j]=centres[b][j]-centres[a][j]; view[j]=eye[j]-centres[i][j]; }
        rb_cross(edge,tangent,view); rb_normalize(edge);
        float half_width=p->value[3][i]*width;
        for(int j=0;j<3;j++) {
            float h=half_width*edge[j];
            out[i].left[j]=centres[i][j]-h; out[i].right[j]=centres[i][j]+h;
        }
        if (p->view_angle_fade < 1.f) {
            float normal[3];
            rb_cross(normal,edge,tangent); rb_normalize(normal);
            /* Both edges are equidistant from the eye and share the same two-sided normal. */
            float distance=sqrtf(rb_dot(view,view)+half_width*half_width);
            float cosine=distance>0.f ? fabsf(rb_dot(normal,view))/distance : 0.f;
            out[i].facing=fminf(1.f,cosine/(1.f-p->view_angle_fade));
        }
    }
}

static void rb_uv(const rb_path *p, uint32_t seed, int age, sh_ribbon_knot *out, float v[2])
{
    int cols=(int)roundf(p->config[0]),rows=(int)roundf(p->config[1]),cells=cols*rows;
    double clock=fmax(0,age)*.001*p->config[2], tick=floor(clock);
    int frame=(int)fmod(tick+(rb_hash(seed+3)%(unsigned)cells),cells);
    uint32_t sample=p->frame_blending ? sh_ribbon_frame((unsigned)frame, (float)(clock-tick)) : 0;
    int flip = (p->finite ? (int)roundf(p->motion[4]) : p->flip) & rb_hash(seed+8);
    flip ^= p->reverse_u;
    for (int i=0;i<p->count;i++) {
        float u=(float)(i+p->offset)/(p->total-1);
        out[i].u=((frame%cols)+((flip&1)?1-u:u))/cols;
        out[i].flipbook=sample;
        out[i].width=p->value[3][i];
    }
    v[0]=(float)(frame/cols)/rows; v[1]=(float)(frame/cols+1)/rows;
    if (flip&2) { float tmp=v[0]; v[0]=v[1]; v[1]=tmp; }
}
#endif
