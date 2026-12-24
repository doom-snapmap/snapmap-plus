/* Keep the compiler's exact requests. A pickup and a weapon can have the
 * same basename and completely different providers. */
static int mb_record_generated(sh_mb_file *f, const char *name)
{
    char **more = (char **)realloc(f->generated, (f->generated_count + 1) * sizeof *more);
    if (!more) return 0;
    f->generated = more;
    char *request = mb_strdup(name);
    if (!request) return 0;
    mb_lower(request);
    more[f->generated_count++] = request;
    return 1;
}

int sh_mb_file_provides(const sh_mb_file *f, const char *request)
{
    if (f->request && !_stricmp(f->request, request)) return 1;
    for (size_t j = 0; j < f->generated_count; ++j)
        if (!_stricmp(f->generated[j], request)) return 1;
    return 0;
}

static long mb_owner_request(const sh_mb_bundle *b, const char *request)
{
    long hit = -1;
    for (size_t i = 0; i < b->file_count; ++i) {
        const sh_mb_file *f = &b->files[i];
        if (f->stock || f->absent || f->shadowed || f->cls == SH_MB_CLASS_EDITOR ||
            !sh_mb_file_provides(f, request)) continue;
        if (hit >= 0) return -2;
        hit = (long)i;
    }
    return hit;
}

long sh_mb_script_owner(const sh_mb_bundle *b, const char *name, char kit)
{
    if (!b || !name || !*name) return -1;
    char *n = mb_strdup(name), *path = NULL, *request = NULL;
    if (!n) return -1;
    mb_lower(n);
    for (char *p = n; *p; ++p) if (*p == '\\') *p = '/';
    long hit = -1;
    /* A HUD or crosshair is a virtual root. Its entry script is the
     * physical owner of helpers that name the catalog row in owns(). */
    for (int kind = 0; !kit && kind < HUD_FONT; ++kind) {
        const char *id = hud_id(b->id, n, kind, 1);
        if (!id) continue;
        mpj *catalog = hud_extra(b->extra);
        const char *script = hud_string(hud_row(catalog, kind, id), "script");
        if (script) hit = mb_owner_request(b, script);
        mpj_free(catalog);
        free(n);
        return hit;
    }
    if (kit == 'm' || mb_starts(n, "map-modules/") || mb_starts(n, "maps/modules/mods/")) {
        path = kit == 'm' && !mb_starts(n, "map-modules/") && !mb_starts(n, "maps/modules/mods/")
             ? sh_textf("map-modules/%s", n) : mb_strdup(n);
        if (path) request = sh_ma_module_identity(b->id, path);
    } else if (mb_starts(n, "generated/decls/")) {
        request = mb_strdup(n);
    } else if (mb_starts(n, "entities/") || mb_starts(n, "decls/") || mb_starts(n, "native/")) {
        path = sh_textf("%s%s", n, mb_ends(n, ".decl") ? "" : ".decl");
        if (path) sh_ma_request(b->id, path, &request, NULL);
    } else {
        static const char *const types[] = { "entitydef", "weapon", "snapeditorentitydef" };
        char *engine = mb_starts(n, "mods/") ? mb_strdup(n) : sh_textf("mods/%s/%s", b->id, n);
        for (int i = 0; engine && i < 3; ++i) {
            if ((kit == 'w' && i != 1) || (kit == 'e' && i != 0)) continue;
            char *req = sh_textf("generated/decls/%s/%s.decl", types[i], engine);
            long owner = req ? mb_owner_request(b, req) : -1;
            free(req);
            if (owner == -2 || (owner >= 0 && hit >= 0 && owner != hit)) { hit = -2; break; }
            if (owner >= 0) hit = owner;
        }
        free(engine);
    }
    if (request) hit = mb_owner_request(b, request);
    free(request);
    free(path);
    free(n);
    return hit;
}

int sh_mb_generated_tile(const sh_mb_file *f)
{
    for (size_t i = 0; i < f->generated_count; ++i)
        if (mb_starts(f->generated[i], "generated/decls/snapeditorentitydef/")) return 1;
    return 0;
}
