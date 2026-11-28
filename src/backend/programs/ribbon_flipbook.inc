/* Both texture reads in the native fragment are replaced before tint, fog and premultiplication. */
static const char *const RB_TEXTURES[] = { "ribbonmotionmap" };
static const unsigned RB_TEXTURE_COUNT = 1;
static char *rb_width_glsl(const char *text, size_t len, unsigned tex_end, unsigned shift, size_t *out_len)
{
    (void)tex_end; (void)shift;
    return mp_replace_once(text, len, "vofi_TexCoord0.z = 0.0;",
        "vofi_TexCoord0.z = in_Tangent.w - 128.0 / 255.0; vofi_TexCoord0.y *= vofi_TexCoord0.z;", out_len);
}

static uint32_t *rb_width_splice(const uint32_t *stock, size_t words, unsigned tex_end, unsigned shift,
                                 size_t *out_words, const char **why)
{
    mp_ctx c = { 0 };
    mp_list add = { 0 }, empty = { 0 };
    size_t first, last, anchor;
    uint32_t *out = NULL;
    (void)tex_end; (void)shift;
    if (!mp_parse(&c.S, stock, words) || !mp_main(&c, &first, &last))
        MP_FAIL(&c, "the ribbon vertex has no entry");
    uint32_t tex = mp_named(&c.S, "vofi_TexCoord0", 0), tangent = mp_named(&c.S, "in_Tangent", 0);
    const mp_ins *v = tex ? mp_def(&c.S, tex) : NULL, *t = tangent ? mp_def(&c.S,tangent) : NULL;
    const mp_ins *p = v ? mp_def(&c.S,v->w[1]) : NULL, *q = t ? mp_def(&c.S,t->w[1]) : NULL;
    if (!p || !q || p->w[3] != q->w[3]) MP_FAIL(&c, "the ribbon vertex lacks its texture coordinates or tangent");
    uint32_t vec = p->w[3];
    const mp_ins *vt = mp_def(&c.S,vec);
    if (!vt || MP_OP(vt)!=OpTypeVector || vt->w[3]!=4) MP_FAIL(&c,"the ribbon vertex does not expose four channels");
    for (anchor = first; anchor < last; ++anchor) if (MP_OP(&c.S.ins[anchor]) == OpReturn) break;
    if (anchor + 1 != last) MP_FAIL(&c,"the ribbon vertex has no single return");
    uint32_t scalar=vt->w[2], coords=c.S.bound++, components=c.S.bound++, y=c.S.bound++,
        packed=c.S.bound++, width=c.S.bound++, weighted=c.S.bound++, pair=c.S.bound++, final=c.S.bound++;
    float neutral = 128.f / 255.f;
    uint32_t constant[] = { scalar, 0, 0 };
    memcpy(&constant[2], &neutral, sizeof neutral);
    uint32_t bias = mp_find_or_add(&c, OpConstant, constant, 3, 2);
    if (!bias) MP_FAIL(&c, "out of memory");
#define RB_WRITE(op, ...) do { \
    uint32_t args[] = { __VA_ARGS__ }; \
    if (!mp_emit(&c.S, &add, op, args, sizeof args / sizeof args[0])) MP_FAIL(&c, "out of memory"); \
} while (0)
    RB_WRITE(OpLoad,vec,coords,tex);
    RB_WRITE(OpLoad,vec,components,tangent);
    RB_WRITE(OpCompositeExtract,scalar,y,coords,1);
    RB_WRITE(OpCompositeExtract,scalar,packed,components,3);
    RB_WRITE(131,scalar,width,packed,bias); /* OpFSub */
    RB_WRITE(133,scalar,weighted,y,width); /* OpFMul */
    RB_WRITE(OpCompositeInsert,vec,pair,weighted,coords,1);
    RB_WRITE(OpCompositeInsert,vec,final,width,pair,2);
    RB_WRITE(OpStore,tex,final);
#undef RB_WRITE
    out=mp_reassemble(&c,(size_t)-1,&empty,anchor-1,&add,&empty,out_words);
done:
    *why=c.why;
    free(add.v); mp_ctx_free(&c);
    return out;
}

static char *rb_flip_decl(const char *text, size_t len, size_t *out_len)
{
    size_t n;
    char *body = rb_text(text, len,
        "float4 final = tex2D( $transMap, fragment.texcoord0.xy * $tiling.xy + _float2( myTime ) * $tiling.zw );",
        SH_MODPROG_RB_CALL, "final *= tex2D( $ribbonMask, fragment.texcoord1.xy );", "", &n);
    if (!body) return NULL;
    size_t m;
    char *vertex = mp_replace_once(body, n, "result.texcoord0.z = 0.0;",
        "result.texcoord0.z = vertex.tangent.w - 128.0 / 255.0; result.texcoord0.y *= result.texcoord0.z;", &m);
    free(body);
    if (!vertex) return NULL;
    char *out = mp_add_header(vertex, m, SH_MODPROG_RB_HEADER, mp_find(vertex, m, "\r\n") ? "\r\n" : "\n", out_len);
    free(vertex);
    return out;
}

