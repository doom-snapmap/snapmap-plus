/* Static world geometry carries baked linear RGB irradiance in vertex.color when GPU ambient probes are off. */
static char *wl_decl(const char *text, size_t len, size_t *out_len)
{
    static const char anchor[] = "COMMON_VERTEX_OUTPUT;";
    static const char patch[] =
        "COMMON_VERTEX_OUTPUT;\n"
        "\t\tif ( !( $gpuAmbientParms.x > 0.0 && $gpuAmbientParms.y > 0.0 ) && $hardwareSkinning.x == 0.0 ) {\n"
        "\t\t\tresult.texcoord8 = float4( vertex.color.xyz * vertex.color.xyz * ( vertex.color.w * vertex.color.w * 4.0 ), 0.0 );\n"
        "\t\t}";
    char *inherited = NULL, *out;
    if (!mp_find(text, len, "hlsl_vp {") && mp_find(text, len, "inherit outside")) {
        unsigned char *parent = NULL;
        size_t pn = 0;
        if (mp_read("generated/decls/renderprog/outside.decl", &parent, &pn) != SH_MB_STOCK_OK) return NULL;
        const char *vp = mp_find((const char *)parent, pn, "hlsl_vp {");
        const char *open = vp ? (const char *)memchr(vp, '{', pn - (size_t)(vp - (const char *)parent)) : NULL;
        size_t close = open ? mp_close_brace((const char *)parent, pn, (size_t)(open - (const char *)parent)) : pn;
        size_t closing = len;
        while (closing && isspace((unsigned char)text[closing - 1])) --closing;
        mp_buf b = { 0 };
        if (vp && close < pn && closing && text[closing - 1] == '}') {
            mp_put(&b, text, closing - 1);
            mp_puts(&b, "\t");
            mp_put(&b, vp, close + 1 - (size_t)(vp - (const char *)parent));
            mp_puts(&b, "\n");
            mp_put(&b, text + closing - 1, len - closing + 1);
        }
        HeapFree(GetProcessHeap(), 0, parent);
        inherited = mp_take(&b, &len);
        if (!inherited) return NULL;
        text = inherited;
    }
    out = mp_replace_once(text, len, anchor, patch, out_len);
    free(inherited);
    return out;
}

static char *wl_glsl(const char *text, size_t len, unsigned tex_end, unsigned shift, size_t *out_len)
{
    (void)tex_end;
    (void)shift;
    return mp_replace_once(text, len,
        "vofi_TexCoord8 = vec4( 0.0 );",
        "vofi_TexCoord8 = ( freqHigh_vertexUniforms.hardwareskinning.x == 0.0 ) ? "
        "vec4( in_Color.xyz * in_Color.xyz * ( in_Color.w * in_Color.w * 4.0 ), 0.0 ) : vec4( 0.0 );",
        out_len);
}

static int wl_ensure_entry_input(mp_ctx *c, uint32_t var_id)
{
    for (size_t i = 0; i < c->S.n; ++i) {
        mp_ins *in = &c->S.ins[i];
        if (MP_OP(in) != OpEntryPoint || in->w[1] != 0) continue;
        uint32_t count = MP_N(in);
        uint32_t start = 3 + (uint32_t)(strlen((const char *)(in->w + 3)) / 4 + 1);
        for (uint32_t k = start; k < count; ++k)
            if (in->w[k] == var_id) return 1;
        uint32_t *w = mp_own(&c->S, count + 1);
        if (!w) return 0;
        memcpy(w, in->w, count * sizeof *w);
        w[0] = ((count + 1) << 16) | OpEntryPoint;
        w[count] = var_id;
        in->w = w;
        return 1;
    }
    return 0;
}

