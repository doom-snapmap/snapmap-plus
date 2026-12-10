#include "cloth.h"

#include <float.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct { float x, y, z; } vec3;
typedef struct { vec3 position; float mass, inv_mass, drag, lift; } particle;
typedef struct { uint32_t a, b, c; } triangle;
typedef struct { uint32_t joint; float weight; vec3 position, normal; } influence;
typedef struct { influence bindings[4]; } vertex;
typedef struct { uint32_t particle, vertex; } pin;
typedef struct { uint32_t joint, triangle[3]; float matrix[12], translation_weight; } output;
typedef struct { uint32_t a, b; float low, high, stiffness_a, stiffness_b; } link_row;
typedef struct { uint32_t particle, vertex; float radius, low, high, stiffness; } range_row;
typedef struct { uint32_t indices[4]; float weight[4], mass[4], curvature, stiffness, max_height_sq; } bend_row;
typedef struct { uint32_t particle; vec3 vector; float weight; } volume_row;

typedef struct { uint32_t type, count, extra; } stage_header;
typedef struct { stage_header h; const void *rows; } stage;
typedef struct {
    uint32_t particles, vertices, joints, pins, stages, axis, triangles;
    vec3 gravity;
    float damping, density;
} network_header;
typedef struct {
    network_header h;
    const particle *particles;
    const triangle *triangles;
    const vertex *vertices;
    const pin *pins;
    const output *outputs;
    stage *stages;
} network;

struct df_cloth_program {
    unsigned char *bytes, *usage;
    uint32_t joints, networks;
    size_t particles, max_vertices, stages;
    network *net;
};

struct df_cloth_state {
    const df_cloth_program *program;
    vec3 *position, *previous, *surface_normals, *reference, *normals;
};

static vec3 v(float x, float y, float z) { vec3 result = {x, y, z}; return result; }
static vec3 add(vec3 a, vec3 b) { return v(a.x+b.x, a.y+b.y, a.z+b.z); }
static vec3 sub(vec3 a, vec3 b) { return v(a.x-b.x, a.y-b.y, a.z-b.z); }
static vec3 mul(vec3 a, float k) { return v(a.x*k, a.y*k, a.z*k); }
static float dot(vec3 a, vec3 b) { return a.x*b.x + a.y*b.y + a.z*b.z; }
static vec3 cross(vec3 a, vec3 b) { return v(a.y*b.z-a.z*b.y, a.z*b.x-a.x*b.z, a.x*b.y-a.y*b.x); }
static float length(vec3 a) { return sqrtf(dot(a, a)); }
static vec3 unit(vec3 a) { float n = length(a); return n > 0 ? mul(a, 1.f/n) : v(0,0,0); }
static vec3 direction(const float *m, vec3 a) {
    return v(m[0]*a.x+m[1]*a.y+m[2]*a.z, m[4]*a.x+m[5]*a.y+m[6]*a.z, m[8]*a.x+m[9]*a.y+m[10]*a.z);
}
static vec3 position(const float *m, vec3 a) { return add(direction(m, a), v(m[3],m[7],m[11])); }
static void column(float *m, unsigned int j, vec3 value) {
    m[j] = value.x;
    m[j+4] = value.y;
    m[j+8] = value.z;
}
static vec3 get_column(const float *m, unsigned int j) { return v(m[j],m[j+4],m[j+8]); }
static int finite_vec(vec3 a) { return isfinite(a.x) && isfinite(a.y) && isfinite(a.z); }

typedef struct { const unsigned char *next; size_t available; } reader;
static const void *take(reader *r, size_t count, size_t width) {
    const void *start = r->next;
    if (count > r->available / width) return NULL;
    r->next += count * width;
    r->available -= count * width;
    return start;
}

