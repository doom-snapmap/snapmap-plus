/* Apply contact opacity before the ribbon's alpha clamp or the model's straight-alpha blend. */
static const char *const SD_PARMS[] = { "renderpositiontoviewtexture", "projectionmatrixz", "depthfalloff" };
static const char *const SD_TEXTURES[] = { "viewdepthmap" };
static const unsigned SD_PARM_COUNT = 3, SD_TEXTURE_COUNT = 1;
static int mp_read(const char *path, unsigned char **bytes, size_t *len);
static char *mp_dupn(const void *src, size_t n);

static char *sd_linear_knots(const char *text, size_t n, size_t *out_len, int glsl)
{
    const char *whole = glsl ? "in_Color" : "vertex.color";
    const char *masked = glsl ? "vec4( in_Color.rgb, 1.0 )" : "float4( vertex.color.rgb, 1.0 )";
    const char *rgba[] = { whole, masked };
    for (unsigned i = 0; i < 2; ++i) {
        char decode[80];
        snprintf(decode, sizeof decode, "DeGamma( %s )", rgba[i]);
        if (mp_find(text, n, decode)) return mp_replace_once(text, n, decode, rgba[i], out_len);
    }
    *out_len = n;
    return mp_dupn(text, n);
}

static char *sd_vertex_glsl(const char *text, size_t n, unsigned tex_end, unsigned shift, size_t *out_len)
{
    (void)tex_end; (void)shift;
    return sd_linear_knots(text, n, out_len, 1);
}

static uint32_t *sd_vertex_splice(const uint32_t *stock, size_t words, unsigned tex_end, unsigned shift,
                                  size_t *out_words, const char **why)
{
    mp_ctx c = { 0 };
    mp_list empty = { 0 };
    uint32_t *out = NULL;
    size_t first, last;
    (void)tex_end; (void)shift;
    if (!mp_parse(&c.S, stock, words) || !mp_main(&c, &first, &last)) MP_FAIL(&c, "the soft surface has no vertex entry");
    uint32_t decode = mp_named(&c.S, "DeGamma(vf4;", 1);
    unsigned changed = 0;
    for (size_t i = first; decode && i < last; ++i) {
        mp_ins *in = &c.S.ins[i];
        if (MP_OP(in) != OpFunctionCall || MP_N(in) != 5 || in->w[3] != decode) continue;
        uint32_t *load = mp_own(&c.S, 4);
        if (!load) MP_FAIL(&c, "out of memory");
        load[0] = (4u << 16) | OpLoad;
        load[1] = in->w[1]; load[2] = in->w[2]; load[3] = in->w[4];
        in->w = load;
        ++changed;
    }
    if (decode && changed != 1) MP_FAIL(&c, "the ribbon has no single knot colour conversion");
    out = mp_reassemble(&c, (size_t)-1, &empty, (size_t)-1, &empty, &empty, out_words);
done:
    *why = c.why;
    mp_ctx_free(&c);
    return out;
}