static uint32_t *wl_splice(const uint32_t *stock, size_t words, unsigned tex_end, unsigned shift,
                           size_t *out_words, const char **why)
{
    enum { WL_FMUL = 133, WL_VEC_TIMES_SCALAR = 142, WL_SELECT = 169, WL_FORD_EQUAL = 180 };
    mp_ctx c = { 0 };
    mp_list code = { 0 }, empty = { 0 };
    size_t first = 0, last = 0, store_at = 0;
    uint32_t *out = NULL;
    (void)tex_end;
    (void)shift;
    if (!mp_parse(&c.S, stock, words) || !mp_main(&c, &first, &last))
        MP_FAIL(&c, "its world vertex module has no main");
    uint32_t color = mp_named(&c.S, "in_Color", 0);
    uint32_t tc8 = mp_named(&c.S, "vofi_TexCoord8", 0);
    uint32_t tc9 = mp_named(&c.S, "vofi_TexCoord9", 0);
    uint32_t fh = mp_named(&c.S, "freqHigh_vertexUniforms", 0);
    if (!color || !tc8 || !tc9 || !fh)
        MP_FAIL(&c, "its world vertex inputs or irradiance outputs changed");
    const mp_ins *cv = mp_def(&c.S, color), *cp = cv ? mp_def(&c.S, cv->w[1]) : NULL;
    const mp_ins *v4 = cp && MP_OP(cp) == OpTypePointer ? mp_def(&c.S, cp->w[3]) : NULL;
    const mp_ins *sc = v4 && MP_OP(v4) == OpTypeVector && v4->w[3] == 4 ? mp_def(&c.S, v4->w[2]) : NULL;
    const mp_ins *fv = mp_def(&c.S, fh), *fp = fv ? mp_def(&c.S, fv->w[1]) : NULL;
    if (!cv || MP_OP(cv) != OpVariable || cv->w[3] != 1 || !sc || MP_OP(sc) != OpTypeFloat || sc->w[2] != 32 ||
        !fv || MP_OP(fv) != OpVariable || !fp || MP_OP(fp) != OpTypePointer)
        MP_FAIL(&c, "its world vertex colour or uniform block changed");
    uint32_t vec4 = cp->w[3], scalar = v4->w[2];
    int hw_mem = mp_member(&c.S, fp->w[3], "hardwareskinning");
    if (hw_mem < 0) MP_FAIL(&c, "its world vertex uniform block lacks hardwareskinning");
    for (size_t i = first + 1; i + 1 < last; ++i) {
        const mp_ins *in = &c.S.ins[i], *prev = &c.S.ins[i - 1], *next = &c.S.ins[i + 1];
        if (MP_OP(in) == OpStore && in->w[1] == tc8 && MP_OP(prev) == OpLabel &&
            MP_OP(next) == OpStore && next->w[1] == tc9 && next->w[2] == in->w[2]) {
            if (store_at) MP_FAIL(&c, "its world vertex has two fallback irradiance stores");
            store_at = i;
        }
    }
    if (!store_at) MP_FAIL(&c, "its world vertex lacks the fallback irradiance store");
    if (!wl_ensure_entry_input(&c, color)) MP_FAIL(&c, "out of memory");
    uint32_t bool_ops[1] = { 0 }, t_bool = mp_find_or_add(&c, OpTypeBool, bool_ops, 1, 1);
    uint32_t vec3_ops[3] = { 0, scalar, 3 }, vec3 = mp_find_or_add(&c, OpTypeVector, vec3_ops, 3, 1);
    uint32_t z_ops[3] = { scalar, 0, 0u }, fzero = mp_find_or_add(&c, OpConstant, z_ops, 3, 2);
    uint32_t f_ops[3] = { scalar, 0, 0x40800000u }, ffour = mp_find_or_add(&c, OpConstant, f_ops, 3, 2);
    uint32_t ptr_u_v4 = mp_ptr(&c, 2, vec4), c_hw = mp_c_int(&c, (uint32_t)hw_mem);
    if (!t_bool || !vec3 || !fzero || !ffour || !ptr_u_v4 || !c_hw) MP_FAIL(&c, "out of memory");
    uint32_t zero4 = c.S.ins[store_at].w[2];
    (void)zero4;
    uint32_t hw_ptr = c.S.bound++, hw_vec = c.S.bound++, hw_x = c.S.bound++, is_static = c.S.bound++;
    uint32_t rgba = c.S.bound++, rgb = c.S.bound++, alpha = c.S.bound++, rgb_sq = c.S.bound++;
    uint32_t a_sq = c.S.bound++, scale = c.S.bound++, lit = c.S.bound++;
    uint32_t lx = c.S.bound++, ly = c.S.bound++, lz = c.S.bound++;
    uint32_t cx = c.S.bound++, cy = c.S.bound++, cz = c.S.bound++, chosen = c.S.bound++;
#define WL_OP(list, op, ...) do { const uint32_t args[] = { __VA_ARGS__ }; \
    if (!mp_emit(&c.S, list, op, args, sizeof args / sizeof args[0])) MP_FAIL(&c, "out of memory"); } while (0)
    WL_OP(&code, OpAccessChain, ptr_u_v4, hw_ptr, fh, c_hw);
    WL_OP(&code, OpLoad, vec4, hw_vec, hw_ptr);
    WL_OP(&code, OpCompositeExtract, scalar, hw_x, hw_vec, 0);
    WL_OP(&code, WL_FORD_EQUAL, t_bool, is_static, hw_x, fzero);
    WL_OP(&code, OpLoad, vec4, rgba, color);
    WL_OP(&code, OpVectorShuffle, vec3, rgb, rgba, rgba, 0, 1, 2);
    WL_OP(&code, OpCompositeExtract, scalar, alpha, rgba, 3);
    WL_OP(&code, WL_FMUL, vec3, rgb_sq, rgb, rgb);
    WL_OP(&code, WL_FMUL, scalar, a_sq, alpha, alpha);
    WL_OP(&code, WL_FMUL, scalar, scale, a_sq, ffour);
    WL_OP(&code, WL_VEC_TIMES_SCALAR, vec3, lit, rgb_sq, scale);
    WL_OP(&code, OpCompositeExtract, scalar, lx, lit, 0);
    WL_OP(&code, OpCompositeExtract, scalar, ly, lit, 1);
    WL_OP(&code, OpCompositeExtract, scalar, lz, lit, 2);
    WL_OP(&code, WL_SELECT, scalar, cx, is_static, lx, fzero);
    WL_OP(&code, WL_SELECT, scalar, cy, is_static, ly, fzero);
    WL_OP(&code, WL_SELECT, scalar, cz, is_static, lz, fzero);
    WL_OP(&code, OpCompositeConstruct, vec4, chosen, cx, cy, cz, fzero);
#undef WL_OP
    uint32_t *store = mp_own(&c.S, 3);
    if (!store) MP_FAIL(&c, "out of memory");
    store[0] = (3u << 16) | OpStore;
    store[1] = tc8;
    store[2] = chosen;
    c.S.ins[store_at].w = store;
    out = mp_reassemble(&c, (size_t)-1, &empty, store_at - 1, &code, &empty, out_words);
done:
    if (why) *why = c.why;
    free(code.v);
    mp_ctx_free(&c);
    return out;
}
