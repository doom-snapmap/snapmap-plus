/* The writer takes clockwise, big-endian corners from the live selection.
 * Small artificial draws exercise the same code without installing any content. */
#define SH_EXPLORER_GEOMETRY_TEST
#include "../src/backend/asset_explorer_output.c"
#include <assert.h>

static int exported;
int sh_asset_fail(char *why, size_t cap, const char *fmt, ...)
{
    (void)why; (void)cap; (void)fmt;
    return 0;
}

int sh_asset_export_selection(const sh_export_model *m, int kind, int glb, const char *root, const char *stem,
                              const volatile long *cancelled, char *why, size_t cap)
{
    (void)cancelled;
    (void)kind; (void)glb; (void)root; (void)stem; (void)why; (void)cap;
    assert(m->prim == 4 && m->nv == 4 && m->ni == 6 && m->ns == 1);
    assert(m->idx[0] == 0 && m->idx[1] == 2 && m->idx[2] == 1);
    assert(m->idx[3] == 0 && m->idx[4] == 3 && m->idx[5] == 2);
    assert(m->uv[0] == -3 && m->uv[1] == 2);
    assert(m->nrm[0] == 127 && m->nrm[1] == 255);
    assert(!strcmp(m->surf[0].material, "props/paint"));
    ++exported;
    return 1;
}

static void vertex(unsigned char v[48], float x, float y, float z)
{
    memset(v, 0, 48);
    xo_put_float(v, x); xo_put_float(v + 4, y); xo_put_float(v + 8, z);
    xo_put_float(v + 12, .25f); xo_put_float(v + 16, .75f);
    xo_put_float(v + 32, -3); xo_put_float(v + 36, 2);
    v[20] = 255; v[21] = 128; v[22] = 128;
    v[24] = 128; v[25] = 255; v[27] = 237;
    v[40] = 2; v[41] = 3;
}

static uint32_t u32(const char *p)
{
    uint32_t n;
    memcpy(&n, p, 4);
    return _byteswap_ulong(n);
}

static int options(xo_mesh *m, const char *json)
{
    sh_json_object args;
    assert(sh_json_parse_object(json, strlen(json), 8, &args));
    sh_asset_request req = {0};
    req.args = &args;
    int ok = xo_options(m, &req) && (strcmp(m->dest, "new") || xo_new_title(m, &req));
    sh_json_object_free(&args);
    return ok;
}

static void collision(void)
{
    xo_mesh m = {0};
    unsigned char v[9][48];
    for (int i = 0; i < 8; ++i) vertex(v[i], i & 1, (i>>1)&1, (i>>2)&1);
    vertex(v[8], .5f, .5f, .5f);
    assert(options(&m, "{\"collision\":\"mesh\"}"));
    for (int i = 0; i < 8; ++i) assert(xo_face(&m, "solid", v[i], v[i^1], v[8], 12));
    assert(xo_transform(&m));
    for (int hull = 0; hull <= 1; ++hull) {
        sh_text_buf bytes = {0};
        if (hull) assert(options(&m, "{\"collision\":\"hull\"}"));
        assert(xo_collision(&m, &bytes));
        const char *p = bytes.p;
        assert(!memcmp(p, "BCM8", 4) && !memcmp(p+bytes.n-4, "BCM8", 4));
        assert(!u32(p+57) && u32(p+61) == 1 && u32(p+65) + 101 == bytes.n);
        p += 97;
        unsigned faces = hull ? 12 : 8;
        assert(u32(p+60) == faces && u32(p+68) == 3*faces+4 && u32(p+76) == 3*faces);
        const char *points = p + u32(p+88);
        for (unsigned j = 0; hull && j < faces*3; ++j)
            assert(fabs(xo_float((const unsigned char *)points + 16*j)) == .5);
        free(bytes.p);
    }
    xo_free(&m);
}

/* More polygons than a single BCM8 area can hold. A plane crossing
 * the long faces must partition the surface without losing area. */
