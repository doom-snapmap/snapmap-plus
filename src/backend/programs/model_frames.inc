/* Model UVs and the action's continuous cell index feed the same sampler as an animated ribbon. */
static const char *const MF_PARMS[] = { "gpuparticletexanimparms0", "gpuparticletexanimparms1", "tiling", "distortionscale" };
static const char *const MF_TEXTURES[] = { "ribbonmask", "ribbonmotionmap" };
static const unsigned MF_PARM_COUNT = 4, MF_TEXTURE_COUNT = 2;

static char *mf_decl(const char *text, size_t len, size_t *out_len)
{
    static const char *read = "float4 sampleColor = tex2D( $transMap, fragment.texcoord0.xy );";
    size_t n;
    char *body = rb_text(text, len, read, SH_MODPROG_MF_CALL, "sampleColor.rgb = SRGBlinearApprox( sampleColor.rgb );", "", &n);
    if (!body) return NULL;
    char *out = mp_add_header(body, n, SH_MODPROG_MF_HEADER, mp_find(body, n, "\r\n") ? "\r\n" : "\n", out_len);
    free(body);
    return out;
}

static char *mf_glsl(const char *text, size_t len, unsigned tex_end, unsigned shift, size_t *out_len)
{
    const char *read = "tex2DDeGammaApprox( samp_transmap, vofi_TexCoord0.xy )";
    const char *call = "mf_sample( vofi_TexCoord0, freqHigh_fragmentUniforms.gpuparticletexanimparms0, "
        "freqHigh_fragmentUniforms.gpuparticletexanimparms1, freqHigh_fragmentUniforms.tiling, freqHigh_fragmentUniforms.distortionscale )";
    size_t n;
    char *shifted = mp_glsl_bindings(text, len, tex_end, shift, &n);
    if (!shifted) return NULL;
    char *body = mp_replace_once(shifted, n, read, call, &n);
    free(shifted);
    if (!body) return NULL;
    const char *block = mp_find(body, n, "uniform freqHigh_fragmentUniforms_ubo {");
    const char *close = block ? memchr(block, '}', (size_t)(body+n-block)) : NULL;
    const char *main = mp_find(body, n, "void main() {");
    if (!close || !main || close >= main) { free(body); return NULL; }
    mp_buf out = { 0 };
    mp_put(&out, body, (size_t)(close-body));
    for (unsigned k = 0; k < MF_PARM_COUNT; ++k) mp_printf(&out, "\tvec4 %s;\n", MF_PARMS[k]);
    mp_put(&out, close, (size_t)(main-close));
    for (unsigned k = 0; k < MF_TEXTURE_COUNT; ++k)
        mp_printf(&out, "layout( binding = %u ) uniform sampler2D samp_%s;\n", tex_end+k, MF_TEXTURES[k]);
    mp_puts(&out, SH_MODPROG_MF_GLSL);
    mp_put(&out, main, (size_t)(body+n-main));
    free(body);
    return mp_take(&out, out_len);
}