static int read_stage(reader *r, stage *s, const network_header *n) {
    const stage_header *h = take(r, 1, sizeof *h);
    uint32_t i, j;
    if (!h) return 0;
    s->h = *h;
    switch (h->type) {
    case 1: {
        const link_row *rows = take(r, h->count, sizeof *rows);
        if (!rows || h->extra) return 0;
        for (i=0; i<h->count; i++)
            if (rows[i].a >= n->particles || rows[i].b >= n->particles || !isfinite(rows[i].low)
                || !isfinite(rows[i].high) || !isfinite(rows[i].stiffness_a) || !isfinite(rows[i].stiffness_b)) return 0;
        s->rows = rows;
        break;
    }
    case 2: {
        const range_row *rows = take(r, h->count, sizeof *rows);
        if (!rows || h->extra > 1) return 0;
        for (i=0; i<h->count; i++)
            if (rows[i].particle >= n->particles || rows[i].vertex >= n->vertices || !isfinite(rows[i].radius)
                || !isfinite(rows[i].low) || !isfinite(rows[i].high) || !isfinite(rows[i].stiffness)) return 0;
        s->rows = rows;
        break;
    }
    case 3: {
        const bend_row *rows = take(r, h->count, sizeof *rows);
        if (!rows || h->extra) return 0;
        for (i=0; i<h->count; i++) {
            if (!isfinite(rows[i].curvature) || !isfinite(rows[i].stiffness) || !isfinite(rows[i].max_height_sq)) return 0;
            for (j=0; j<4; j++)
                if (rows[i].indices[j] >= n->particles || !isfinite(rows[i].weight[j]) || !isfinite(rows[i].mass[j])) return 0;
        }
        s->rows = rows;
        break;
    }
    case 4: {
        size_t count = (size_t)h->count + h->extra;
        const volume_row *rows = take(r, count, sizeof *rows);
        if (!rows || count > UINT32_MAX) return 0;
        for (i=0; i<count; i++)
            if (rows[i].particle >= n->particles || !finite_vec(rows[i].vector) || !isfinite(rows[i].weight)) return 0;
        s->rows = rows;
        break;
    }
    default:
        return 0;
    }
    return 1;
}

static int read_network(reader *r, network *n, uint32_t joints) {
    const network_header *h = take(r, 1, sizeof *h);
    uint32_t i, j;
    if (!h || !h->particles || !h->vertices || (h->axis != 0 && h->axis != 2)) return 0;
    n->h = *h;
    n->particles = take(r, h->particles, sizeof(particle));
    n->triangles = take(r, h->triangles, sizeof(triangle));
    n->vertices = take(r, h->vertices, sizeof(vertex));
    n->pins = take(r, h->pins, sizeof(pin));
    n->outputs = take(r, h->joints, sizeof(output));
    if (!n->particles || !n->vertices || !n->pins || !n->outputs || h->stages > r->available / sizeof(stage_header)) return 0;
    if (!n->triangles || !finite_vec(h->gravity) || !isfinite(h->density) || !isfinite(h->damping)) return 0;
    for (i=0; i<h->particles; i++) {
        const particle *p = n->particles+i;
        if (!finite_vec(p->position) || !isfinite(p->mass) || !isfinite(p->inv_mass) || p->mass<0 || p->inv_mass<0
            || !isfinite(p->drag) || !isfinite(p->lift)) return 0;
    }
    for (i=0; i<h->triangles; i++) {
        const triangle *t = n->triangles+i;
        if (t->a>=h->particles || t->b>=h->particles || t->c>=h->particles) return 0;
    }
    for (i=0; i<h->vertices; i++)
        for (j=0; j<4; j++) {
            const influence *b = n->vertices[i].bindings+j;
            if (b->joint>=joints || !isfinite(b->weight) || !finite_vec(b->position) || !finite_vec(b->normal)) return 0;
        }
    for (i=0; i<h->pins; i++)
        if (n->pins[i].particle >= h->particles || n->pins[i].vertex >= h->vertices) return 0;
    for (i=0; i<h->joints; i++) {
        if (n->outputs[i].joint >= joints || !isfinite(n->outputs[i].translation_weight)) return 0;
        for (j=0; j<12; j++) if (!isfinite(n->outputs[i].matrix[j])) return 0;
        for (j=0; j<3; j++) if (n->outputs[i].triangle[j] >= h->particles) return 0;
    }
    n->stages = calloc(h->stages, sizeof(stage));
    if (h->stages && !n->stages) return 0;
    for (i=0; i<h->stages; i++) if (!read_stage(r, n->stages+i, h)) return 0;
    return 1;
}