static void collision_partition(void)
{
    xo_mesh m = {0};
    unsigned char a[48], b[48], c[48];
    assert(options(&m, "{\"collision\":\"mesh\"}"));
    assert(!xc_fits(2622));
    for (int j = 0; j < 2622; ++j) {
        float x = (float)(j%57), y = (float)(j/57);
        vertex(a,x,y,0); vertex(b,x,y+1,0); vertex(c,x+1,y,0);
        assert(xo_face(&m,"wall",a,b,c,12));
    }
    assert(xo_transform(&m));
    sh_text_buf bytes = {0};
    assert(xo_collision(&m,&bytes));
    unsigned nodes = u32(bytes.p+57);
    const char *p = bytes.p + 61 + nodes*16;
    unsigned areas = u32(p);
    p += 4;
    assert(nodes && areas == nodes+1);
    double area = 0;
    for (unsigned i = 0; i < areas; ++i) {
        unsigned size = u32(p);
        p += 32;
        assert(size == u32(p) && p+size <= bytes.p+bytes.n-4);
        unsigned bits = 0;
        for (int k = 0; k < 4; ++k) bits += (u32(p+60+8*(k ? k+1 : 0))+7)/8;
        assert(((bits+15)&~15u) <= 928);
        unsigned faces = u32(p+60);
        assert(u32(p+84) == 3*faces);
        const unsigned char *v = (const unsigned char *)p + u32(p+88);
        for (unsigned j = 0; j < faces; ++j, v+=48) {
            double x = xo_float(v), y = xo_float(v+4);
            area += .5*((xo_float(v+16)-x)*(xo_float(v+36)-y) - (xo_float(v+32)-x)*(xo_float(v+20)-y));
        }
        p += size;
    }
    assert(fabs(area - 1311) < .001 && p == bytes.p + bytes.n - 4);
    free(bytes.p);
    xo_free(&m);
}

static void round_trip(void)
{
    xo_mesh m = {0};
    unsigned char a[48], b[48], c[48], d[48];
    vertex(a, 10, 20, 3); vertex(b, 12, 20, 3);
    vertex(c, 12, 20, 8); vertex(d, 10, 20, 8);
    assert(options(&m, "{\"overrides\":{\"wall\":\"props/paint\"},\"scale\":2,\"yaw\":90}"));
    assert(xo_face(&m, "wall", a, b, c, 32));
    assert(xo_face(&m, "wall", a, c, d, 32));
    assert(xo_transform(&m));
    assert(m.nv == 4 && m.ni == 6 && m.nd == 1);
    assert(m.bounds.lo[1] == -2 && m.bounds.hi[1] == 2);
    assert(m.bounds.lo[2] == 0 && m.bounds.hi[2] == 10);
    sh_text_buf bytes = {0}, second = {0};
    assert(xo_encode(&m, &bytes) && xo_encode(&m, &second));
    assert(bytes.n == second.n && !memcmp(bytes.p, second.p, bytes.n));
    const char *p = bytes.p;
    assert(!memcmp(p, "\x1bLMB\x50\xe5\xbc\x05", 8) && u32(p + 8) == 1);
    p += 12;
    assert(!memcmp(p, "\x0b\0\0\0props/paint", 15));
    p += 15;
    assert(xo_crc32("123456789") == 0xcbf43926u);
    assert(u32(p) == xo_crc32("props/paint") && u32(p + 12) == 0);
    assert(u32(p + 16) == 4 && u32(p + 20) == 6 && u32(p + 24) == 0x1801f);
    p += 68;
    const unsigned char *v = (const unsigned char *)p;
    assert(xo_float(v + 4) == -2 && xo_float(v + 8) == 0);
    assert(xo_float(v + 12) == -3 && xo_float(v + 16) == 2);
    assert(v[20] == 127 && v[21] == 255 && v[24] == 0 && v[27] == 237);
    assert(u32(p + 28) == 0 && u32(p + 32) == 0 && u32(p + 40) == 0xffff0000u);
    p += 4 * 48;
    assert(!memcmp(p, "\0\0\0\1\0\2\0\0\0\2\0\3", 12));
    p += 12;
    assert(xo_float((const unsigned char *)p + 20) == 10 && !memcmp(p + 28, "\x1bLMB", 4));
    p += 32;
    assert(u32(p) == 1 && !memcmp(p + 4, "\x0b\0\0\0props/paint", 15));
    p += 19;
    assert(u32(p) == 0 && u32(p + 4) == 0 && u32(p + 8) == 3 && p + 12 == bytes.p + bytes.n);
    assert(xo_interchange(&m, 0, 1, "folder", "name", NULL, 0) && exported == 1);
    free(bytes.p); free(second.p);
    xo_free(&m);
}

static void split_and_seams(void)
{
    xo_mesh m = {0};
    unsigned char a[48], b[48], c[48];
    assert(options(&m, "{\"pivot\":\"picked\",\"point\":[0,2,3]}"));
    for (unsigned i = 0; i < 65538; i += 3) {
        vertex(a, (float)i, 1, 3); vertex(b, (float)i + 1, 3, 4); vertex(c, (float)i + 2, 2, 5);
        assert(xo_face(&m, "a", a, b, c, 12));
    }
    assert(m.nd == 2 && m.first->nv == 65535 && m.last->nv == 3);
    xo_put_float(a + 12, .5f);
    assert(xo_face(&m, "a", a, b, c, 12) && m.last->nv == 4);
    assert(xo_face(&m, "b", a, b, c, 12) && m.nd == 3);
    assert(xo_transform(&m));
    assert(m.bounds.lo[0] == 0 && m.bounds.hi[0] == 65537 && m.bounds.lo[1] == -1 && m.bounds.lo[2] == 0);
    assert(xo_float(m.first->verts[0].data + 12) == .25f);
    xo_free(&m);
}

