/* A skinned surface can supply its own RGB emission image while retaining the installed wound and lighting passes. */
static const char *const RGB_TEXTURES[] = { "rgbemissivemap" };
static const char *const RGB_PARMS[] = { "rgbemissiveuv" };
static const unsigned RGB_COUNT = 1;
static const char RGB_EYE_ALBEDO[] = "const float4 albedo = tex2DDeGammaApprox( $spareDiffuseMap, tc_parallax );";
static const char RGB_EYE_GL_ALBEDO[] = "vec4 albedo = tex2DDeGammaApprox( samp_sparediffusemap, tc_parallax );";

static char *rgb_decl(const char *text, size_t len, size_t *out_len)
{
    static const char inputs[] = "#template CUSTOM_TEXTURE_INPUTS( inputs ) {";
    static const char mask[] = "_float3( $bloomMaskScale.x * inputs.lightmap.x * inputs.lightmap.x )";
    size_t n;
    if (mp_find(text, len, RGB_EYE_ALBEDO)) {
        char *eye = mp_replace_once(text, len, RGB_EYE_ALBEDO,
            "const float4 albedo = tex2DDeGammaApprox( $spareDiffuseMap, tc_parallax );\n"
            "inputs.emissive = _float3( 0.0 );\n"
            "innerLayer.emissive = tex2D( $rgbEmissiveMap, tc_parallax * $rgbEmissiveUV.xy + $rgbEmissiveUV.zw ).xyz "
            "* $bloomMaskScale.x * $bloomColor.xyz;", &n);
        if (!eye) return NULL;
        char *out = mp_replace_once(eye, n, "inputs.specular_lighting += saturate(",
                                    "inputs.specular_lighting += innerLayer.emissive + saturate(", out_len);
        free(eye);
        return out;
    }
    char *base = mp_replace_once(text, len, inputs, "#template CUSTOM_TEXTURE_INPUTS( inputs ) {\n"
                                 "\t\t\tinputs.emissive = _float3( 0.0 );", &n);
    if (!base) return NULL;
    char *out = mp_replace_once(base, n, mask, "tex2D( $rgbEmissiveMap, fragment.texcoord0.xy * "
                                "$rgbEmissiveUV.xy + $rgbEmissiveUV.zw ).xyz * $bloomMaskScale.x", out_len);
    free(base);
    return out;
}

static char *rgb_glsl(const char *text, size_t len, unsigned tex_end, unsigned shift, size_t *out_len)
{
    static const char ubo[] = "uniform freqHigh_fragmentUniforms_ubo {";
    static const char last_sampler[] = "uniform sampler2D samp_vmtrphysicalpagesmap3;";
    static const char initial[] = "inputs.emissive = vec3( freqHigh_fragmentUniforms.bloommaskscale.x * sampleLightmap.x * sampleLightmap.x * freqHigh_fragmentUniforms.colorscale.x ) * freqHigh_fragmentUniforms.color.xyz * freqHigh_fragmentUniforms.bloomcolor.xyz;";
    static const char mask[] = "vec3( freqHigh_fragmentUniforms.bloommaskscale.x * inputs.lightmap.x * inputs.lightmap.x )";
    char sampler[160], *a = NULL, *b = NULL, *result = NULL;
    const char *block, *end;
    mp_buf extended = { 0 };
    size_t n;
    if (!(a = mp_glsl_bindings(text, len, tex_end, shift, &n))) goto done;
    block = mp_find(a, n, ubo);
    if (!block || !(end = memchr(block, '}', (size_t)(a + n - block)))) goto done;
    mp_put(&extended, a, (size_t)(end - a));
    mp_puts(&extended, "\tvec4 rgbemissiveuv;\n");
    mp_put(&extended, end, (size_t)(a + n - end));
    free(a);
    if (!(a = mp_take(&extended, &n))) goto done;
    snprintf(sampler, sizeof sampler, "%s\nlayout( binding = %u ) uniform sampler2D samp_rgbemissivemap;",
             last_sampler, tex_end);
    if (!(b = mp_replace_once(a, n, last_sampler, sampler, &n))) goto done;
    free(a);
    if (!(a = mp_replace_once(b, n, initial, "inputs.emissive = vec3( 0.0 );", &n))) goto done;
    if (mp_find(a, n, RGB_EYE_GL_ALBEDO)) {
        free(b);
        b = mp_replace_once(a, n, RGB_EYE_GL_ALBEDO,
            "vec4 albedo = tex2DDeGammaApprox( samp_sparediffusemap, tc_parallax );\n"
            "innerLayer.emissive = texture( samp_rgbemissivemap, tc_parallax * "
            "freqHigh_fragmentUniforms.rgbemissiveuv.xy + freqHigh_fragmentUniforms.rgbemissiveuv.zw ).xyz "
            "* freqHigh_fragmentUniforms.bloommaskscale.x * freqHigh_fragmentUniforms.bloomcolor.xyz;", &n);
        if (b) result = mp_replace_once(b, n, "inputs.specular_lighting += saturate(",
                                        "inputs.specular_lighting += innerLayer.emissive + saturate(", out_len);
        goto done;
    }
    result = mp_replace_once(a, n, mask, "texture( samp_rgbemissivemap, vofi_TexCoord0.xy * "
                             "freqHigh_fragmentUniforms.rgbemissiveuv.xy + freqHigh_fragmentUniforms.rgbemissiveuv.zw ).xyz * "
                             "freqHigh_fragmentUniforms.bloommaskscale.x", out_len);
done:
    free(a);
    free(b);
    return result;
}