df_cloth_program *df_cloth_load(const void *data, size_t len) {
    df_cloth_program *p;
    const uint32_t *header;
    reader r;
    uint32_t i,j,k;
    if (!data || len < 16 || memcmp(data, "DFCL", 4)) return NULL;
    p = calloc(1, sizeof *p);
    if (!p) return NULL;
    p->bytes = malloc(len);
    if (!p->bytes) goto fail;
    memcpy(p->bytes, data, len);
    r.next = p->bytes;
    r.available = len;
    header = take(&r, 4, sizeof(uint32_t));
    if (header[1] != 2 || !header[2] || header[2] > UINT16_MAX || !header[3]
        || header[3] > r.available / sizeof(network_header)) goto fail;
    p->joints = header[2];
    p->networks = header[3];
    p->net = calloc(p->networks, sizeof(network));
    p->usage = calloc(p->joints, 1);
    if (!p->net || !p->usage) goto fail;
    for (i=0; i<p->networks; i++) {
        network *n = p->net+i;
        if (!read_network(&r, n, p->joints)) goto fail;
        for (j=0; j<n->h.vertices; j++) for (k=0; k<4; k++) {
            const influence *b = n->vertices[j].bindings+k;
            if (b->weight) p->usage[b->joint] |= DF_CLOTH_INPUT;
        }
        for (j=0; j<n->h.joints; j++) p->usage[n->outputs[j].joint] |= DF_CLOTH_OUTPUT;
        p->particles += n->h.particles;
        p->stages += n->h.stages;
        if (n->h.vertices > p->max_vertices) p->max_vertices = n->h.vertices;
    }
    if (!r.available) return p;
fail:
    df_cloth_unload(p);
    return NULL;
}

void df_cloth_unload(df_cloth_program *p) {
    uint32_t i;
    if (!p) return;
    if (p->net) for (i=0; i<p->networks; i++) free(p->net[i].stages);
    free(p->net);
    free(p->usage);
    free(p->bytes);
    free(p);
}
size_t df_cloth_joint_count(const df_cloth_program *p) { return p->joints; }
size_t df_cloth_particle_count(const df_cloth_program *p) { return p->particles; }
size_t df_cloth_stage_count(const df_cloth_program *p) { return p->stages; }
size_t df_cloth_network_count(const df_cloth_program *p) { return p->networks; }
const unsigned char *df_cloth_joint_usage(const df_cloth_program *p) { return p->usage; }

df_cloth_state *df_cloth_create(const df_cloth_program *p, const float rest[12]) {
    df_cloth_state *s;
    size_t at = 0;
    uint32_t i, j;
    if (!p || !rest) return NULL;
    s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->program = p;
    s->position = calloc(3 * p->particles + 2 * p->max_vertices, sizeof(vec3));
    if (!s->position) { free(s); return NULL; }
    s->previous = s->position + p->particles;
    s->surface_normals = s->previous + p->particles;
    s->reference = s->surface_normals + p->particles;
    s->normals = s->reference + p->max_vertices;
    for (i=0; i<p->networks; i++)
        for (j=0; j<p->net[i].h.particles; j++, at++)
            s->position[at] = s->previous[at] = position(rest, p->net[i].particles[j].position);
    return s;
}

