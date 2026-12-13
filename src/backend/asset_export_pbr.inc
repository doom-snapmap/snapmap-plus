/* Model textures share one source resolver and one set of pixel conversions.
 * Only the bindings, image names and page layouts survive a material. */
typedef struct model_material {
    const char *name;
    sh_pages_atlas pages;
    int base, normal, mr, specular, roughness, metallic;
} model_material;

typedef struct model_image {
    char path[320], digest[65];
    const char *suffix;
    int sampler;
} model_image;

typedef struct model_textures {
    xctx *ctx;
    sh_glb_images *glb; /* NULL writes OBJ companions directly. */
    model_image *images;
    model_material *materials;
    int count, capacity, nmat;
} model_textures;

typedef struct pixels {
    unsigned char *data;
    unsigned w, h, format;
    int vt;
} pixels;

static const char *const plane_names[] = { "albedo", "normal", "specular", "smoothness", "emissive" };

static const char *channel_image(const sh_asset_channel_ref *refs, int n, int plane)
{
    for (int i = 0; i < n; ++i)
        if (!strcmp(refs[i].channel, plane_names[plane])) return refs[i].image;
    return NULL;
}

static int virtual_plane(const char *name, const sh_material_maps *maps, int plane, pixels *p)
{
    p->vt = 1;
    int r = sh_vt_channel_read(name, maps->pages_stem[0] ? maps->pages_stem : NULL, plane,
                               EXPORT_VT_EDGE, &p->data, &p->w, &p->h, NULL);
    sh_export_vt_fn legacy = vt_reader();
    if (!r && plane == SH_VT_PLANE_ALBEDO && !maps->pages_stem[0] && legacy)
        r = legacy(name, EXPORT_VT_EDGE, &p->data, &p->w, &p->h);
    return r;
}

/* Transfer an atlas plane to the writer, or resolve a discrete map with VT
 * fallback. A missing image is optional. A failed VT decode is an error. */
static int model_plane(model_material *mat, int flags, const sh_material_maps *maps,
                       const sh_asset_channel_ref *refs, int n, int plane, pixels *p)
{
    sh_pages_atlas *a = &mat->pages;
    if (a->cells) {
        unsigned char **src = plane == SH_VT_PLANE_ALBEDO ? &a->rgba :
                              plane == SH_VT_PLANE_NORMAL ? &a->normal : &a->spec_gloss;
        p->w = a->w; p->h = a->h; p->vt = 1;
        p->data = *src; *src = NULL;
        return p->data != NULL;
    }
    const char *image = channel_image(refs, n, plane);
    if (image) {
        char why[SH_ASSETS_WHY_MAX];
        if (image_rgba_format(image, flags, &p->data, &p->w, &p->h, &p->format, why, sizeof why)) return 1;
    }
    if (!maps->virtual_textured && plane != SH_VT_PLANE_ALBEDO && channel_image(refs, n, SH_VT_PLANE_ALBEDO))
        return 0;
    return virtual_plane(mat->name, maps, plane, p);
}

static int model_image_path(model_textures *t, model_image *im, const char *name)
{
    char raw[320];
    for (unsigned attempt = 0; ; ++attempt) {
        if (attempt || strlen(name) + strlen(im->suffix) + 4 > 255)
            sprintf_s(raw, sizeof raw, "textures/%s_%u%s.png", im->digest, attempt, im->suffix);
        else
            sprintf_s(raw, sizeof raw, "textures/%s%s.png", name, im->suffix);
        if (!sh_asset_export_safe_relpath(raw, im->path, sizeof im->path)) return 0;
        for (char *q = im->path; *q; ++q) {
            if (*q == '\\') *q = '/';
            if (*q == ' ' || *q == '#') *q = '_';
        }
        int i = 0;
        while (i < t->count && _stricmp(im->path, t->images[i].path)) ++i;
        if (i == t->count) return 1;
    }
}

/* Deduplicate only within the same semantic and sampler. Blender shares
 * image color space across all nodes referencing one file. */
