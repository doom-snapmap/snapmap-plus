#include "sdkparse.h"
static int skip_name(mb_span *r)
{
    uint32_t n;
    const octet *p = take(r, 4);
    if (!p)
        return 0;
    memcpy(&n, p, 4);
    return take(r, n) != NULL;
}
int sh_module_model(const octet *p, size_t size, triangle **out, size_t *count, float *b)
{
    mb_span r = {p, size};
    buffer a = {0};
    if (!p || !take(&r, 12) || (u32(p) != 0x1b4c4d42 && u32(p) != 0x1a4c4d42))
        return 0;
    unsigned surfaces = u32(p + 8);
    for (unsigned i = 0; i < surfaces; i++) {
        unsigned extra = p[0] == 27 ? 16 : 12;
        const octet *h;
        if (!skip_name(&r) || !(h = take(&r, extra)))
            goto fail;
        unsigned patches = u32(h + extra - 4);
        for (unsigned j = 0; j < patches; j++)
            if (!skip_name(&r))
                goto fail;
        if (!(h = take(&r, 52)))
            goto fail;
        unsigned nv = u32(h), ni = u32(h + 4);
        if (nv > 65536 || ni % 3 || u32(h + 8) != 0x1801f)
            goto fail;
        const octet *verts = take(&r, 48ull * nv), *idx = take(&r, 2ull * ni);
        if (!verts || !idx)
            goto fail;
        for (unsigned j = 0; j < ni; j += 3) {
            triangle t;
            float n[3];
            int up = 0;
            for (int k = 0; k < 3; k++) {
                unsigned id = u16(idx + 2 * (j + k));
                if (id >= nv)
                    goto fail;
                const octet *v = verts + 48 * id;
                up += v[22] - 128;
                for (int d = 0; d < 3; d++)
                    if (!isfinite(t.p[k][d] = real32(v + 4 * d)))
                        goto fail;
            }
            if (!tri_normal(&t, n))
                continue;
            if (n[2] * up < 0) {
                float tmp[3];
                memcpy(tmp, t.p[0], 12);
                memcpy(t.p[0], t.p[2], 12);
                memcpy(t.p[2], tmp, 12);
            }
            append(&a, &t, sizeof t);
            if (a.failed)
                goto fail;
        }
        if (!(h = take(&r, 32)) || u32(h + 28) != u32(p))
            goto fail;
    }
    const octet *tail = take(&r, 4);
    if (!tail)
        goto fail;
    for (unsigned j = 0; j < u32(tail); j++)
        if (!skip_name(&r) || !take(&r, 12))
            goto fail;
    if (r.len || !a.len)
        goto fail;
    *out = (triangle *)a.data;
    *count = a.len / sizeof(triangle);
    tri_bounds(*out, *count, b);
    return 1;
fail:
    free(a.data);
    return 0;
}
static void emit_quad(buffer *buf, int axis, float d, float x, float y, float X, float Y, int sign)
{
    if (X <= x || Y <= y)
        return;
    float v[4][3];
    int u = (axis + 1) % 3, w = (axis + 2) % 3;
    for (int k = 0; k < 4; k++) {
        v[k][axis] = d;
        v[k][u] = k == 1 || k == 2 ? X : x;
        v[k][w] = k >= 2 ? Y : y;
    }
    for (int j = 1; j <= 2; j++) {
        triangle t;
        memcpy(t.p[0], v[0], 12);
        memcpy(t.p[1], v[sign > 0 ? j : j + 1], 12);
        memcpy(t.p[2], v[sign > 0 ? j + 1 : j], 12);
        append(buf, &t, sizeof t);
    }
}
static int room_mesh(buffer *mesh, const float *b, const box *doors, int num)
{
    emit_quad(mesh, 2, b[2], b[0], b[1], b[3], b[4], 1);
    emit_quad(mesh, 2, b[5], b[0], b[1], b[3], b[4], -1);
    for (int d = 0; d < 4; d++) {
        int axis = d % 2, hor = 1 - axis, sign = d < 2 ? -1 : 1;
        float pos = b[axis + (d < 2 ? 3 : 0)];
        float cursor = b[hor];
        for (;;) {
            const float *cut = NULL;
            for (int j = 0; j < num; j++)
                if (doors[j].dir == d && doors[j].b[hor] >= cursor && (!cut || doors[j].b[hor] < cut[hor]))
                    cut = doors[j].b;
            float end = cut ? cut[hor] : b[hor + 3];
            if (axis)
                emit_quad(mesh, axis, pos, b[2], cursor, b[5], end, sign);
            else
                emit_quad(mesh, axis, pos, cursor, b[2], end, b[5], sign);
            if (!cut)
                break;
            cursor = cut[hor + 3];
            for (int i = 0; i < 2; i++) {
                float z = i ? cut[5] : b[2], Z = i ? b[5] : cut[2];
                if (axis)
                    emit_quad(mesh, axis, pos, z, end, Z, cursor, sign);
                else
                    emit_quad(mesh, axis, pos, end, z, cursor, Z, sign);
            }
        }
    }
    return !mesh->failed;
}
static int emit_model(buffer *out, const triangle *t, unsigned n, const char *mat, const char *sky)
{
    unsigned magic = 0x1b4c4d42;
    add32(out, magic);
    add32(out, 0);
    add32(out, sky ? 2 : 1);
    for (int part = 0; part < (sky ? 2 : 1); part++) {
        const char *name = part ? sky : mat;
        unsigned len = (unsigned)strlen(name);
        append(out, &len, 4);
        append(out, name, len);
        add32(out, 0);
        add32(out, -1);
        add32(out, 0);
        add32(out, 0);
        unsigned faces = 0;
        for (unsigned j = 0; j < n; j++)
            if (!sky || ((j == 2 || j == 3) == part))
                faces++;
        if (faces > 21845)
            return 0;
        add32(out, faces * 3);
        add32(out, faces * 3);
        add32(out, 0x1801f);
        for (int i = 0; i < 10; i++)
            add32(out, i < 3 || i == 6 || i == 7 ? 0x3f800000 : 0);
        for (unsigned j = 0; j < n; j++)
            if (!sky || ((j == 2 || j == 3) == part)) {
                float normal[3];
                if (!tri_normal(t + j, normal))
                    return 0;
                int axis = fabsf(normal[0]) > .5f ? 0 : fabsf(normal[1]) > .5f ? 1 : 2;
                for (int k = 0; k < 3; k++) {
                    octet *v = space(out, 48);
                    if (!v)
                        return 0;
                    for (int m = 0; m < 3; m++) {
                        wf(v + 4 * m, t[j].p[k][m]);
                        v[20 + m] = (octet)(127.5f * (normal[m] + 1));
                        v[24 + m] = m == (axis + 1) % 3 ? 255 : 128;
                    }
                    wf(v + 12, t[j].p[k][(axis + 1) % 3] / 128);
                    wf(v + 16, t[j].p[k][(axis + 2) % 3] / 128);
                    v[23] = v[27] = 255;
                    memset(v + 28, 255, 4);
                    v[40] = v[41] = 255;
                }
            }
        octet *idx = space(out, faces * 6);
        if (!idx)
            return 0;
        for (unsigned i = 0; i < faces * 3; i++)
            w16(idx + 2 * i, i);
        float b[6];
        tri_bounds(t, n, b);
        octet *tail = space(out, 32);
        if (!tail)
            return 0;
        bounds32(tail, b);
        w32(tail + 28, magic);
    }
    add32(out, 0);
    return !out->failed;
}
int sh_module_binary_path(const char *request)
{
    const char *p = strrchr(request, '/'), *dot = p ? strrchr(p, '.') : NULL;
    if (!dot || strncmp(request, "maps/modules/mods/", 18) || (strcmp(dot, ".sbsp") && strcmp(dot, ".ambientsh")))
        return 0;
    const char *q = p;
    while (q > request && q[-1] != '/')
        q--;
    return p > q && p - q == dot - p - 1 && !memcmp(q, p + 1, p - q) && q > request + 18 &&
           strchr(request + 18, '/') < q;
}
static sh_mb_file *module_find(sh_mb_bundle *b, const char *rel)
{
    for (size_t i = 0; i < b->file_count; i++)
        if (!_stricmp(b->files[i].path, rel))
            return &b->files[i];
    return NULL;
}
static int module_emit(sh_mb_bundle *b, const wchar_t *root, const char *rel, const void *p, size_t len, int replace)
{
    sh_mb_file *f = module_find(b, rel);
    if (!p || !len || (f && !replace))
        return 0;
    wchar_t *dest = mb_compiled_path(root, rel, 1);
    if (!dest)
        return 0;
    int ok = mb_write_wfile(dest, p, len);
    free(dest);
    if (!ok)
        return 0;
    if (!f) {
        f = mb_add_file(b);
        if (!f)
            return 0;
        f->path = mb_strdup(rel);
        if (!f->path || !sh_ma_request(b->id, rel, &f->request, NULL))
            return 0;
    }
    f->size = len;
    return 1;
}
static int module_pointer(sh_mb_bundle *b, const char *rel, const char *source, int required)
{
    char sha[65];
    unsigned long long size;
    if (!source || !sh_mb_check_source(source, NULL) || sh_mb_stock_identify(source, sha, &size) != SH_MB_STOCK_OK ||
        !size) {
        if (required)
            mb_error(b, "Could not resolve %s from the installed files. Check the map and its collision geometry.",
                     source);
        return !required;
    }
    if (module_find(b, rel))
        return 0;
    sh_mb_file *f = mb_add_file(b);
    if (!f)
        return 0;
    f->path = mb_strdup(rel);
    f->stock_source = mb_strdup(source);
    f->size = size;
    strcpy_s(f->blob, 65, sha);
    f->closure = f->absent = f->stock = 1;
    return f->path && f->stock_source && sh_ma_request(b->id, rel, &f->request, NULL);
}
static const sdk_atom *field(const sdk_group *g, const char *name)
{
    for (size_t i = 0; g && i < g->count; i++)
        for (size_t j = 0; j + 1 < g->items[i].count; j += 2)
            if (sdk_is(&g->items[i].atoms[j], name))
                return &g->items[i].atoms[j + 1];
    return NULL;
}
static int vector(const sdk_atom *v, float *p)
{
    double tmp[4];
    if (!v || sdk_numbers(v, tmp, 4) != 3)
        return 0;
    for (int i = 0; i < 3; i++)
        if (!isfinite(p[i] = (float)tmp[i]))
            return 0;
    return 1;
}
static int option(const sdk_group *g, const char *key, char *out, size_t cap, const char *def)
{
    const sdk_atom *v = field(g, key);
    if (!v) {
        if (!def || strlen(def) >= cap)
            return 0;
        strcpy_s(out, cap, def);
        return 1;
    }
    if (!v->n || v->n >= cap || v->kind == SDK_A_GROUP)
        return 0;
    sdk_text(v, out, cap);
    return !strpbrk(out, "\"\\\r\n") && !strstr(out, "..");
}
static int module_portals(const sdk_group *g, const float *b, box **out, int *num)
{
    char mode[32];
    if (!option(g, "portals", mode, sizeof mode, "none"))
        return 0;
    int four = !strcmp(mode, "four_way");
    if (!four && strcmp(mode, "explicit") && strcmp(mode, "none"))
        return 0;
    *out = calloc(4 + g->count, sizeof(box));
    if (!*out)
        return 0;
    for (size_t i = 0; i < (four ? 4 : g->count); i++) {
        int d = (int)i;
        float at[3] = {(b[0] + b[3]) / 2, (b[1] + b[4]) / 2, b[2]};
        if (!four) {
            sdk_item *it = g->items + i;
            if (!sdk_is(it->atoms, "portal"))
                continue;
            if (strcmp(mode, "explicit") || it->count != 2 || it->atoms[1].kind != SDK_A_GROUP)
                return 0;
            sdk_group *sub = it->atoms[1].group;
            char dir[16];
            if (!vector(field(sub, "at"), at) || !option(sub, "facing", dir, sizeof dir, NULL))
                return 0;
            const char *dirs[] = {"east", "north", "west", "south"};
            for (d = 0; d < 4 && strcmp(dir, dirs[d]); d++) {
            }
            if (d == 4)
                return 0;
        }
        int a = d % 2, h = 1 - a;
        float pos = b[a + (d < 2 ? 3 : 0)];
        if (!four && at[a] != pos)
            return 0;
        box *q = *out + *num;
        q->dir = d;
        q->b[a] = q->b[a + 3] = pos;
        q->b[h] = at[h] - 256;
        q->b[h + 3] = at[h] + 256;
        q->b[2] = at[2];
        q->b[5] = at[2] + 256;
        if (q->b[h] < b[h] || q->b[h + 3] > b[h + 3] || at[2] < b[2] || q->b[5] > b[5])
            return 0;
        for (int j = 0; j < *num; j++)
            if ((*out)[j].dir == d && (*out)[j].b[h] < q->b[h + 3] && (*out)[j].b[h + 3] > q->b[h])
                return 0;
        ++*num;
    }
    return *num || !strcmp(mode, "none");
}
static void module_bounds(sdk_buf *o, const float *b)
{
    sdk_printf(o, "bounds = { ");
    for (int i = 0; i < 2; i++)
        sdk_printf(o, "b[%d] = { x = %.9g; y = %.9g; z = %.9g; } ", i, b[3 * i], b[3 * i + 1], b[3 * i + 2]);
    sdk_printf(o, "} ");
}
static int raw_bounds(sh_dt_node *row, float *v)
{
    for (int i = 0; i < 6; i++) {
        char path[32];
        snprintf(path, sizeof path, "bounds/b[%d]/%c", i / 3, "xyz"[i % 3]);
        sh_dt_node *a = sh_dt_at(row, path);
        v[i] = a && a->val ? strtof(a->val, NULL) : 0;
        if (!isfinite(v[i]))
            return 0;
    }
    return sh_dt_child(row, "bounds") != NULL;
}
static int raw_portals(const char *text, size_t len, box **out, int *count, float *b)
{
    sh_dt *tree = sh_dt_parse(text, len, NULL, 0);
    if (!tree)
        return 0;
    sh_dt_node *row = sh_dt_at(sh_dt_root(tree), "edit/module"), *num = row ? sh_dt_at(row, "portals/num") : NULL;
    int n = num && num->val ? atoi(num->val) : 0;
    int ok = row && n >= 0 && n < 65536 && (*out = calloc(n + 1, sizeof(box))) != NULL;
    float bb[6];
    if (ok && raw_bounds(row, bb) && clean_bounds(bb))
        memcpy(b, bb, 24);
    for (int i = 0; i < n && ok; i++) {
        char key[48];
        snprintf(key, sizeof key, "portals/item[%d]", i);
        sh_dt_node *port = sh_dt_at(row, key);
        box *q = *out + i;
        if (!port || !raw_bounds(port, q->b)) {
            ok = 0;
            break;
        }
        int a = q->b[0] == q->b[3] ? 0 : 1;
        q->dir = a + (q->b[a] == b[a] ? 2 : 0);
    }
    *count = n;
    sh_dt_free(tree);
    return ok;
}
static int module_card(sh_mb_bundle *b, const wchar_t *root, const sdk_group *g, const char *key, const float *bb,
                       size_t render, size_t collision)
{
    char title[256], desc[512], icon[512], theme[80], group[128], path[1024], token[65];
    const char *leaf = strrchr(key, '/');
    leaf = leaf ? leaf + 1 : key;
    if (!option(g, field(g, "title") ? "title" : "name", title, sizeof title, leaf) ||
        !option(g, "description", desc, sizeof desc, title) ||
        !option(g, "icon", icon, sizeof icon, "textures/guis/snapmaps/module_icons/hell/ind_totally_blank_room_4x") ||
        !option(g, "theme", theme, sizeof theme, "industrial") ||
        !option(g, field(g, "category") ? "category" : "tab", group, sizeof group, "*Custom"))
        return 0;
    sh_mb_sha256_hex(key, strlen(key), token);
    token[16] = 0;
    sdk_buf s = {0};
    int ok = 0;
    sdk_printf(&s,
               "{ edit = { moduleType = \"MODULE_TYPE_C\"; previewImage = \"%s\"; displayName = \"#str_%s_room_%s\"; "
               "displayDescriptionTag = \"#str_%s_about_%s\"; theme = \"#str_snap_module_theme_%s\"; function = "
               "\"#str_snap_module_category_function_arena\"; motif = \"#str_snap_module_category_motif_none\"; "
               "sizeCategory = \"#str_snap_module_category_size_large\"; deliverableCategory = \"%s\"; ",
               icon, b->id, token, b->id, token, theme, group);
    sdk_printf(&s,
               "floors = { num = 1; item[0] = { floorModel = \"maps/modules/mods/%s/%s/%s_walls_floor.bmodel\"; "
               "floorHeight = %.9g; } } walls = { num = 4; ",
               b->id, key, leaf, bb[2]);
    for (int d = 0; d < 4; d++) {
        int axis = d % 2;
        sdk_printf(&s, "item[%d] = { edge = { ", d);
        for (int k = 0; k < 2; k++) {
            float v[2];
            v[axis] = bb[axis + (d < 2 ? 3 : 0)];
            v[1 - axis] = bb[1 - axis + (k ^ (d == 1 || d == 2) ? 3 : 0)];
            sdk_printf(&s, "vert%d = { x = %.9g; y = %.9g; z = %.9g; w = %.9g; } ", k, v[0], v[1], bb[2],
                       bb[5] - bb[2]);
        }
        sdk_printf(&s, "} normal = { %c = %d; } } ", "xy"[axis], d < 2 ? -1 : 1);
    }
    sdk_printf(&s,
               "} memoryLimitsInfo = { renderMemoryKB = %zu; collisionMemoryKB = %zu; generalMemoryKB = 1; } "
               "portalInfoDefault = { frameDecl = \"doors/industrial_frame\"; minimalFrameDecl = "
               "\"doors/industrial_frame_nodoor\"; allowedCaps = \"industrial\"; } } }\n",
               (render + 1023) / 1024, (collision + 1023) / 1024);
    snprintf(path, sizeof path, "decls/snapmoduleinfo/%s.decl", key);
    ok = !s.oom && module_emit(b, root, path, s.p, s.n, 0);
    free(s.p);
    return ok;
}
static int module_decl(sh_mb_bundle *b, const wchar_t *root, const sdk_group *g, const char *key, const float *bb,
                       const box *doors, int count)
{
    sdk_buf s = {0}, entities = {0};
    int ok = 0, num = 0;
    char env[512], rel[1024];
    if (!option(g, "environment", env, sizeof env, "NULL"))
        return 0;
    sdk_printf(&s, "{ edit = { module = { name = \"modules/mods/%s/%s.map\"; ", b->id, key);
    module_bounds(&s, bb);
    sdk_printf(&s, "environment = \"%s\"; portals = { num = %d; ", env, count);
    for (int i = 0; i < count; i++) {
        sdk_printf(&s, "item[%d] = { ", i);
        module_bounds(&s, doors[i].b);
        sdk_printf(&s, "dir = \"PORTAL_DIR_POS_X\"; } ");
    }
    for (size_t j = 0; j < g->count; j++) {
        const sdk_item *it = g->items + j;
        int flight = sdk_is(it->atoms, "flight"), anchor = sdk_is(it->atoms, "anchor");
        if (!flight && !anchor && !sdk_is(it->atoms, "entity"))
            continue;
        if (it->count != 2 || !it->atoms[1].group)
            goto done;
        const sdk_group *e = it->atoms[1].group;
        char id[120], parent[256], model[768], clip[768], sound[256];
        float at[3];
        if (!option(e, "id", id, sizeof id, NULL) ||
            strspn(id, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != strlen(id) ||
            !vector(field(e, "at"), at) ||
            !option(e, "parent", parent, sizeof parent,
                    flight   ? "volume/flight"
                    : anchor ? "info/null"
                             : NULL) ||
            !option(e, "model", model, sizeof model, "") || !option(e, "clip", clip, sizeof clip, "") ||
            !option(e, "soundShader", sound, sizeof sound, ""))
            goto done;
        if (flight) {
            float size[3], local[6];
            if (!vector(field(e, "size"), size))
                goto done;
            for (int i = 0; i < 3; i++) {
                local[i] = -size[i] / 2;
                local[3 + i] = size[i] / 2;
            }
            buffer volume = {0};
            snprintf(rel, sizeof rel, "map-modules/%s/volume_flight_%s.bcm", key, id);
            int built = clean_bounds(local) && bcm_build(&volume, NULL, 0, local, 1) &&
                        module_emit(b, root, rel, volume.data, volume.len, 0);
            free(volume.data);
            if (!built)
                goto done;
            snprintf(model, sizeof model, "maps/modules/mods/%s/%s/volume_flight_%s", b->id, key, id);
            strcpy_s(clip, sizeof clip, model);
        }
        sdk_printf(&entities,
                   "item[%d] = { name = \"%s\"; uniqueId = %d; layerMask = 1; text = \"{ inherit = \\\"%s\\\"; edit = "
                   "{ spawnPosition = { x = %.9g; y = %.9g; z = %.9g; } ",
                   num, id, num + 1, parent, at[0], at[1], at[2]);
        if (*model)
            sdk_printf(&entities, "renderModelInfo = { model = \\\"%s\\\"; } ", model);
        if (*clip)
            sdk_printf(&entities, "clipModelInfo = { type = \\\"CLIPMODEL_CUSTOM\\\"; clipModelName = \\\"%s\\\"; } ",
                       clip);
        if (*sound)
            sdk_printf(&entities, "soundShader = \\\"%s\\\"; ", sound);
        sdk_printf(&entities, "} }\"; } ");
        num++;
    }
    sdk_printf(&s, "} entities = { num = %d; %s} } } }\n", num, entities.p ? entities.p : "");
    snprintf(rel, sizeof rel, "map-modules/%s.decl", key);
    ok = !s.oom && !entities.oom && module_emit(b, root, rel, s.p, s.n, 1);
done:
    free(s.p);
    free(entities.p);
    return ok;
}
static int module_stock(sh_mb_bundle *b, const char *key, const char *leaf, const char *map, const char *model)
{
    char rel[1024], src[1024];
    if ((strncmp(map, "maps/game/mp/", 13) && strncmp(map, "maps/game/sp/", 13)) || !sh_mb_check_request(map, NULL) ||
        strchr(map, '.'))
        return 0;
    const char *q = strrchr(map, '/') + 1;
    snprintf(src, sizeof src, "%s/_combo/_world.bmodel", map);
    if (!module_pointer(b, model, src, 1))
        return 0;
    snprintf(rel, sizeof rel, "map-modules/%s/_combo/world.bcm", key);
    snprintf(src, sizeof src, "%s/_combo/world.bcm", map);
    if (!module_pointer(b, rel, src, 1))
        return 0;
    snprintf(rel, sizeof rel, "map-modules/%s/%s_floor_collision.bcm", key, leaf);
    snprintf(src, sizeof src, "%s/_combo/_world.bmodel.smp-floor-v1.bcm", map);
    if (!module_find(b, rel) && !module_pointer(b, rel, src, 1))
        return 0;
    snprintf(rel, sizeof rel, "map-modules/%s/_combo/_world.tome", key);
    snprintf(src, sizeof src, "%s/_combo/_world.tome", map);
    if (!module_pointer(b, rel, src, 0))
        return 0;
    const char *suffix[] = {"sbsp", "ambientsh", "baas_monster48", "baas_monster96", "baas_monster128"};
    for (int i = 0; i < 5; i++) {
        snprintf(rel, sizeof rel, "map-modules/%s/%s.%s", key, leaf, suffix[i]);
        snprintf(src, sizeof src, "%s%s/%s.%s", i >= 2 ? "generated/" : "", map, q, suffix[i]);
        if (!module_pointer(b, rel, src, 0))
            return 0;
    }
    for (int i = 0; i < 3; i++) {
        if (i == 2)
            snprintf(src, sizeof src, "virtualtextures/%s.pages", map);
        else
            snprintf(src, sizeof src, "%s/%s.decl", map, i ? "megatrans" : "mega");
        snprintf(rel, sizeof rel, "native/%s", src);
        if (!module_find(b, rel) && !module_pointer(b, rel, src, i != 1))
            return 0;
    }
    return 1;
}
/* Tiled, coplanar floors give us disjoint rectangular sound cells. Keep
 * the missing quadrants of an L-shaped floor outside the sound world.
 * A single enclosure covers mixed levels, slopes and arbitrary meshes. */
static int module_acoustics(buffer *out, const triangle *t, size_t count, const box *shell)
{
    box *cells = calloc(count / 2 + 1, sizeof *cells);
    if (!cells)
        return 0;
    int n = 0;
    for (size_t i = 0; i < count; i++) {
        float normal[3], b[6];
        if (!tri_normal(t + i, normal) || normal[2] < .7f)
            continue;
        tri_bounds(t + i, 1, b);
        if (i + 1 == count || !walk_pair(t + i, b) || b[2] != shell->b[2] || n >= 4095)
            goto simple;
        for (int j = 0; j < n; j++) {
            float *a = cells[j].b;
            if (a[3] > b[0] && a[0] < b[3] && a[4] > b[1] && a[1] < b[4])
                goto simple;
        }
        b[5] = shell->b[5];
        memcpy(cells[n++].b, b, sizeof b);
        i++;
    }
    if (n > 1) {
        int ok = sh_module_sound(out, cells, n);
        free(cells);
        return ok;
    }
simple:
    free(cells);
    return sh_module_sound(out, shell, 1);
}
static int compile_room(sh_mb_bundle *b, const wchar_t *root, const char *key, const char *text, size_t len)
{
    char kind[32], why[320] = {0}, model[1024], source[32], map[512], path[1024], finish[512], sky[512];
    sdk_doc doc = {0};
    buffer mesh = {0}, bin = {0}, outline = {0};
    float bb[6] = {0};
    box *doors = NULL;
    int sdk = sdk_first_type(text, len, kind, sizeof kind) && !strcmp(kind, "module"), num = 0, ok = 0, stock = 0;
    const char *leaf = strrchr(key, '/');
    leaf = leaf ? leaf + 1 : key;
    snprintf(model, sizeof model, "map-modules/palettes/mega_blessed/%s.bmodel", key);
    if (sdk) {
        if (sdk_parse(key, text, len, &doc, why, sizeof why) != 1 ||
            !option(doc.root, "source", source, sizeof source, "room"))
            goto done;
        stock = !strcmp(source, "stock");
        if (stock) {
            if (!option(doc.root, "map", map, sizeof map, NULL) || !module_stock(b, key, leaf, map, model)) {
                mb_error(b, "Check the installed map and its required files for %s.", key);
                goto done;
            }
        } else if (!strcmp(source, "room")) {
            float size[3] = {2048, 2048, 512};
            if (field(doc.root, "size") && !vector(field(doc.root, "size"), size))
                goto done;
            bb[0] = -size[0] / 2;
            bb[1] = -size[1] / 2;
            bb[3] = -bb[0];
            bb[4] = -bb[1];
            bb[5] = size[2];
            if (!clean_bounds(bb) || !module_portals(doc.root, bb, &doors, &num) || !room_mesh(&mesh, bb, doors, num) ||
                !option(doc.root, "finish", finish, sizeof finish, "_default") ||
                !option(doc.root, "sky", sky, sizeof sky, ""))
                goto done;
            char *mat = sh_ma_engine_name(b->id, finish, strlen(finish)),
                 *roof = *sky ? sh_ma_engine_name(b->id, sky, strlen(sky)) : NULL;
            int made =
                emit_model(&bin, (triangle *)mesh.data, (unsigned)mesh.len / sizeof(triangle), mat ? mat : finish,
                           roof   ? roof
                           : *sky ? sky
                                  : NULL);
            free(mat);
            free(roof);
            if (!made || !module_emit(b, root, model, bin.data, bin.len, 0))
                goto done;
            free(bin.data);
            memset(&bin, 0, sizeof bin);
        } else if (!strcmp(source, "scene")) {
            if (!module_find(b, model)) {
                char scene[512];
                if (!option(doc.root, field(doc.root, "scene") ? "scene" : "model", scene, sizeof scene, NULL))
                    goto done;
                snprintf(path, sizeof path, "%s%s%s", !strncmp(scene, "meshes/", 7) ? "" : "meshes/", scene,
                         mb_ends(scene, ".bmodel") ? "" : ".bmodel");
                sh_mb_file *f = module_find(b, path);
                if (!f)
                    goto done;
                wchar_t *full = mb_file_wpath(root, f->path);
                size_t n = 0;
                octet *data = full ? mb_read_wfile(full, 512u << 20, &n) : NULL;
                free(full);
                int made = data && module_emit(b, root, model, data, n, 0);
                free(data);
                if (!made)
                    goto done;
            }
        } else
            goto done;
    }
    sh_mb_file *render = module_find(b, model);
    if (!render) {
        ok = !sdk;
        goto done;
    }
    size_t render_size = (size_t)render->size;
    if (!mesh.len) {
        size_t n = 0, nt = 0;
        octet *data = NULL;
        triangle *t = NULL;
        if (stock) {
            if (sh_mb_stock_read(render->stock_source, render->blob, &data, &n, model, NULL) != SH_MB_STOCK_OK)
                goto done;
        } else {
            wchar_t *full = sh_mb_payload_wpath(root, model);
            data = full ? mb_read_wfile(full, 512u << 20, &n) : NULL;
            free(full);
        }
        int read = sh_module_model(data, n, &t, &nt, bb);
        if (stock)
            HeapFree(GetProcessHeap(), 0, data);
        else
            free(data);
        if (!read) {
            ok = !sdk;
            goto done;
        }
        mesh.data = (octet *)t;
        mesh.len = nt * sizeof *t;
        if (sdk ? !module_portals(doc.root, bb, &doors, &num) : !raw_portals(text, len, &doors, &num, bb))
            goto done;
    }
    triangle *t = (triangle *)mesh.data;
    size_t nt = mesh.len / sizeof *t, collision = 0;
    for (int i = 0; i < 7; i++) {
        int width = i == 3 ? 48 : i == 4 ? 96 : 128;
        if (!i)
            snprintf(path, sizeof path, "map-modules/%s/_combo/world.bcm", key);
        else if (i == 1)
            snprintf(path, sizeof path, "map-modules/%s/%s_floor_collision.bcm", key, leaf);
        else if (i == 2 || i == 6)
            snprintf(path, sizeof path, "map-modules/%s/%s.%s", key, leaf, i == 2 ? "sbsp" : "ambientsh");
        else
            snprintf(path, sizeof path, "map-modules/%s/%s.baas_monster%d", key, leaf, width);
        sh_mb_file *have = module_find(b, path);
        if (have) {
            if (i <= 1)
                collision += (size_t)have->size;
            continue;
        }
        if (i == 6) {
            const sdk_atom *a = field(doc.root, "ambient");
            if (!a)
                a = field(doc.root, "ambientsh");
            if (!a || sdk_is(a, "false") || sdk_is(a, "none") || sdk_is(a, "0"))
                continue;
        }
        box shell = {0};
        memcpy(shell.b, bb, 24);
        float at[3] = {(bb[0] + bb[3]) / 2, (bb[1] + bb[4]) / 2, bb[2] + 64};
        int made = i < 2    ? sh_module_collision(&bin, t, nt, i)
                   : i == 2 ? module_acoustics(&bin, t, nt, &shell)
                   : i == 6 ? sh_module_ambient(&bin, at)
                            : sh_module_aas(&bin, t, nt, doors, num, width);
        if (!made || !module_emit(b, root, path, bin.data, bin.len, 0)) {
            mb_error(b, "Check the geometry and openings for %s.", path);
            goto done;
        }
        if (i < 2)
            collision += bin.len;
        free(bin.data);
        memset(&bin, 0, sizeof bin);
    }
    snprintf(path, sizeof path, "decls/snapmoduleinfo/%s.decl", key);
    if (sdk || !module_find(b, path)) {
        buffer walls_all = {0};
        emit_quad(&outline, 2, bb[2], bb[0], bb[1], bb[3], bb[4], 1);
        if (outline.failed || !emit_model(&bin, (triangle *)outline.data, 2, "_white", NULL))
            goto done;
        snprintf(path, sizeof path, "map-modules/%s/%s_walls_floor.bmodel", key, leaf);
        if (!module_emit(b, root, path, bin.data, bin.len, 0))
            goto done;
        for (int d = 0; d < 4; d++) {
            int axis = d % 2, sign = d < 2 ? -1 : 1;
            float pos = bb[axis + (d < 2 ? 3 : 0)];
            outline.len = 0;
            if (axis)
                emit_quad(&outline, axis, pos, bb[2], bb[0], bb[5], bb[3], sign);
            else
                emit_quad(&outline, axis, pos, bb[1], bb[2], bb[4], bb[5], sign);
            free(bin.data);
            memset(&bin, 0, sizeof bin);
            if (outline.failed || !emit_model(&bin, (triangle *)outline.data, 2, "_white", NULL)) {
                free(walls_all.data);
                goto done;
            }
            snprintf(path, sizeof path, "map-modules/%s/%s_wall_%d.bmodel", key, leaf, d);
            if (!module_emit(b, root, path, bin.data, bin.len, 0)) {
                free(walls_all.data);
                goto done;
            }
            append(&walls_all, outline.data, outline.len);
        }
        free(bin.data);
        memset(&bin, 0, sizeof bin);
        if (walls_all.failed || !emit_model(&bin, (triangle *)walls_all.data, 8, "_white", NULL)) {
            free(walls_all.data);
            goto done;
        }
        free(walls_all.data);
        snprintf(path, sizeof path, "map-modules/%s/%s_single_surface_walls.bmodel", key, leaf);
        if (!module_emit(b, root, path, bin.data, bin.len, 0) ||
            !module_card(b, root, doc.root, key, bb, render_size, collision))
            goto done;
    }
    ok = !sdk || module_decl(b, root, doc.root, key, bb, doors, num);
done:
    if (!ok && !b->errors)
        mb_error(b, "Check map-modules/%s.decl. %s", key,
                 *why ? why : "Use one valid module source and non-overlapping portals on the boundary.");
    sdk_doc_free(&doc);
    free(mesh.data);
    free(outline.data);
    free(bin.data);
    free(doors);
    return ok;
}
void sh_module_compile(sh_mb_bundle *b, const wchar_t *root)
{
    size_t count = b->file_count;
    for (size_t i = 0; i < count && !b->errors; i++) {
        const sh_mb_file *f = b->files + i;
        if (strncmp(f->path, "map-modules/", 12) || !mb_ends(f->path, ".decl"))
            continue;
        char *req = sh_ma_module_identity(b->id, f->path);
        if (!req)
            continue;
        char *key = mb_strndup(f->path + 12, strlen(f->path) - 17);
        free(req);
        wchar_t *full = mb_file_wpath(root, f->path);
        size_t n = 0;
        char *text = full ? (char *)mb_read_wfile(full, 64u << 20, &n) : NULL;
        if (!text || !key || strlen(key) > 380)
            mb_error(b, "Check the module file %s.", f->path);
        else
            compile_room(b, root, key, text, n);
        free(text);
        free(full);
        free(key);
    }
}

/* Fold card strings into the same author document on build and cache reload,
 * before key salting. The original mod.json remains author-owned. */
static mpj *module_object(mpj *obj, const char *key)
{
    if (!obj || obj->type != MPJ_OBJ)
        return NULL;
    if (!mpj_get(obj, key) && !mpj_set(obj, key, mpj_new(MPJ_OBJ)))
        return NULL;
    mpj *v = mpj_get(obj, key);
    return v && v->type == MPJ_OBJ ? v : NULL;
}
int sh_module_metadata(mpj *doc, const char *key, const char *body, size_t len)
{
    char token[65], kind[32], title[256], desc[512], group[128], name[512], why[256];
    sdk_doc parsed = {0};
    int sdk = sdk_first_type(body, len, kind, sizeof kind) && !strcmp(kind, "module");
    const char *leaf = strrchr(key, '/');
    leaf = leaf ? leaf + 1 : key;
    if (sdk && sdk_parse(key, body, len, &parsed, why, sizeof why) != 1)
        return 0;
    sdk_group *g = parsed.root;
    int ok = option(g, field(g, "title") ? "title" : "name", title, sizeof title, leaf) &&
             option(g, "description", desc, sizeof desc, title) &&
             option(g, field(g, "category") ? "category" : "tab", group, sizeof group, "");
    sdk_doc_free(&parsed);
    if (!ok)
        return 0;
    sh_mb_sha256_hex(key, strlen(key), token);
    token[16] = 0;
    mpj *strings = module_object(doc, "strings");
    if (!strings)
        return 0;
    snprintf(name, sizeof name, "room_%s", token);
    if (mpj_get(strings, name) || !mpj_set(strings, name, mpj_new_str(title)))
        return 0;
    snprintf(name, sizeof name, "about_%s", token);
    if (mpj_get(strings, name) || !mpj_set(strings, name, mpj_new_str(desc)))
        return 0;
    if (!sdk)
        return 1;
    snprintf(name, sizeof name, "map-modules/%s", key);
    mpj *row = module_object(module_object(module_object(doc, "editor"), "modules"), name);
    if (!row)
        return 0;
    if (!mpj_get(row, "title") && !mpj_set(row, "title", mpj_new_str(title)))
        return 0;
    if (*group && mpj_get(row, "tab") && !mpj_str_is(mpj_get(row, "tab"), group))
        return 0;
    return !*group || mpj_set(row, "tab", mpj_new_str(group));
}

int sh_module_restore(sh_mb_bundle *b, const mpj *aliases)
{
    for (int i = 0; aliases && i < aliases->n; i++) {
        const mpj *item = aliases->items[i], *path = mpj_get(item, "path"), *at = mpj_get(item, "at"),
                  *sha = mpj_get(item, "sha256");
        if (!path || !at || !sha || !module_pointer(b, at->text, path->text, 1))
            return 0;
        sh_mb_file *f = module_find(b, at->text);
        if (!f || strcmp(f->blob, sha->text))
            return 0;
    }
    return 1;
}
