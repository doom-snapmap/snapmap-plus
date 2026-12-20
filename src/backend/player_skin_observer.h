/* The sync rig has 91 joints. MP movement uses 140, with a different
 * bind pose and palette. Construct the observer view from the installed
 * resources at open time. Never modify a shared mesh or animation. */
#ifndef SH_PLAYER_SKIN_OBSERVER_H
#define SH_PLAYER_SKIN_OBSERVER_H

typedef unsigned char skin_byte;
typedef struct skin_reader {
    const skin_byte *at, *end, *remap;
    unsigned count;
} skin_reader;

static const skin_byte *skin_take(skin_reader *r, size_t n)
{
    if (n > (size_t)(r->end - r->at)) return NULL;
    r->at += n;
    return r->at - n;
}

static unsigned skin_u32(const skin_byte *p)
{
    unsigned v;
    memcpy(&v, p, 4);
    return _byteswap_ulong(v);
}

static void skin_put(skin_byte *p, unsigned v)
{
    v = _byteswap_ulong(v);
    memcpy(p, &v, 4);
}

static int skin_string(skin_reader *r, const skin_byte **text, unsigned *size)
{
    const skin_byte *p = skin_take(r, 4);
    if (!p) return 0;
    memcpy(size, p, 4);
    return (*text = skin_take(r, *size)) != NULL;
}

static int skin_header(skin_reader *r, unsigned joints)
{
    unsigned n;
    const skin_byte *p = skin_take(r, 12);
    if (!p || skin_u32(p) != 0x2b024d4d || !skin_string(r, &p, &n)) return 0;
    if (joints == 96) {
        static const char *const rigs[] = { "md6/player/human/base/assets/mesh/mp.md6skl",
            "md6/player/human/base/assets/mesh/arms.md6skl", "md6/player/human/base/assets/mesh/marine.md6skl" };
        size_t i = 0;
        for (; i < _countof(rigs); i++)
            if (n == strlen(rigs[i]) && !_strnicmp((const char *)p, rigs[i], n)) break;
        if (i == _countof(rigs)) return 0;
    }
    if (!skin_take(r, 25) || !skin_string(r, &p, &n) || !(p = skin_take(r, 2)) ||
        p[0] || p[1] != joints || !(r->remap = skin_take(r, joints)) ||
        !(p = skin_take(r, 28)) || skin_u32(p + 24) || !(p = skin_take(r, 40))) return 0;
    r->count = skin_u32(p + 36);
    return r->count && r->count <= 256;
}

/* Positions and directions in the two retail rest poses. Left mirrors
 * right. Rotate each segment by the shortest arc between the two bones
 * and blend at the elbow and wrist with the stored vertex influences. */
static void skin_fit(const float src[9], float dst[9], unsigned j, float weight)
{
    static const float fit[][15] = {
        {-1.81f,-11.51f,74.6f, -1.59f,-10.31f,77.18f,
         .8802f,.3297f,.3414f, -.2456f,.932f,-.2666f, -.4061f,.1508f,.9013f},
        {5.58f,-21.44f,67.06f, -.92f,-19.55f,65.66f,
         .7827f,.4483f,.4318f, -.4307f,.8909f,-.1442f, -.4493f,-.0731f,.8904f},
        {19.4f,-24.81f,64.8f, 7.75f,-28.53f,57.36f,
         .8847f,.2709f,.3794f, -.2615f,.9621f,-.0773f, -.386f,-.0309f,.922f}
    };
    int left = j >= 31 && j <= 57;
    if (left) j -= 28;
    if (j < 3 || j > 29) {
        for (int k = 0; k < 9; k++) dst[k] += src[k] * weight;
        float z = src[2];
        dst[2] -= weight * (z < 56.5f ? z * .08f : z < 80 ? 4.52f - (z - 56.5f) * .096f : 2.264f);
        return;
    }
    const float *a = fit[j == 29 ? 0 : j >= 24 ? 1 : 2];
    for (int k = 0; k < 9; k += 3) {
        float x = src[k] - (k ? 0 : a[0]);
        float y = (left ? -src[k+1] : src[k+1]) - (k ? 0 : a[1]);
        float z = src[k+2] - (k ? 0 : a[2]);
        for (int i = 0; i < 3; i++) {
            const float *m = a + 6 + i*3;
            float v = m[0]*x + m[1]*y + m[2]*z + (k ? 0 : a[3+i]);
            dst[k+i] += left && i == 1 ? -weight*v : weight*v;
        }
    }
}