static char *rb_flip_glsl(const char *text, size_t len, unsigned tex_end, unsigned shift, size_t *out_len)
{
    size_t n, bound_n;
    char *bound = mp_glsl_bindings(text, len, tex_end, shift, &bound_n);
    if (!bound) return NULL;
    char *body = rb_text(bound, bound_n,
        "vec4 final = tex2D( samp_transmap, vofi_TexCoord0.xy * freqHigh_fragmentUniforms.tiling.xy + vec2( myTime ) * freqHigh_fragmentUniforms.tiling.zw );",
        "vec4 final = rb_flipbook( vofi_TexCoord0, vofi_TexCoord1, freqHigh_fragmentUniforms.tiling, freqHigh_fragmentUniforms.distortionscale );",
        "final *= tex2D( samp_ribbonmask, vofi_TexCoord1.xy );", "", &n);
    free(bound);
    if (!body) return NULL;
    const char *block = mp_find(body, n, "uniform freqHigh_fragmentUniforms_ubo {");
    const char *close = block ? memchr(block, '}', (size_t)(body + n - block)) : NULL;
    const char *main_start = mp_find(body, n, "void main() {");
    if (!close || !main_start || close >= main_start) { free(body); return NULL; }
    mp_buf out = { 0 };
    mp_put(&out, body, (size_t)(close - body));
    mp_puts(&out, "\tvec4 distortionscale;\n");
    mp_put(&out, close, (size_t)(main_start - close));
    mp_printf(&out, "layout( binding = %u ) uniform sampler2D samp_ribbonmotionmap;\n", tex_end);
    mp_puts(&out, SH_MODPROG_RB_GLSL);
    mp_put(&out, main_start, (size_t)(body + n - main_start));
    free(body);
    return mp_take(&out, out_len);
}

static uint32_t *rb_flip_splice(const uint32_t *stock, size_t words, unsigned tex_end, unsigned shift,
                                size_t *out_words, const char **why)
{
    static const char *const samplers[] = { "rb_trans", "rb_ramp", "rb_flow" };
    static const char *const native[] = { "samp_transmap", "samp_ribbonmask", NULL };
    static const char *const inputs[] = { "vofi_TexCoord0", "vofi_TexCoord1" };
    mp_ctx c = { 0 };
    mp_blocks block;
    mp_import_spec spec = { SH_MODPROG_RB_SPIRV, SH_MODPROG_RB_SPIRV_WORDS, "rb_flipbook(", samplers, native, 3, "ribbon flipbook" };
    mp_list code = { 0 }, heads = { 0 }, funcs = { 0 };
    size_t first, last, variables, site[2] = { 0 };
    uint32_t entry, params[4], temps[4], *out = NULL;
    static const char *const scale[] = { "distortionscale" };
    if (!mp_parse(&c.S, stock, words) || !mp_main(&c, &first, &last) ||
        !mp_import(&c, &spec, tex_end, &entry, &funcs) ||
        !mp_shift_bindings(&c, tex_end, shift) ||
        !mp_grow_block_in(&c, "freqHigh_fragmentUniforms", NULL, scale, 1, &block)) goto done;
    for (unsigned k = 0; k < 2; ++k) {
        uint32_t sampler = mp_named(&c.S, native[k], 0);
        for (size_t i = first; i < last; ++i) {
            mp_ins *ins = &c.S.ins[i];
            if (MP_OP(ins) == OpFunctionCall && MP_N(ins) == 6 && ins->w[4] == sampler) {
                if (site[k]) MP_FAIL(&c, "the ribbon samples the same texture twice");
                site[k] = i;
            }
        }
    }
    if (!site[0] || site[1] <= site[0] || !mp_entry_params(&funcs, entry, params, 4) ||
        !mp_temps(&c, first, last, params, temps, 4, &heads, &variables))
        MP_FAIL(&c, "the ribbon is missing its base sample or mask");
    for (unsigned k = 0; k < 4; ++k) {
        uint32_t value;
        if (k < 2) {
            uint32_t id = mp_named(&c.S, inputs[k], 0);
            const mp_ins *v = id ? mp_def(&c.S, id) : NULL, *ptr = v ? mp_def(&c.S, v->w[1]) : NULL;
            if (!ptr || ptr->w[3] != block.v4) MP_FAIL(&c, "the ribbon inputs are incompatible");
            uint32_t load[] = { block.v4, value = c.S.bound++, id };
            if (!mp_emit(&c.S, &code, OpLoad, load, 3)) MP_FAIL(&c, "out of memory");
        } else {
            int member = k == 2 ? mp_member(&c.S, block.fh_struct, "tiling") : (int)block.n0;
            if (member < 0 || !(value = mp_load_member(&c, &code, block.fh, block.v4, member)))
                MP_FAIL(&c, "the ribbon has no tiling parameter");
        }
        uint32_t store[] = { temps[k], value };
        if (!mp_emit(&c.S, &code, OpStore, store, 2)) MP_FAIL(&c, "out of memory");
    }
    uint32_t *call = mp_own(&c.S, 8);
    if (!call) MP_FAIL(&c, "out of memory");
    call[0] = (8u << 16) | OpFunctionCall;
    call[1] = block.v4; call[2] = c.S.ins[site[0]].w[2]; call[3] = entry;
    memcpy(call + 4, temps, sizeof temps);
    c.S.ins[site[0]].w = call;
    /* The original mask multiplication is neutral for this material family. */
    const uint32_t *mask = c.S.ins[site[1]].w;
    uint32_t scalar = mp_def(&c.S, block.v4)->w[2];
    uint32_t s[] = { scalar, 0, 0x3f800000u }, one = mp_find_or_add(&c, OpConstant, s, 3, 2);
    uint32_t v[] = { block.v4, 0, one, one, one, one }, white = mp_find_or_add(&c, OpConstantComposite, v, 6, 2);
    uint32_t *copy = mp_own(&c.S, 4);
    if (!one || !white || !copy) MP_FAIL(&c, "out of memory");
    copy[0] = (4u << 16) | 83u; /* OpCopyObject */
    copy[1] = block.v4; copy[2] = mask[2]; copy[3] = white;
    c.S.ins[site[1]].w = copy;
    out = mp_reassemble(&c, variables, &heads, site[0] - 1, &code, &funcs, out_words);
done:
    *why = c.why;
    free(code.v); free(heads.v); free(funcs.v);
    mp_ctx_free(&c);
    return out;
}