static int model_png(model_textures *t, const model_material *mat, const char *suffix,
                     const unsigned char *px, unsigned w, unsigned h, int channels, int *slot)
{
    xctx *c = t->ctx;
    size_t len;
    unsigned char *png = sh_asset_png_encode(px, w, h, channels, &len);
    if (!png) return sh_asset_fail(c->why, c->why_cap, "A model texture could not be encoded as PNG.");
    model_image im = {0};
    im.suffix = suffix;
    im.sampler = mat->pages.cells != NULL;
    sh_sha256 hash;
    sh_sha256_init(&hash);
    sh_sha256_update(&hash, png, len);
    sh_sha256_hex(&hash, im.digest, 64);
    for (int i = 0; i < t->count; ++i) {
        const model_image *other = &t->images[i];
        if (im.sampler == other->sampler && !strcmp(suffix, other->suffix) && !strcmp(im.digest, other->digest)) {
            *slot = i;
            free(png);
            return 1;
        }
    }
    if (t->count == t->capacity) {
        int capacity = t->capacity ? t->capacity * 2 : 8;
        model_image *images = realloc(t->images, (size_t)capacity * sizeof *images);
        if (!images) {
            free(png);
            return sh_asset_fail(c->why, c->why_cap, "There was not enough memory for the model's textures.");
        }
        t->images = images; t->capacity = capacity;
    }
    int ok;
    if (t->glb) {
        sprintf_s(im.path, sizeof im.path, "%s%s", mat->name, suffix);
        ok = sh_glb_stage_png(t->glb, png, len);
    } else {
        ok = model_image_path(t, &im, mat->name) && put_named(c, im.path, png, len);
    }
    free(png);
    if (!ok) {
        if (!c->why[0]) sh_asset_fail(c->why, c->why_cap, "A model texture could not be written to the chosen folder.");
        return 0;
    }
    *slot = t->count;
    t->images[t->count++] = im;
    return 1;
}

static unsigned char normal_byte(float v) { return (unsigned char)(128.0f + 127.5f * v); }

/* A spareBumpMap binding can reference ordinary RGB, even with a shader
 * reading .wyz. Test the stored BC3 pixels for DXT5nm's unused red lane.
 * Stock RGB _local images retain X in red. bcn_decode expands BC5 as LLLA. */
static int model_normal(pixels *p)
{
    size_t count = (size_t)p->w * p->h;
    int ag = 0;
    if (p->format == 11) {
        ag = 1;
        for (size_t i = 0; i < count; ++i) {
            const unsigned char *d = p->data + i * 4;
            if (d[0] != 0 && d[0] != 255) { ag = 0; break; }
        }
    }
    int x = ag ? 3 : 0, y = p->format == 25 ? 3 : 1;
    int detail = 0, first = -1;
    for (size_t i = 0; i < count; ++i) {
        unsigned char *d = p->data + i * 4;
        if (p->vt && !d[3]) { d[0] = d[1] = 128; d[2] = d[3] = 255; continue; }
        int black = !p->vt && !d[x] && !d[y] && !d[2];
        float nx = d[x] * (2.0f / 255.0f) - 1.0f;
        /* DOOM's bitangent follows increasing texture V. Both file formats
         * address the same PNG rows with a positive-up normal map. */
        float ny = 1.0f - d[y] * (2.0f / 255.0f);
        float xy = nx * nx + ny * ny;
        if (xy > 1.0f) {
            float inv = 1.0f / sqrtf(xy);
            nx *= inv; ny *= inv;
        }
        d[0] = normal_byte(nx); d[1] = normal_byte(ny);
        d[2] = normal_byte(xy >= 1.0f ? 0.0f : sqrtf(1.0f - xy));
        d[3] = 255;
        /* Preserve low-amplitude variation, but omit constant neutral
         * normals (including RGB565 quantization) and black placeholders. */
        int xy_bytes = d[0] * 256 + d[1];
        if (first < 0) first = xy_bytes;
        if (xy_bytes != first || (!black && (abs(d[0] - 128) > 4 || abs(d[1] - 128) > 4))) detail = 1;
    }
    return detail;
}

static float decode_srgb(unsigned v)
{
    float c = v / 255.0f;
    return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f);
}

/* A metalness mask cannot be recovered uniquely from F0. Keep the
 * dielectric range through 8% nonmetallic, and let the strongest linear
 * reflectance component approach a conductor at 60%, including tinted metals. */
