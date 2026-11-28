/* Depth-relative particle refraction shares the stock flipbook and soft-particle setup. */
static const char *const RF_PARMS[] = { "distortionscale" };
static const unsigned RF_COUNT = 1;

static char *rf_decl(const char *text, size_t len, size_t *out_len)
{
    size_t n;
    char *base = mp_replace_once(text, len, "result.color = ComputeDistortionMV( distortion, blur );",
                                 SH_MODPROG_RF_CALL, &n);
    if (!base) return NULL;
    char *out = mp_add_header(base, n, SH_MODPROG_RF_HEADER, mp_find(base, n, "\r\n") ? "\r\n" : "\n", out_len);
    free(base);
    return out;
}

static char *rf_glsl(const char *text, size_t len, unsigned tex_end, unsigned shift, size_t *out_len)
{
    static const char block[] = "uniform freqHigh_fragmentUniforms_ubo {";
    static const char anchor[] = "out_FragColor0 = ComputeDistortionMV( distortion, blur );";
    static const char call[] = "out_FragColor0 = rf_warp( dMap, vofi_Color, tc, interpolatedDepth, scale, "
        "freqHigh_fragmentUniforms.positiontoviewtexture, freqHigh_fragmentUniforms.distortionscale );";
    const char *start = mp_find(text, len, block);
    const char *close = start ? memchr(start, '}', (size_t)(text + len - start)) : NULL;
    const char *main_start = mp_find(text, len, "void main() {");
    mp_buf out = { 0 };
    size_t n;
    (void)tex_end;
    if (!close || !main_start || main_start <= close || shift) return NULL;
    mp_put(&out, text, (size_t)(close - text));
    mp_puts(&out, "\tvec4 distortionscale;\n");
    mp_put(&out, close, (size_t)(main_start - close));
    mp_puts(&out, SH_MODPROG_RF_GLSL);
    mp_put(&out, main_start, (size_t)(text + len - main_start));
    char *base = mp_take(&out, &n);
    if (!base) return NULL;
    char *patched = mp_replace_once(base, n, anchor, call, out_len);
    free(base);
    return patched;
}

static uint32_t *rf_splice(const uint32_t *stock, size_t words, unsigned tex_end, unsigned shift,
                           size_t *out_words, const char **why)
{
    static const char *const samplers[] = { "rf_depth" }, *const inputs[] = { "samp_viewdepthmap" };
    static const char *const locals[] = { "dMap", "vofi_Color", "tc", "interpolatedDepth", "scale" };
    const size_t nargs = 7;
    mp_ctx c = { 0 };
    mp_blocks block;
    mp_import_spec spec = { SH_MODPROG_RF_SPIRV, SH_MODPROG_RF_SPIRV_WORDS, "rf_warp(", samplers, inputs, 1, "refraction" };
    mp_list code = { 0 }, heads = { 0 }, funcs = { 0 };
    size_t first, last, variables, anchor;
    uint32_t entry, params[7], temps[7], call[10], *out = NULL;
    if (shift || !mp_parse(&c.S, stock, words) || !mp_main(&c, &first, &last))
        MP_FAIL(&c, "the refraction program has no fragment entry");
    if (!mp_import(&c, &spec, tex_end, &entry, &funcs) ||
        !mp_grow_block_in(&c, "freqHigh_fragmentUniforms", NULL, RF_PARMS, 1, &block)) goto done;
    uint32_t output = mp_named(&c.S, "out_FragColor0", 0);
    for (anchor = first; anchor < last; anchor++)
        if (MP_OP(&c.S.ins[anchor]) == OpStore && c.S.ins[anchor].w[1] == output) break;
    if (anchor == last || anchor + 1 >= last || MP_OP(&c.S.ins[anchor + 1]) != OpReturn ||
        !mp_entry_params(&funcs, entry, params, nargs) || !mp_temps(&c, first, last, params, temps, nargs, &heads, &variables))
        MP_FAIL(&c, "the refraction program has no final colour write");
    for (size_t k = 0; k < nargs; k++) {
        uint32_t value;
        if (k < 5) {
            uint32_t id = mp_named(&c.S, locals[k], 0);
            const mp_ins *var = id ? mp_def(&c.S, id) : NULL;
            const mp_ins *ptr = var ? mp_def(&c.S, var->w[1]) : NULL, *param = mp_def_any(&c, params[k]);
            if (!var || MP_OP(var) != OpVariable || !ptr || !param || ptr->w[3] != param->w[3])
                MP_FAIL(&c, "the refraction program has an incompatible particle input");
            uint32_t load[] = { ptr->w[3], value = c.S.bound++, id };
            if (!mp_emit(&c.S, &code, OpLoad, load, 3)) MP_FAIL(&c, "out of memory");
        } else {
            int member = k == 5 ? mp_member(&c.S, block.fh_struct, "positiontoviewtexture") : (int)block.n0;
            if (!(value = mp_load_member(&c, &code, block.fh, block.v4, member)))
                MP_FAIL(&c, "the refraction program lacks its view transform");
        }
        uint32_t store[] = { temps[k], value };
        if (!mp_emit(&c.S, &code, OpStore, store, 2)) MP_FAIL(&c, "out of memory");
    }
    call[0] = block.v4;
    call[1] = c.S.bound++;
    call[2] = entry;
    memcpy(call + 3, temps, sizeof temps);
    if (!mp_emit(&c.S, &code, OpFunctionCall, call, 10)) MP_FAIL(&c, "out of memory");
    uint32_t *store = mp_own(&c.S, 3);
    if (!store) MP_FAIL(&c, "out of memory");
    memcpy(store, c.S.ins[anchor].w, 3 * sizeof *store);
    store[2] = call[1];
    c.S.ins[anchor].w = store;
    out = mp_reassemble(&c, variables, &heads, anchor - 1, &code, &funcs, out_words);
done:
    *why = c.why;
    free(code.v); free(heads.v); free(funcs.v);
    mp_ctx_free(&c);
    return out;
}