void df_cloth_destroy(df_cloth_state *s) { if (s) { free(s->position); free(s); } }
void df_cloth_copy_particles(const df_cloth_state *s, float *dest) {
    memcpy(dest, s->position, s->program->particles * sizeof(vec3));
}

static void links(const stage *s, vec3 *points, float strength) {
    const link_row *rows = s->rows;
    uint32_t i;
    for (i=0; i<s->h.count; i++) {
        const link_row *r = rows+i;
        vec3 d = sub(points[r->b], points[r->a]);
        float n = length(d);
        if (n > 0) {
            float error = n - fmaxf(r->low, fminf(n, r->high));
            vec3 correction = mul(d, strength * error/n);
            points[r->a] = add(points[r->a], mul(correction,r->stiffness_a));
            points[r->b] = add(points[r->b], mul(correction,r->stiffness_b));
        }
    }
}

static void ranges(const stage *s, vec3 *points, vec3 *previous, const vec3 *reference, const vec3 *normals, float strength) {
    const range_row *rows = s->rows;
    uint32_t i;
    for (i=0; i<s->h.count; i++) {
        const range_row *r = rows+i;
        vec3 delta = add(sub(points[r->particle],reference[r->vertex]),v(FLT_EPSILON,FLT_EPSILON,FLT_EPSILON));
        float n = length(delta);
        vec3 axis = n > 0 ? mul(delta,1.f/n) : v(0,0,0);
        float radial = fminf((r->radius-n)*strength*r->stiffness,0.f);
        vec3 p = add(points[r->particle],mul(axis,radial));
        if (s->h.extra) {
            vec3 normal = normals[r->vertex];
            float distance = dot(axis,normal) * (n+radial);
            p = add(p,mul(normal,fminf(r->high,fmaxf(r->low,distance))-distance));
        }
        previous[r->particle] = sub(p,sub(points[r->particle],previous[r->particle]));
        points[r->particle] = p;
    }
}

static void bend(const stage *s, vec3 *points, float strength) {
    const bend_row *rows = s->rows;
    uint32_t i,j;
    for (i=0; i<s->h.count; i++) {
        const bend_row *r = rows+i;
        vec3 c = points[r->indices[2]];
        vec3 edge = sub(points[r->indices[3]],c);
        vec3 a = cross(edge,sub(points[r->indices[0]],c));
        vec3 b = cross(sub(points[r->indices[1]],c),edge);
        float edge_sq = dot(edge,edge);
        float height = edge_sq > 0 ? r->curvature * length(a) * length(b)/edge_sq : 0.f;
        vec3 correction;
        if (r->max_height_sq >= 0 && height*height > r->max_height_sq) continue;
        correction = mul(unit(add(unit(a),unit(b))),height);
        for (j=0; j<4; j++) correction = add(correction,mul(points[r->indices[j]],r->weight[j]));
        for (j=0; j<4; j++) {
            uint32_t k = r->indices[j];
            points[k] = add(points[k],mul(correction,r->weight[j]*r->mass[j]*r->stiffness*strength));
        }
    }
}