/* Optional cabinet=<path> checks an actual default-pivot extraction without storing game data.
 * In BFG Division aim from (130,2880,-490) along +Y and select the nearest object. */
static void check_cabinet(const char *path)
{
    static const char material[] = "models/mapobjects/prop/arcademachine";
    const size_t len = sizeof material - 1;
    FILE *f = NULL;
    assert(!fopen_s(&f, path, "rb"));
    char *data = malloc(97204);
    assert(data && fread(data, 1, 97204, f) == 97204 && fgetc(f) == EOF);
    fclose(f);
    assert(!memcmp(data, "\x1bLMB", 4) && u32(data + 8) == 1);
    assert((unsigned char)data[12] == len && !memcmp(data + 16, material, len));
    const char *p = data + 16 + len;
    assert(u32(p) == xo_crc32(material) && !u32(p + 12));
    assert(u32(p + 16) == 1693 && u32(p + 20) == 2622 * 3 && u32(p + 24) == 0x1801f);
    const unsigned char *v = (const unsigned char *)p + 68;
    const unsigned char *ix = v + 1693 * 48;
    xo_mesh mesh = {0};
    assert(options(&mesh, "{\"pivot\":\"origin\"}"));
    for (unsigned t = 0; t < 2622; ++t) {
        unsigned tri[3];
        for (int k = 0; k < 3; ++k) {
            tri[k] = ix[0] * 256u + ix[1];
            assert(tri[k] < 1693);
            ix += 2;
        }
        assert(xo_face(&mesh, material, v + tri[0] * 48, v + tri[1] * 48, v + tri[2] * 48, 12));
    }
    assert(xo_transform(&mesh));
    assert(mesh.bounds.lo[2] == 0 && fabs(mesh.bounds.hi[2] - 127.552) < 0.001);
    sh_text_buf bytes = {0};
    assert(xo_encode(&mesh, &bytes) && bytes.n == 97204 && !memcmp(data, bytes.p, bytes.n));
    free(bytes.p);
    sh_text_buf collision = {0};
    assert(options(&mesh, "{\"collision\":\"mesh\"}") && xo_collision(&mesh,&collision));
    unsigned nodes = u32(collision.p+57);
    assert(nodes > 0 && u32(collision.p+61+16*nodes) == nodes+1);
    const char *area = collision.p+65+16*nodes;
    printf("Cabinet BCM8: %u nodes, faces per area",nodes);
    for (unsigned i = 0; i <= nodes; ++i) {
        unsigned faces = u32(area+32+60);
        printf(" %u",faces);
        assert(faces && xc_fits(faces));
        area += 32 + u32(area);
    }
    puts("");
    assert(area == collision.p+collision.n-4);
    free(collision.p);
    free(data);
    xo_free(&mesh);
    puts("Cabinet round trip passed.");
}

int main(int argc, char **argv)
{
    round_trip();
    collision();
    collision_partition();
    split_and_seams();
    xo_mesh m = {0};
    assert(!options(&m, "{\"pivot\":\"picked\",\"point\":[1,2]}"));
    assert(options(&m, "{}") && !strcmp(m.dest, "managed"));
    assert(options(&m, "{\"destination\":\"pack0001\"}") && !strcmp(m.dest, "pack0001"));
    assert(options(&m, "{\"destination\":\"new\",\"newMod\":\"Yellow arms\"}") && !strcmp(m.new_mod, "Yellow arms"));
    assert(!options(&m, "{\"destination\":\"new\"}"));
    assert(!options(&m, "{\"destination\":\"new\",\"newMod\":\"   \"}"));
    assert(!options(&m, "{\"destination\":\"new\",\"newMod\":\"../escape\"}"));
    assert(!options(&m, "{\"destination\":\"new\",\"newMod\":\"C:\\\\test\"}"));
    assert(!options(&m, "{\"destination\":\"new\",\"newMod\":\"bad\\nname\"}"));
    assert(!options(&m, "{\"destination\":\"new\",\"newMod\":\"Extracted assets\"}"));
    assert(!options(&m, "{\"scale\":0}"));
    assert(!options(&m, "{\"scale\":1e100}"));
    assert(!options(&m, "{\"label\":\"abc\\u0000x\"}"));
    assert(!xo_face(&m, "../other", NULL, NULL, NULL, 12));
    assert(!xo_face(&m, "wall", NULL, NULL, NULL, 20));
    xo_free(&m);
    for (int i = 1; i < argc; ++i)
        if (!strncmp(argv[i], "cabinet=", 8)) check_cabinet(argv[i] + 8);
    puts("Asset Explorer output tests passed.");
    return 0;
}