static uint32_t *mf_splice_mode(const uint32_t *stock, size_t words, unsigned tex_end, unsigned shift,
                                size_t *out_words, const char **why, int hard)
{
    static const char *const samplers[] = { "mf_trans", "mf_ramp", "mf_flow" }, *const native[] = { "samp_transmap", NULL, NULL };
    mp_import_spec spec = { SH_MODPROG_MF_SPIRV, SH_MODPROG_MF_SPIRV_WORDS, "mf_sample(", samplers, native, 3, "model flipbook" };
    mp_ctx c = { 0 };
    mp_list heads = { 0 }, code = { 0 }, funcs = { 0 };
    mp_blocks block;
    uint32_t entry, params[5], temps[5], *out = NULL;
    size_t first, last, variables, at = 0;
    if (!mp_parse(&c.S, stock, words) || !mp_main(&c, &first, &last)) MP_FAIL(&c, "the model surface lacks a fragment entry");
    uint32_t lookup = mp_named(&c.S, "tex2DDeGammaApprox(", 1), atlas = mp_named(&c.S, "samp_transmap", 0);
    for (size_t i = first; i < last; ++i) {
        mp_ins *in = &c.S.ins[i];
        if (MP_OP(in) != OpFunctionCall || MP_N(in) != 6 || in->w[3] != lookup || in->w[4] != atlas) continue;
        if (at) MP_FAIL(&c, "the model surface samples its atlas twice");
        at = i;
    }
    if (!at) MP_FAIL(&c, "the model surface lacks its colour sample");
    if (hard) {
        uint32_t soft = mp_named(&c.S, "sd_surface(", 1);
        unsigned calls = 0;
        for (size_t i = first; soft && i < last; ++i) {
            mp_ins *in = &c.S.ins[i];
            if (MP_OP(in) != OpFunctionCall || MP_N(in) != 9 || in->w[3] != soft) continue;
            uint32_t *load = mp_own(&c.S, 4);
            if (!load) MP_FAIL(&c, "out of memory");
            load[0] = (4u << 16) | OpLoad;
            load[1] = in->w[1]; load[2] = in->w[2]; load[3] = in->w[4];
            in->w = load;
            ++calls;
        }
        if (calls != 1) MP_FAIL(&c, "the model does not have one surface fade");
    }
    if (!mp_import(&c, &spec, tex_end, &entry, &funcs) || !mp_shift_bindings(&c, tex_end, shift) ||
        !mp_grow_block_in(&c, "freqHigh_fragmentUniforms", NULL, MF_PARMS, MF_PARM_COUNT, &block)) goto done;
    if (!mp_entry_params(&funcs, entry, params, 5) || !mp_temps(&c, first, last, params, temps, 5, &heads, &variables))
        MP_FAIL(&c, "the model atlas function does not take five inputs");
    uint32_t uv = mp_named(&c.S, "vofi_TexCoord0", 0);
    const mp_ins *var = uv ? mp_def(&c.S, uv) : NULL, *ptr = var ? mp_def(&c.S, var->w[1]) : NULL;
    if (!ptr || ptr->w[3] != block.v4) MP_FAIL(&c, "the model lacks its surface UV");
    uint32_t uv_read[] = { block.v4, c.S.bound++, uv };
    if (!mp_emit(&c.S, &code, OpLoad, uv_read, 3)) MP_FAIL(&c, "out of memory");
    for (unsigned k = 0; k < 5; ++k) {
        uint32_t value = k ? mp_load_member(&c, &code, block.fh, block.v4, block.n0+k-1) : uv_read[1];
        uint32_t store[] = { temps[k], value };
        if (!value || !mp_emit(&c.S, &code, OpStore, store, 2)) MP_FAIL(&c, "out of memory");
    }
    uint32_t *call = mp_own(&c.S, 9);
    if (!call) MP_FAIL(&c, "out of memory");
    call[0] = (9u << 16) | OpFunctionCall;
    call[1] = block.v4; call[2] = c.S.ins[at].w[2]; call[3] = entry;
    memcpy(call+4, temps, sizeof temps);
    c.S.ins[at].w = call;
    out = mp_reassemble(&c, variables, &heads, at-1, &code, &funcs, out_words);
done:
    *why = c.why;
    free(code.v); free(heads.v); free(funcs.v); mp_ctx_free(&c);
    return out;
}

static uint32_t *mf_splice(const uint32_t *s, size_t n, unsigned end, unsigned shift, size_t *out, const char **why)
{ return mf_splice_mode(s, n, end, shift, out, why, 0); }

static uint32_t *mf_flat_splice(const uint32_t *s, size_t n, unsigned end, unsigned shift, size_t *out, const char **why)
{ return mf_splice_mode(s, n, end, shift, out, why, 1); }

static char *mf_without_fade(char *text, size_t len, const char *call, size_t *out_len)
{
    char *out = text ? mp_replace_once(text, len, call, "", out_len) : NULL;
    free(text);
    return out;
}

static char *mf_flat_decl(const char *text, size_t len, size_t *out_len)
{
    size_t n = 0;
    char *body = mf_decl(text, len, &n);
    return mf_without_fade(body, n, SH_MODPROG_SD_CALL, out_len);
}

static char *mf_flat_glsl(const char *text, size_t len, unsigned end, unsigned shift, size_t *out_len)
{
    size_t n = 0;
    char *body = mf_glsl(text, len, end, shift, &n);
    return mf_without_fade(body, n, "out_FragColor0 = sd_surface( out_FragColor0, gl_FragCoord, "
        "freqHigh_fragmentUniforms.renderpositiontoviewtexture, freqHigh_fragmentUniforms.projectionmatrixz, "
        "freqHigh_fragmentUniforms.depthfalloff );", out_len);
}