static void polar_frame(double m[3][3], float frame[12]) {
    double a[3][3] = {{0}}, eigen[3][3] = {{1,0,0},{0,1,0},{0,0,1}};
    int i,j,k,sweep;
    for (i=0; i<3; i++) for (j=0; j<3; j++) for (k=0; k<3; k++) a[i][j] += m[k][i]*m[k][j];
    for (sweep=0; sweep<12; sweep++) {
        int changed = 0;
        for (i=0; i<2; i++) for (j=i+1; j<3; j++) {
            double off = a[i][j], t, c, sn;
            if (fabs(off) <= DBL_EPSILON*(fabs(a[i][i])+fabs(a[j][j]))) continue;
            t = (a[j][j]-a[i][i])/(2*off);
            t = copysign(1.,t)/(fabs(t)+hypot(1.,t));
            c = 1./sqrt(1.+t*t);
            sn = c*t;
            a[i][i] -= t*off;
            a[j][j] += t*off;
            a[i][j] = a[j][i] = 0.;
            for (k=0; k<3; k++) {
                double x = eigen[k][i], y = eigen[k][j];
                eigen[k][i] = c*x-sn*y;
                eigen[k][j] = sn*x+c*y;
                if (k!=i && k!=j) {
                    x = a[k][i];
                    y = a[k][j];
                    a[k][i] = a[i][k] = c*x-sn*y;
                    a[k][j] = a[j][k] = sn*x+c*y;
                }
            }
            changed = 1;
        }
        if (!changed) break;
    }
    for (i=0; i<3; i++) for (j=0; j<3; j++) {
        double value = 0.;
        for (k=0; k<3; k++) {
            double projected = m[i][0]*eigen[0][k]+m[i][1]*eigen[1][k]+m[i][2]*eigen[2][k];
            value += projected*eigen[j][k]/(sqrt(fmax(0.,a[k][k])) + FLT_EPSILON);
        }
        frame[4*i+j] = (float)value;
    }
}

static void volume(const stage *s, vec3 *points, float strength) {
    const volume_row *rows = s->rows;
    vec3 center = v(0,0,0);
    float frame[12] = {0};
    double m[3][3] = {{0}};
    uint32_t i;
    int j, k;
    for (i=0; i<s->h.count; i++) center = add(center,mul(points[rows[i].particle],rows[i].weight));
    for (i=0; i<s->h.count; i++) {
        vec3 d = mul(sub(points[rows[i].particle],center),rows[i].weight);
        double target[3] = {d.x,d.y,d.z};
        double source[3] = {rows[i].vector.x,rows[i].vector.y,rows[i].vector.z};
        for (j=0; j<3; j++) for (k=0; k<3; k++) m[j][k] += target[j]*source[k];
    }
    polar_frame(m,frame);
    column(frame,3,center);
    rows += s->h.count;
    for (i=0; i<s->h.extra; i++) {
        uint32_t particle_index = rows[i].particle;
        vec3 target = position(frame,rows[i].vector);
        points[particle_index] = add(points[particle_index],mul(sub(target,points[particle_index]),rows[i].weight*strength));
    }
}

static void write_joints(const network *n, const vec3 *points, float *matrices) {
    uint32_t i;
    for (i=0; i<n->h.joints; i++) {
        const output *o = n->outputs+i;
        float *dest = matrices + (size_t)o->joint*12;
        vec3 a = points[o->triangle[0]], b = points[o->triangle[1]], c = points[o->triangle[2]];
        vec3 center = mul(add(add(a,b),c),1.f/3.f);
        vec3 ax, ay, az;
        float basis[12];
        uint32_t x=n->h.axis, y=(x+1)%3, z=(x+2)%3;
        a = sub(a,center);
        b = sub(b,center);
        column(basis,0,a);
        column(basis,1,b);
        column(basis,2,cross(a,b));
        column(basis,3,center);
        ax = direction(basis,get_column(o->matrix,x));
        ay = cross(direction(basis,get_column(o->matrix,z)),ax);
        az = cross(ax,ay);
        column(dest,x,unit(ax));
        column(dest,y,unit(ay));
        column(dest,z,unit(az));
        column(dest,3,add(direction(basis,get_column(o->matrix,3)),mul(center,o->translation_weight)));
    }
}

static void update_normals(const network *n, const vec3 *points, vec3 *normals) {
    uint32_t i;
    memset(normals,0,n->h.particles*sizeof *normals);
    for (i=0; i<n->h.triangles; i++) {
        triangle t=n->triangles[i];
        vec3 normal=cross(sub(points[t.b],points[t.a]),sub(points[t.c],points[t.a]));
        normals[t.a]=add(normals[t.a],normal);
        normals[t.b]=add(normals[t.b],normal);
        normals[t.c]=add(normals[t.c],normal);
    }
    for (i=0; i<n->h.particles; i++) normals[i]=unit(normals[i]);
}