static char *sd_decl(const char *text, size_t len, size_t *out_len)
{
    const char *mesh_write = "result.color = tex2DDeGammaApprox( $transMap, fragment.texcoord0.xy ) * fragment.color;";
    const char *ribbon_clamp = "final.w = saturate( final.w );";
    char *inherited = NULL;
    if (!mp_find(text, len, "hlsl_fp {") && mp_find(text, len, "inherit basicBlend")) {
        unsigned char *parent = NULL;
        size_t n = 0;
        if (mp_read("generated/decls/renderprog/basicblend.decl", &parent, &n) != SH_MB_STOCK_OK) return NULL;
        const char *fp = mp_find((const char *)parent, n, "hlsl_fp {");
        const char *end = fp ? memchr(fp, '}', n - (size_t)(fp - (const char *)parent)) : NULL;
        size_t closing = len;
        while (closing && isspace((unsigned char)text[closing-1])) --closing;
        mp_buf b = { 0 };
        if (end && closing && text[closing-1] == '}') {
            mp_put(&b, text, closing-1);
            mp_put(&b, fp, (size_t)(end+1-fp));
            mp_puts(&b, "\n");
            mp_put(&b, text+closing-1, len-closing+1);
        }
        HeapFree(GetProcessHeap(), 0, parent);
        inherited = mp_take(&b, &len);
        if (!inherited) return NULL;
        text = inherited;
    }
    int ribbon = mp_find(text, len, ribbon_clamp) != NULL;
    char *replacement = ribbon ?
        sh_textf("final = sd_surface( final, fragment.position, $renderPositionToViewTexture, $projectionMatrixZ, $depthFalloff );\n\t\t%s", ribbon_clamp) :
        sh_textf("float4 sampleColor = tex2D( $transMap, fragment.texcoord0.xy );\n"
            "\t\tsampleColor.rgb = SRGBlinearApprox( sampleColor.rgb );\n"
            "\t\tresult.color = sampleColor * fragment.color;\n\t\t%s", SH_MODPROG_SD_CALL);
    size_t n = 0;
    char *body = replacement ? mp_replace_once(text, len, ribbon ? ribbon_clamp : mesh_write, replacement, &n) : NULL;
    free(replacement);
    free(inherited);
    if (!body) return NULL;
    if (ribbon) {
        char *linear = sd_linear_knots(body, n, &n, 0);
        free(body);
        if (!linear) return NULL;
        body = linear;
    }
    char *out = mp_add_header(body, n, SH_MODPROG_SD_HEADER, mp_find(body, n, "\r\n") ? "\r\n" : "\n", out_len);
    free(body);
    return out;
}

static char *sd_glsl(const char *text, size_t len, unsigned tex_end, unsigned shift, size_t *out_len)
{
    const char *block = "uniform freqHigh_fragmentUniforms_ubo {";
    int mesh = !mp_find(text, len, block);
    if (shift != 1 || (mesh && tex_end < 2)) return NULL;
    size_t n;
    char *bound = mp_glsl_bindings(text, len, mesh ? tex_end-2 : tex_end, 1, &n);
    if (!bound) return NULL;
    if (mesh) {
        char *linear = mp_replace_once(bound, n, "outLinear.a = SRGBlinearApprox( sRGBA.a );", "outLinear.a = sRGBA.a;", &n);
        free(bound);
        if (!linear) return NULL;
        bound = linear;
    }
    const char *main = mp_find(bound, n, "void main() {");
    const char *start = mp_find(bound, n, block);
    const char *at = start ? memchr(start, '}', (size_t)(bound+n-start)) : main;
    if (!at || !main || at > main) { free(bound); return NULL; }
    mp_buf b = { 0 };
    mp_put(&b, bound, (size_t)(at-bound));
    if (mesh) mp_printf(&b, "layout( binding = %u ) %s\n", tex_end-2, block);
    for (unsigned k = 0; k < SD_PARM_COUNT; ++k) mp_printf(&b, "\tvec4 %s;\n", SD_PARMS[k]);
    if (mesh) mp_puts(&b, "} freqHigh_fragmentUniforms;\n");
    mp_put(&b, at, (size_t)(main-at));
    mp_printf(&b, "layout( binding = %u ) uniform sampler2D samp_viewdepthmap;\n", tex_end);
    mp_puts(&b, SH_MODPROG_SD_GLSL);
    mp_put(&b, main, (size_t)(bound+n-main));
    free(bound);
    char *stage = mp_take(&b, &n);
    if (!stage) return NULL;
    const char *dest = mesh ? "out_FragColor0" : "final";
    const char *anchor = mesh ? "out_FragColor0 = tex2DDeGammaApprox( samp_transmap, vofi_TexCoord0.xy ) * vofi_Color;" : "final.w = saturate( final.w );";
    char *call = sh_textf("%s = sd_surface( %s, gl_FragCoord, freqHigh_fragmentUniforms.renderpositiontoviewtexture, "
        "freqHigh_fragmentUniforms.projectionmatrixz, freqHigh_fragmentUniforms.depthfalloff );", dest, dest);
    char *both = call ? (mesh ? sh_textf("%s\n\t\t%s", anchor, call) : sh_textf("%s\n\t\t%s", call, anchor)) : NULL;
    char *out = both ? mp_replace_once(stage, n, anchor, both, out_len) : NULL;
    free(stage); free(call); free(both);
    return out;
}