static int skin_rebind(skin_byte *v, unsigned nv, unsigned offset,
                       const skin_byte *inverse, const skin_byte *palette)
{
    /* 91-joint sync index -> MP index, including metacarpals and roll bones. */
    static const skin_byte joint[] = {
        0,0,111,111,111,113,114,111,115,116,117,111,118,119,120,111,121,122,123,111,124,125,126,111,
        110,110,110,110,109,107,89,89,89,91,92,89,93,94,95,89,96,97,98,89,99,100,101,89,102,103,104,89,
        88,88,88,88,87,85,0,0,0,8,9,10,11,12,128,129,130,131,13,14,16,84,85,106,107,17,18
    };
    if (offset >= 96) return 0;
    for (unsigned k = 0; k < nv; k++, v += 48) {
        float src[9], dst[9] = {0};
        for (int i = 0; i < 3; i++) {
            unsigned u = skin_u32(v + 4*i);
            memcpy(src+i, &u, 4);
            src[i+3] = v[20+i] / 127.5f - 1;
            src[i+6] = v[24+i] / 127.5f - 1;
        }
        float w[4] = {0, (v[27]&127)/254.f, (v[23]>>4)/45.f, (v[23]&15)/60.f};
        w[0] = 1-w[1]-w[2]-w[3];
        for (int i = 0; i < 4; i++) {
            unsigned index = offset + v[28+i];
            if (index >= 96 || inverse[index] >= _countof(joint)) return 0;
            unsigned j = inverse[index];
            v[28+i] = palette[joint[j]];
            if (w[i]) skin_fit(src, dst, j, w[i]);
        }
        for (int i = 0; i < 3; i++) {
            unsigned u;
            memcpy(&u, dst+i, 4);
            skin_put(v + 4*i, u);
        }
        for (int i = 0; i < 6; i++) {
            float val = dst[3+i] * 127.5f + 128.f;
            v[20+i+i/3] = (skin_byte)(val < 0 ? 0 : val > 255 ? 255 : val);
        }
    }
    return 1;
}

/* Stock sync bodies omit the head and some or all of the torso. Use
 * the complete Praetor set or the unarmored base with the bare arms. */
enum { SKIN_CUSTOM, SKIN_BARE, SKIN_PRAETOR };
static int skin_surfaces(skin_reader *r, int mode, int sync, const skin_byte *palette,
                         skin_byte **out, skin_byte **records, unsigned *count)
{
    skin_byte inverse[96] = {0};
    if (sync) for (unsigned i = 0; i < 96; i++) {
        if (r->remap[i] >= 96) return 0;
        inverse[r->remap[i]] = (skin_byte)i;
    }
    for (unsigned k = 0; k < r->count; k++) {
        const skin_byte *start = r->at, *label, *mat, *p;
        unsigned ln, mn;
        if (!skin_string(r, &label, &ln) || !skin_string(r, &mat, &mn) ||
            !(p = skin_take(r, 37))) return 0;
        unsigned nv = skin_u32(p+5), nt = skin_u32(p+9);
        const skin_byte *verts = skin_take(r, 48ull * nv);
        if (!verts || !skin_take(r, 6ull * nt) || !(p = skin_take(r, 17)) ||
            p[12] || skin_u32(p+13)) return 0;
        if (mode == SKIN_BARE) {
            if (sync && (ln != 8 || memcmp(label, "armsMesh", 8))) continue;
            if (!sync && !(ln == 18 && !memcmp(label, "uac_base_body_mesh", 18)) &&
                !(ln == 18 && !memcmp(label, "doom_marine_helmet", 18))) continue;
        } else if (mode == SKIN_PRAETOR && (ln < 12 || memcmp(label, "doom_marine_", 12))) continue;
        size_t len = r->at - start;
        memcpy(*out, start, len);
        if (sync) {
            skin_byte *desc = *out + (p - start);
            if (!skin_rebind(*out + (verts-start), nv, skin_u32(p), inverse, palette)) return 0;
            skin_put(desc, 0);
            skin_put(desc+4, 67);
        }
        *out += len;
        memcpy(*records, mat-4, (size_t)mn+4);
        *records += (size_t)mn+4;
        skin_put(*records, (*count)++);
        skin_put(*records+4, 0);
        skin_put(*records+8, nt);
        *records += 12;
    }
    return 1;
}

static skin_byte *skin_observer(const skin_byte *stock, size_t n, const skin_byte *source,
                                size_t m, int mode, size_t *length)
{
    if (!stock || n > 67108864 || m > 67108864) return NULL;
    skin_reader mp = {stock, stock+n}, sync = {0};
    if (!skin_header(&mp, 144)) return NULL;
    if (mode != SKIN_PRAETOR) {
        if (!source) return NULL;
        sync.at = source;
        sync.end = source+m;
        if (!skin_header(&sync, 96)) return NULL;
    }
    skin_byte *data = HeapAlloc(GetProcessHeap(), 0, 2*(n+m)+8);
    if (!data) return NULL;
    size_t head = mp.at - stock;
    memcpy(data, stock, head);
    skin_byte *out = data + head, *table = data + n+m, *records = table;
    unsigned count = 0;
    if ((mode != SKIN_CUSTOM && !skin_surfaces(&mp, mode, 0, mp.remap, &out, &records, &count)) ||
        (mode != SKIN_PRAETOR && !skin_surfaces(&sync, mode, 1, mp.remap, &out, &records, &count)) ||
        !count || (mode == SKIN_BARE && count != 3) || (mode == SKIN_PRAETOR && count != 4)) {
        HeapFree(GetProcessHeap(), 0, data);
        return NULL;
    }
    skin_put(data+head-4, count);
    memmove(out+4, table, records-table);
    skin_put(out, count);
    out += 4 + (records-table);
    memcpy(out, stock, 4);
    *length = (size_t)(out-data)+4;
    return data;
}
#endif