static void model_tables(unsigned char metal[256], unsigned char rough[256])
{
    for (unsigned i = 0; i < 256; ++i) {
        float f = decode_srgb(i);
        float m = (f - 0.08f) / (0.60f - 0.08f);
        metal[i] = (unsigned char)(pg_clamp_unit(m) * 255.0f + 0.5f);
        rough[i] = (unsigned char)((1.0f - f) * 255.0f + 0.5f);
    }
}

/* Only the single-byte metal mask needs to survive decoding smoothness. */
static int model_metal(pixels *spec, const unsigned char metal[256])
{
    size_t count = (size_t)spec->w * spec->h;
    unsigned char *mask = malloc(count);
    if (!mask) return 0;
    for (size_t i = 0; i < count; ++i) {
        const unsigned char *s = spec->data + 4 * i;
        unsigned v = s[0] > s[1] ? s[0] : s[1];
        mask[i] = metal[v > s[2] ? v : s[2]];
    }
    free(spec->data);
    spec->data = mask;
    return 1;
}

static unsigned char scalar_at(const pixels *p, unsigned x, unsigned y, unsigned w, unsigned h)
{
    size_t sx = ((2ull * x + 1) * p->w) / (2ull * w);
    size_t sy = ((2ull * y + 1) * p->h) / (2ull * h);
    return p->data[sy * p->w + sx];
}

static int model_reflection(model_textures *t, model_material *mat, int flags, const sh_material_maps *maps,
                            const sh_asset_channel_ref *refs, int n, pixels *spec, pixels *gloss)
{
    xctx *c = t->ctx;
    unsigned char metal[256], rough[256];
    if (model_plane(mat, flags, maps, refs, n, SH_VT_PLANE_SPECULAR, spec) < 0)
        return sh_asset_fail(c->why, c->why_cap, "The specular map could not be decoded.");
    int atlas = mat->pages.cells != NULL;
    if (atlas && !spec->data) return 1;
    model_tables(metal, rough);
    if (spec->data) {
        size_t count = (size_t)spec->w * spec->h;
        if (atlas) {
            gloss->data = malloc(count);
            if (!gloss->data) return sh_asset_fail(c->why, c->why_cap, "There was not enough memory for a roughness map.");
            gloss->w = spec->w; gloss->h = spec->h;
        }
        for (size_t i = 0; i < count; ++i) {
            unsigned char *s = spec->data + i * 4;
            if (atlas) gloss->data[i] = rough[s[3]];
            if (maps->packed_spec && spec->vt) s[0] = s[2] = s[1]; /* red carries thickness */
            s[3] = 255;
        }
        if (!t->glb && !model_png(t, mat, "_specular", spec->data, spec->w, spec->h, 4, &mat->specular)) return 0;
        if (!model_metal(spec, metal)) return sh_asset_fail(c->why, c->why_cap, "There was not enough memory for a metalness map.");
        if (!t->glb) {
            if (!model_png(t, mat, "_metallic", spec->data, spec->w, spec->h, 1, &mat->metallic)) return 0;
            free(spec->data); spec->data = NULL;
        }
    }
    if (!atlas) {
        if (model_plane(mat, flags, maps, refs, n, SH_VT_PLANE_SMOOTHNESS, gloss) < 0)
            return sh_asset_fail(c->why, c->why_cap, "The smoothness map could not be decoded.");
        if (gloss->data) {
            for (size_t i = 0; i < (size_t)gloss->w * gloss->h; ++i) {
                unsigned char s = gloss->data[i * 4];
                gloss->data[i] = gloss->vt ? rough[s] : (unsigned char)(255 - s);
            }
        }
    }
    if (!t->glb) return !gloss->data || model_png(t, mat, "_roughness", gloss->data, gloss->w, gloss->h, 1, &mat->roughness);
    if (!spec->data && !gloss->data) return 1;
    /* Match texel centers in normalized UV space when discrete maps differ
     * in resolution. Neither component loses its finer dimension. */
    unsigned w = spec->w > gloss->w ? spec->w : gloss->w;
    unsigned h = spec->h > gloss->h ? spec->h : gloss->h;
    unsigned char *mr = malloc((size_t)w * h * 4);
    if (!mr) return sh_asset_fail(t->ctx->why, t->ctx->why_cap, "There was not enough memory for a reflection map.");
    for (unsigned y = 0; y < h; ++y) {
        for (unsigned x = 0; x < w; ++x) {
            unsigned char *d = mr + ((size_t)y * w + x) * 4;
            d[0] = d[3] = 255;
            d[1] = gloss->data ? scalar_at(gloss, x, y, w, h) : 255;
            d[2] = spec->data ? scalar_at(spec, x, y, w, h) : 0;
        }
    }
    free(spec->data); free(gloss->data);
    spec->data = gloss->data = NULL;
    int ok = model_png(t, mat, "_metallic_roughness", mr, w, h, 4, &mat->mr);
    free(mr);
    return ok;
}