static int sd_name(mp_ctx *c, uint32_t op, uint32_t id, unsigned member, const char *name)
{
    uint32_t args[16] = { id, member };
    unsigned start = op == OpMemberName ? 2 : 1;
    unsigned n = (unsigned)strlen(name)/4 + 1;
    if (start+n > 16) return 0;
    memcpy(args+start, name, strlen(name)+1);
    return mp_emit(&c->S, &c->names, op, args, start+n) != NULL;
}

static uint32_t sd_frag_coord(mp_ctx *c, uint32_t vec)
{
    for (size_t i = 0; i < c->S.n; ++i) {
        mp_ins *in = &c->S.ins[i];
        if (MP_OP(in) == OpDecorate && MP_N(in) == 4 && in->w[2] == 11 && in->w[3] == 15) return in->w[1];
    }
    uint32_t pixel = c->S.bound++, ptr = mp_ptr(c, 1, vec);
    uint32_t var[] = { ptr, pixel, 1 }, builtin[] = { pixel, 11, 15 };
    if (!ptr || !mp_emit(&c->S, &c->extra, OpVariable, var, 3) ||
        !mp_emit(&c->S, &c->decos, OpDecorate, builtin, 3) || !sd_name(c, OpName, pixel, 0, "gl_FragCoord")) return 0;
    for (size_t i = 0; i < c->S.n; ++i) {
        mp_ins *in = &c->S.ins[i];
        if (MP_OP(in) != OpEntryPoint || in->w[1] != 4) continue;
        uint32_t count = MP_N(in), *w = mp_own(&c->S, count+1);
        if (!w) return 0;
        memcpy(w, in->w, count*sizeof *w);
        w[0] = ((count+1) << 16) | OpEntryPoint;
        w[count] = pixel;
        in->w = w;
        return pixel;
    }
    return 0;
}

static int sd_new_block(mp_ctx *c, uint32_t vec, unsigned binding, mp_blocks *block)
{
    uint32_t structure = c->S.bound++, fields[] = { structure, vec, vec, vec };
    uint32_t block_deco[] = { structure, 2 };
    if (!mp_emit(&c->S, &c->extra, OpTypeStruct, fields, 4) || !mp_emit(&c->S, &c->decos, OpDecorate, block_deco, 2) ||
        !sd_name(c, OpName, structure, 0, "freqHigh_fragmentUniforms_ubo")) return 0;
    for (unsigned k = 0; k < SD_PARM_COUNT; ++k) {
        uint32_t offset[] = { structure, k, 35, k*16 };
        if (!mp_emit(&c->S, &c->decos, OpMemberDecorate, offset, 4) || !sd_name(c, OpMemberName, structure, k, SD_PARMS[k])) return 0;
    }
    uint32_t id = c->S.bound++, ptr = mp_ptr(c, 2, structure);
    uint32_t var[] = { ptr, id, 2 }, unit[] = { id, 33, binding }, set[] = { id, 34, 0 };
    if (!ptr || !mp_emit(&c->S, &c->extra, OpVariable, var, 3) || !mp_emit(&c->S, &c->decos, OpDecorate, unit, 3) ||
        !mp_emit(&c->S, &c->decos, OpDecorate, set, 3) || !sd_name(c, OpName, id, 0, "freqHigh_fragmentUniforms")) return 0;
    block->v4 = vec;
    block->fh = id;
    block->n0 = 0;
    return 1;
}

/* basicBlend's four-channel gamma helper has one scalar call, for alpha. Keep the sampled coverage. */
static int sd_linear_alpha(mp_ctx *c)
{
    uint32_t color = mp_named(&c->S, "SRGBlinearApprox(vf4;", 1), scalar = mp_named(&c->S, "SRGBlinearApprox(f1;", 1);
    unsigned inside = 0, changed = 0;
    if (!color || !scalar) return 0;
    for (size_t i = 0; i < c->S.n; ++i) {
        mp_ins *in = &c->S.ins[i];
        if (MP_OP(in) == OpFunction) inside = in->w[2] == color;
        if (!inside || MP_OP(in) != OpFunctionCall || MP_N(in) != 5 || in->w[3] != scalar) continue;
        uint32_t *load = mp_own(&c->S, 4);
        if (!load) return 0;
        load[0] = (4u << 16) | OpLoad;
        load[1] = in->w[1]; load[2] = in->w[2]; load[3] = in->w[4];
        in->w = load;
        ++changed;
    }
    return changed == 1;
}