static float clamp_speed(float speed) { return fmaxf(-20.f,fminf(20.f,speed)); }

static vec3 air_force(const particle *p, vec3 velocity, vec3 normal, float drag, float lift) {
    float facing;
    vec3 force;
    velocity=v(clamp_speed(velocity.x),clamp_speed(velocity.y),clamp_speed(velocity.z));
    facing=dot(velocity,normal);
    force=mul(velocity,-fabsf(facing)*p->mass*p->drag*drag);
    if (lift>0.f) {
        if (facing<0.f) normal=mul(normal,-1.f);
        force=add(force,mul(cross(cross(normal,velocity),velocity),p->mass*p->lift*lift));
    }
    return force;
}

int df_cloth_step(df_cloth_state *s, float dt, float *pose, const float *forces,
                  const float *strengths, const float *gravity_xyz, const df_cloth_air *air) {
    const df_cloth_program *program;
    static const df_cloth_air still_air = {{0,0,0},1.f,0.f};
    vec3 wind;
    size_t start = 0;
    uint32_t i,j,k;
    if (!s || !pose || !isfinite(dt) || dt <= 0) return 0;
    program = s->program;
    if (!air) air=&still_air;
    wind=v(air->velocity[0],air->velocity[1],air->velocity[2]);
    for (i=0; i<program->networks; i++) {
        const network *n = program->net+i;
        vec3 *points = s->position+start, *old = s->previous+start;
        vec3 gravity = gravity_xyz ? v(gravity_xyz[3*i],gravity_xyz[3*i+1],gravity_xyz[3*i+2]) : n->h.gravity;
        float retain = powf(fmaxf(1.f-n->h.damping,0.f),dt);
        float density = n->h.density>0.f ? .5f/n->h.density : 0.f;
        float drag = density*air->drag_scale;
        float lift = air->lift_scale>.01f ? density*air->lift_scale : 0.f;
        vec3 *surface = s->surface_normals+start;
        for (j=0; j<n->h.vertices; j++) {
            vec3 point = v(0,0,0), normal = v(0,0,0);
            for (k=0; k<4; k++) {
                const influence *b = n->vertices[j].bindings+k;
                if (b->weight) {
                    const float *m = pose+(size_t)b->joint*12;
                    point = add(point,mul(position(m,b->position),b->weight));
                    normal = add(normal,mul(direction(m,b->normal),b->weight));
                }
            }
            s->reference[j] = point;
            s->normals[j] = normal;
        }
        for (j=0; j<n->h.pins; j++) {
            const pin *p = n->pins+j;
            points[p->particle] = old[p->particle] = s->reference[p->vertex];
        }
        for (j=0; j<n->h.particles; j++) {
            const particle *p = n->particles+j;
            vec3 force = mul(gravity,p->mass);
            vec3 current = points[j];
            if (p->inv_mass && (drag || lift)) {
                vec3 velocity=sub(mul(sub(current,old[j]),1.f/dt),wind);
                force=add(force,air_force(p,velocity,surface[j],drag,lift));
            }
            if (forces) {
                const float *external = forces+3*(start+j);
                force = add(force,v(external[0],external[1],external[2]));
            }
            points[j] = add(add(current,mul(sub(current,old[j]),retain)),mul(force,p->inv_mass*dt*dt));
            old[j] = current;
        }
        for (j=0; j<n->h.stages; j++) {
            const stage *st = n->stages+j;
            float strength = strengths ? *strengths++ : 1.f;
            if (strength <= 0) continue;
            switch (st->h.type) {
            case 1: links(st,points,strength); break;
            case 2: ranges(st,points,old,s->reference,s->normals,strength); break;
            case 3: bend(st,points,strength); break;
            case 4: volume(st,points,strength); break;
            }
        }
        update_normals(n,points,surface);
        write_joints(n,points,pose);
        start += n->h.particles;
    }
    return 1;
}