static int model_maps(model_textures *t, model_material *mat, const sh_export_model *m, int flags)
{
    xctx *c = t->ctx;
    sh_asset_channel_ref refs[EXPORT_CHANNELS_MAX];
    sh_material_maps maps;
    int n = sh_asset_material_maps(SH_ASSET_MATERIAL | flags, mat->name, refs, EXPORT_CHANNELS_MAX, &maps);
    sh_pages_atlas *a = &mat->pages;
    if (maps.pages_stem[0] && sh_asset_model_pages_atlas(mat->name, maps.pages_stem, m->uv, m->nv, m->idx, m->ni,
                                                        m->surf, m->ns, a) < 0)
        return sh_asset_fail(c->why, c->why_cap, "The model's virtual texture atlas could not be decoded.");
    for (int plane = SH_VT_PLANE_ALBEDO; plane <= SH_VT_PLANE_NORMAL; ++plane) {
        pixels p = {0};
        int rc = model_plane(mat, flags, &maps, refs, n, plane, &p);
        if (!rc) continue;
        int normal = plane == SH_VT_PLANE_NORMAL;
        int ok = rc > 0 && ((normal && !model_normal(&p)) ||
                 model_png(t, mat, normal ? "_normal" : "", p.data, p.w, p.h, 4,
                           normal ? &mat->normal : &mat->base));
        free(p.data);
        if (rc < 0) return sh_asset_fail(c->why, c->why_cap, "A model texture could not be decoded.");
        if (!ok) return 0;
    }

    pixels spec = {0}, gloss = {0};
    int ok = model_reflection(t, mat, flags, &maps, refs, n, &spec, &gloss);
    free(spec.data); free(gloss.data);
    return ok;
}

static int material_index(const model_textures *t, const char *name)
{
    for (int i = 0; i < t->nmat; ++i)
        if (!strcmp(t->materials[i].name, name)) return i;
    return -1;
}

static int model_materials(model_textures *t, const sh_export_model *m, int flags)
{
    t->materials = calloc(m->ns ? m->ns : 1, sizeof *t->materials);
    if (!t->materials) return sh_asset_fail(t->ctx->why, t->ctx->why_cap, "There was not enough memory for the model's materials.");
    for (uint32_t s = 0; s < m->ns; ++s) {
        const sh_export_surface *sf = &m->surf[s];
        if (m->ni && (!sf->count || sf->first > m->ni || sf->count > m->ni - sf->first)) continue;
        if (!sf->material[0] || material_index(t, sf->material) >= 0) continue;
        model_material *mat = &t->materials[t->nmat++];
        mat->name = sf->material;
        mat->base = mat->normal = mat->mr = mat->specular = mat->roughness = mat->metallic = -1;
    }
    if (m->prim == 4 && m->uv && t->nmat) {
        for (int i = 0; i < t->nmat; ++i) {
            export_progress(t->ctx, SH_EXPORT_MATERIALS, i, t->nmat);
            if (!model_maps(t, &t->materials[i], m, flags)) return 0;
        }
        export_progress(t->ctx, SH_EXPORT_MATERIALS, t->nmat, t->nmat);
    }
    return 1;
}

static void model_textures_free(model_textures *t)
{
    for (int i = 0; i < t->nmat; ++i) sh_asset_model_pages_atlas_free(&t->materials[i].pages);
    free(t->images);
    free(t->materials);
}