static int rgb_member_chain(const mp_mod *m, uint32_t ptr, uint32_t base, int member, unsigned words)
{
    const mp_ins *chain = mp_def(m, ptr), *index, *axis;
    if (!chain || MP_OP(chain) != OpAccessChain || MP_N(chain) != words || chain->w[3] != base) return 0;
    index = mp_def(m, chain->w[4]);
    if (!index || MP_OP(index) != OpConstant || index->w[3] != (uint32_t)member) return 0;
    if (words == 5) return 1;
    axis = mp_def(m, chain->w[5]);
    return axis && MP_OP(axis) == OpConstant && axis->w[3] == 0;
}

static int rgb_loaded_x(const mp_mod *m, uint32_t id, uint32_t base, int member)
{
    const mp_ins *load = mp_def(m, id);
    return load && MP_OP(load) == OpLoad && rgb_member_chain(m, load->w[3], base, member, 6);
}

static uint32_t *rgb_splice(const uint32_t *stock, size_t words, unsigned tex_end, unsigned shift,
                            size_t *out_words, const char **why)
{
    enum { RGB_FADD = 129, RGB_FMUL = 133, RGB_VECTOR_TIMES_SCALAR = 142 };
    mp_ctx c = { 0 };
    mp_blocks bk;
    mp_list code = { 0 }, empty = { 0 };
    uint32_t *out = NULL, uv, inputs, native, scale = 0;
    size_t first, last, initial = 0, splat = 0, eye_composite = 0;
    if (!mp_parse(&c.S, stock, words) || !mp_main(&c, &first, &last)) MP_FAIL(&c, "its skin fragment lacks main");
    if (!mp_shift_bindings(&c, tex_end, shift) ||
        !mp_grow_block_in(&c, "freqHigh_fragmentUniforms", NULL, RGB_PARMS, RGB_COUNT, &bk)) goto done;
    uv = mp_named(&c.S, "vofi_TexCoord0", 0);
    inputs = mp_named(&c.S, "inputs", 0);
    native = mp_named(&c.S, "samp_vmtrphysicalpagesmap3", 0);
    if (!uv || !inputs || !native) MP_FAIL(&c, "its skin fragment inputs changed");
    const mp_ins *iv = mp_def(&c.S, inputs), *texvar = mp_def(&c.S, native), *coordvar = mp_def(&c.S, uv);
    const mp_ins *ip = iv ? mp_def(&c.S, iv->w[1]) : NULL, *sp = texvar ? mp_def(&c.S, texvar->w[1]) : NULL;
    const mp_ins *vp = coordvar ? mp_def(&c.S, coordvar->w[1]) : NULL;
    if (!ip || MP_OP(ip) != OpTypePointer || !sp || MP_OP(sp) != OpTypePointer || sp->w[2] ||
        !vp || MP_OP(vp) != OpTypePointer || vp->w[3] != bk.v4) MP_FAIL(&c, "its skin fragment inputs changed");
    int light = mp_member(&c.S, ip->w[3], "lightmap"), emission = mp_member(&c.S, ip->w[3], "emissive");
    int gain = mp_member(&c.S, bk.fh_struct, "bloommaskscale");
    uint32_t eye_uv = mp_named(&c.S, "tc_parallax", 0);
    int specular = mp_member(&c.S, ip->w[3], "specular_lighting");
    for (size_t i = first; i < last; i++) {
        const mp_ins *op = &c.S.ins[i];
        if (MP_OP(op) == OpStore && !initial && rgb_member_chain(&c.S, op->w[1], inputs, emission, 5)) initial = i;
        if (eye_uv && MP_OP(op) == OpStore && rgb_member_chain(&c.S, op->w[1], inputs, specular, 5)) {
            const mp_ins *value = mp_def(&c.S, op->w[2]);
            if (value && MP_OP(value) == RGB_FADD) {
                if (eye_composite) MP_FAIL(&c, "the eye has two specular composites");
                eye_composite = i;
            }
        }
        if (MP_OP(op) != OpCompositeConstruct || MP_N(op) != 6 || op->w[3] != op->w[4] || op->w[3] != op->w[5]) continue;
        const mp_ins *b = mp_def(&c.S, op->w[3]);
        if (!b || MP_OP(b) != RGB_FMUL || !rgb_loaded_x(&c.S, b->w[4], inputs, light)) continue;
        const mp_ins *a = mp_def(&c.S, b->w[3]);
        if (!a || MP_OP(a) != RGB_FMUL || !rgb_loaded_x(&c.S, a->w[4], inputs, light) ||
            !rgb_loaded_x(&c.S, a->w[3], bk.fh, gain)) continue;
        if (splat) MP_FAIL(&c, "its skin fragment has two final bloom terms");
        splat = i;
        scale = a->w[3];
    }
    size_t composite = eye_uv ? eye_composite : splat;
    if (!initial || initial >= composite)
        MP_FAIL(&c, "its material lacks the stock base and composite emission");
    const mp_ins *v4 = mp_def(&c.S, bk.v4);
    if (!v4 || MP_OP(v4) != OpTypeVector || v4->w[3] != 4) MP_FAIL(&c, "its material vector type changed");
    uint32_t vec3 = eye_uv ? mp_def(&c.S, c.S.ins[eye_composite].w[2])->w[1] : c.S.ins[splat].w[1];
    uint32_t type2[3] = { 0, v4->w[2], 2 };
    uint32_t vec2 = mp_find_or_add(&c, OpTypeVector, type2, 3, 1);
    if (eye_uv) {
        const mp_ins *var = mp_def(&c.S, eye_uv);
        const mp_ins *ptr = var && MP_OP(var) == OpVariable ? mp_def(&c.S, var->w[1]) : NULL;
        if (!ptr || MP_OP(ptr) != OpTypePointer || ptr->w[3] != vec2)
            MP_FAIL(&c, "the eye's refracted coordinate is no longer a two-component UV");
    }
    uint32_t zero_ops[2] = { vec3, 0 }, zero = mp_find_or_add(&c, OpConstantNull, zero_ops, 2, 2);
    uint32_t transform = mp_load_member(&c, &code, bk.fh, bk.v4, (int)bk.n0);
    if (!vec2 || !zero || !transform) MP_FAIL(&c, "out of memory");
    uint32_t tex = c.S.bound++, image = c.S.bound++, coords = c.S.bound++, xy = c.S.bound++;
    uint32_t mul = c.S.bound++, add = c.S.bound++, scaled = c.S.bound++, mapped = c.S.bound++;
    uint32_t sample = c.S.bound++, rgb = c.S.bound++;
#define RGB_EMIT(list, op, ...) do { const uint32_t args[] = { __VA_ARGS__ }; \
    if (!mp_emit(&c.S, list, op, args, sizeof args / sizeof args[0])) MP_FAIL(&c, "out of memory"); } while (0)
    RGB_EMIT(&c.globals, OpVariable, sp->w[1], tex, 0);
    RGB_EMIT(&c.decos, OpDecorate, tex, 34, 0);
    RGB_EMIT(&c.decos, OpDecorate, tex, 33, tex_end);
    RGB_EMIT(&code, OpLoad, sp->w[3], image, tex);
    if (eye_uv) {
        RGB_EMIT(&code, OpLoad, vec2, xy, eye_uv);
    } else {
        RGB_EMIT(&code, OpLoad, bk.v4, coords, uv);
        RGB_EMIT(&code, OpVectorShuffle, vec2, xy, coords, coords, 0, 1);
    }
    RGB_EMIT(&code, OpVectorShuffle, vec2, mul, transform, transform, 0, 1);
    RGB_EMIT(&code, OpVectorShuffle, vec2, add, transform, transform, 2, 3);
    RGB_EMIT(&code, RGB_FMUL, vec2, scaled, xy, mul);
    RGB_EMIT(&code, RGB_FADD, vec2, mapped, scaled, add);
    RGB_EMIT(&code, OpImageSampleImplicitLod, bk.v4, sample, image, mapped);
    RGB_EMIT(&code, OpVectorShuffle, vec3, rgb, sample, sample, 0, 1, 2);
    uint32_t *store = mp_own(&c.S, 3), *product = mp_own(&c.S, 5);
    if (!store || !product) MP_FAIL(&c, "out of memory");
    memcpy(store, c.S.ins[initial].w, 3 * sizeof *store);
    store[2] = zero;
    c.S.ins[initial].w = store;
    if (eye_uv) {
        int tint_member = mp_member(&c.S, bk.fh_struct, "bloomcolor");
        if (tint_member < 0 || gain < 0) MP_FAIL(&c, "the eye lacks its bloom colour or scale");
        uint32_t tint = mp_load_member(&c, &code, bk.fh, bk.v4, tint_member);
        uint32_t gain4 = mp_load_member(&c, &code, bk.fh, bk.v4, gain);
        if (!tint || !gain4) MP_FAIL(&c, "out of memory");
        uint32_t rgb_tint = c.S.bound++, power = c.S.bound++, lit = c.S.bound++, glow = c.S.bound++, sum = c.S.bound++;
        RGB_EMIT(&code, OpVectorShuffle, vec3, rgb_tint, tint, tint, 0, 1, 2);
        RGB_EMIT(&code, OpCompositeExtract, v4->w[2], power, gain4, 0);
        RGB_EMIT(&code, RGB_FMUL, vec3, lit, rgb, rgb_tint);
        RGB_EMIT(&code, RGB_VECTOR_TIMES_SCALAR, vec3, glow, lit, power);
        RGB_EMIT(&code, RGB_FADD, vec3, sum, c.S.ins[eye_composite].w[2], glow);
        memcpy(product, c.S.ins[eye_composite].w, 3 * sizeof *product);
        product[2] = sum;
        c.S.ins[eye_composite].w = product;
    } else {
        product[0] = (5u << 16) | RGB_VECTOR_TIMES_SCALAR;
        product[1] = vec3; product[2] = c.S.ins[splat].w[2]; product[3] = rgb; product[4] = scale;
        c.S.ins[splat].w = product;
    }
#undef RGB_EMIT
    out = mp_reassemble(&c, (size_t)-1, &empty, composite - 1, &code, &empty, out_words);
done:
    if (why) *why = c.why;
    free(code.v);
    mp_ctx_free(&c);
    return out;
}