static uint32_t *sd_splice(const uint32_t *stock, size_t words, unsigned tex_end, unsigned shift,
                           size_t *out_words, const char **why)
{
    static const char *const samplers[] = { "sd_depth" };
    mp_import_spec spec = { SH_MODPROG_SD_SPIRV, SH_MODPROG_SD_SPIRV_WORDS, "sd_surface(", samplers, NULL, 1, "soft surface" };
    mp_ctx c = { 0 };
    mp_list code = { 0 }, heads = { 0 }, funcs = { 0 };
    mp_blocks block = { 0 };
    size_t first, last, at, variables;
    uint32_t entry, params[5], temps[5], *out = NULL;
    if (shift != 1 || !mp_parse(&c.S, stock, words) || !mp_main(&c, &first, &last)) MP_FAIL(&c, "the soft surface has no fragment entry");
    uint32_t final = mp_named(&c.S, "final", 0), color = final ? final : mp_named(&c.S, "out_FragColor0", 0);
    const mp_ins *var = color ? mp_def(&c.S, color) : NULL, *type = var ? mp_def(&c.S, var->w[1]) : NULL;
    if (!type || MP_OP(type) != OpTypePointer) MP_FAIL(&c, "the soft surface has no native colour");
    uint32_t vec = type->w[3];
    if (!mp_import(&c, &spec, tex_end, &entry, &funcs)) goto done;
    if (mp_named(&c.S, "freqHigh_fragmentUniforms", 0)) {
        if (!mp_shift_bindings(&c, tex_end, 1) || !mp_grow_block_in(&c, "freqHigh_fragmentUniforms", NULL, SD_PARMS, SD_PARM_COUNT, &block)) goto done;
    } else if (tex_end < 2 || !mp_shift_bindings(&c, tex_end-2, 1) || !sd_new_block(&c, vec, tex_end-2, &block) ||
               !sd_linear_alpha(&c)) {
        MP_FAIL(&c, "the soft model cannot bind its view parameters");
    }
    uint32_t pixel = sd_frag_coord(&c, vec);
    if (!pixel || !mp_entry_params(&funcs, entry, params, 5) || !mp_temps(&c, first, last, params, temps, 5, &heads, &variables))
        MP_FAIL(&c, "the surface has no compatible fragment position or shader function");
    for (at = first; at < last; ++at)
        if (MP_OP(&c.S.ins[at]) == OpStore && c.S.ins[at].w[1] == color) break;
    if (at == last) MP_FAIL(&c, "the surface does not write a colour");
    for (unsigned k = 0; k < 5; ++k) {
        uint32_t value = 0;
        if (k == 0) value = c.S.ins[at].w[2];
        else if (k == 1) {
            uint32_t load[] = { vec, value = c.S.bound++, pixel };
            if (!mp_emit(&c.S, &code, OpLoad, load, 3)) MP_FAIL(&c, "out of memory");
        } else value = mp_load_member(&c, &code, block.fh, vec, block.n0+k-2);
        uint32_t store[] = { temps[k], value };
        if (!value || !mp_emit(&c.S, &code, OpStore, store, 2)) MP_FAIL(&c, "out of memory");
    }
    uint32_t call[] = { vec, c.S.bound++, entry, temps[0], temps[1], temps[2], temps[3], temps[4] };
    uint32_t *store = mp_own(&c.S, 3);
    if (!store || !mp_emit(&c.S, &code, OpFunctionCall, call, 8)) MP_FAIL(&c, "out of memory");
    memcpy(store, c.S.ins[at].w, 3*sizeof *store);
    store[2] = call[1];
    c.S.ins[at].w = store;
    out = mp_reassemble(&c, variables, &heads, at-1, &code, &funcs, out_words);
done:
    *why = c.why;
    free(code.v); free(heads.v); free(funcs.v); mp_ctx_free(&c);
    return out;
}
