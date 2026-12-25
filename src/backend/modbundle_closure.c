/* modbundle_closure.c -- render programs, classification, campaign/model closure and script checks. */
#include "modbundle_internal.h"
#include "sdkparse.h"

/* ----------------------------------------------------- render programs ---- */
/* A bundle that carries a render program must carry what the engine checks: the cooked program's checksum is
 * MD5fold of the served decl text, each SPIR-V header holds the MD5fold of its stage text, and every stage
 * and permutation the engine binds is present (a missing stage file is a fatal error at bind). MD5fold is
 * MD5 with its four 32-bit words XORed together (VK 0x1402d6a90). */

static const uint32_t MB_MD5_K[64] = {
    0xd76aa478u, 0xe8c7b756u, 0x242070dbu, 0xc1bdceeeu, 0xf57c0fafu, 0x4787c62au, 0xa8304613u, 0xfd469501u,
    0x698098d8u, 0x8b44f7afu, 0xffff5bb1u, 0x895cd7beu, 0x6b901122u, 0xfd987193u, 0xa679438eu, 0x49b40821u,
    0xf61e2562u, 0xc040b340u, 0x265e5a51u, 0xe9b6c7aau, 0xd62f105du, 0x02441453u, 0xd8a1e681u, 0xe7d3fbc8u,
    0x21e1cde6u, 0xc33707d6u, 0xf4d50d87u, 0x455a14edu, 0xa9e3e905u, 0xfcefa3f8u, 0x676f02d9u, 0x8d2a4c8au,
    0xfffa3942u, 0x8771f681u, 0x6d9d6122u, 0xfde5380cu, 0xa4beea44u, 0x4bdecfa9u, 0xf6bb4b60u, 0xbebfbc70u,
    0x289b7ec6u, 0xeaa127fau, 0xd4ef3085u, 0x04881d05u, 0xd9d4d039u, 0xe6db99e5u, 0x1fa27cf8u, 0xc4ac5665u,
    0xf4292244u, 0x432aff97u, 0xab9423a7u, 0xfc93a039u, 0x655b59c3u, 0x8f0ccc92u, 0xffeff47du, 0x85845dd1u,
    0x6fa87e4fu, 0xfe2ce6e0u, 0xa3014314u, 0x4e0811a1u, 0xf7537e82u, 0xbd3af235u, 0x2ad7d2bbu, 0xeb86d391u
};
static const unsigned char MB_MD5_S[16] = { 7, 12, 17, 22, 5, 9, 14, 20, 4, 11, 16, 23, 6, 10, 15, 21 };

static void mb_md5_block(uint32_t h[4], const unsigned char *p)
{
    uint32_t m[16], a = h[0], b = h[1], c = h[2], d = h[3];
    int i;
    for (i = 0; i < 16; i++)
        m[i] = (uint32_t)p[4 * i] | ((uint32_t)p[4 * i + 1] << 8) | ((uint32_t)p[4 * i + 2] << 16) |
               ((uint32_t)p[4 * i + 3] << 24);
    for (i = 0; i < 64; i++) {
        uint32_t f, t;
        int g, s = MB_MD5_S[(i >> 4) * 4 + (i & 3)];
        if (i < 16) { f = (b & c) | (~b & d); g = i; }
        else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) & 15; }
        else if (i < 48) { f = b ^ c ^ d; g = (3 * i + 5) & 15; }
        else { f = c ^ (b | ~d); g = (7 * i) & 15; }
        t = f + a + MB_MD5_K[i] + m[g];
        a = d; d = c; c = b;
        b = b + ((t << s) | (t >> (32 - s)));
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
}

void sh_mb_md5(const void *data, size_t len, unsigned char digest[16])
{
    uint32_t h[4] = { 0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u };
    const unsigned char *p = (const unsigned char *)data;
    unsigned char tail[128];
    uint64_t bits = (uint64_t)len * 8u;
    size_t done = 0, rest, pad, i;
    for (; done + 64 <= len; done += 64) mb_md5_block(h, p + done);
    rest = len - done;
    memcpy(tail, p + done, rest);
    tail[rest] = 0x80;
    pad = rest < 56 ? 64 : 128;
    memset(tail + rest + 1, 0, pad - rest - 1);
    for (i = 0; i < 8; i++) tail[pad - 8 + i] = (unsigned char)(bits >> (8 * i));
    mb_md5_block(h, tail);
    if (pad == 128) mb_md5_block(h, tail + 64);
    for (i = 0; i < 16; i++) digest[i] = (unsigned char)(h[i / 4] >> (8 * (i % 4)));
}

unsigned sh_mb_md5fold(const void *data, size_t len)
{
    unsigned char d[16];
    uint32_t w[4];
    int i;
    sh_mb_md5(data, len, d);
    for (i = 0; i < 4; i++)
        w[i] = (uint32_t)d[4 * i] | ((uint32_t)d[4 * i + 1] << 8) | ((uint32_t)d[4 * i + 2] << 16) |
               ((uint32_t)d[4 * i + 3] << 24);
    return w[0] ^ w[1] ^ w[2] ^ w[3];
}

static uint32_t mb_be32(const unsigned char *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint32_t mb_le32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int mb_stage_text_ok(const unsigned char *t, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (!(t[i] == '\t' || t[i] == '\n' || t[i] == '\r' || (t[i] >= 0x20 && t[i] < 0x7f))) return 0;
    return 1;
}

/* The body reader (VK 0x14190f4a0, GL 0x141904030) ends with three stage
 * records -- u32, u32, u16 (big-endian), then the stage text as a
 * little-endian u32 length and that many bytes -- and a 36-byte trailer of
 * nine u32 fields. The fields before the records depend on the renderparm
 * types the engine resolves while reading, so the records are found from the
 * end: the one offset whose three records end exactly at the trailer. */
int sh_mb_rp_stages(const unsigned char *bin, size_t len, size_t off[3], size_t n[3])
{
    size_t p, found = 0, o[3] = { 0, 0, 0 }, c[3] = { 0, 0, 0 };
    if (!bin || len < 8 + 3 * 14 + 36) return 0;
    for (p = 8; p + 3 * 14 + 36 <= len; p++) {
        size_t q = p, to[3], tn[3];
        int k;
        for (k = 0; k < 3; k++) {
            uint32_t ln;
            if (q + 14 > len - 36) break;
            ln = mb_le32(bin + q + 10);
            if (ln > len - 36 - (q + 14)) break;
            if (!mb_stage_text_ok(bin + q + 14, ln)) break;
            to[k] = q + 14; tn[k] = ln;
            q += 14 + ln;
        }
        if (k == 3 && q == len - 36) {
            if (++found > 1) return -1;
            memcpy(o, to, sizeof o); memcpy(c, tn, sizeof c);
        }
    }
    if (!found) return 0;
    if (off) memcpy(off, o, sizeof o);
    if (n) memcpy(n, c, sizeof c);
    return 1;
}

/* The stage loader's file name: "generated/spirv/" + the program's name with
 * its extension replaced, where a basename (extension included) of 38 or more
 * characters is cut into 30-character components. */
char *sh_mb_spirv_request(const char *name, const char *ext)
{
    const char *slash = strrchr(name, '/'), *base = slash ? slash + 1 : name, *dot = strrchr(base, '.');
    size_t dir_n = (size_t)(base - name), base_n = dot ? (size_t)(dot - base) : strlen(base), ext_n = strlen(ext);
    size_t pos = 0, i;
    char *out = (char *)malloc(16 + dir_n + base_n + base_n / 30 + ext_n + 1);
    if (!out) return NULL;
    memcpy(out, "generated/spirv/", 16); pos = 16;
    memcpy(out + pos, name, dir_n); pos += dir_n;
    if (base_n + ext_n < 38) {
        memcpy(out + pos, base, base_n); pos += base_n;
    } else {
        for (i = 0; i < base_n; i++) {
            if (i && i % 30 == 0) out[pos++] = '/';
            out[pos++] = base[i];
        }
    }
    memcpy(out + pos, ext, ext_n + 1);
    return out;
}

/* generated/renderprogs/permutations/<program>_<16 hex digits>.decl: the name
 * the permutation lookup formats (VK 0x141910010) and passes to DeclFind. */
int sh_mb_rp_permutation(const char *request, char **program, char mask[17])
{
    static const char prefix[] = "generated/renderprogs/permutations/";
    size_t n = strlen(request), pn = sizeof prefix - 1, i, prog_n;
    const char *m;
    if (n < pn + 1 + 1 + 16 + 5 || strncmp(request, prefix, pn) != 0 || strcmp(request + n - 5, ".decl") != 0)
        return 0;
    m = request + n - 5 - 16;
    if (m[-1] != '_') return 0;
    for (i = 0; i < 16; i++)
        if (!((m[i] >= '0' && m[i] <= '9') || (m[i] >= 'a' && m[i] <= 'f'))) return 0;
    prog_n = (size_t)(m - 1 - (request + pn));
    if (prog_n == 0) return 0;
    if (program && !(*program = sh_textn(request + pn, prog_n))) return 0;
    if (mask) { memcpy(mask, m, 16); mask[16] = 0; }
    return 1;
}

/* Files the engine writes or shares between every program (check 7). */
const char *mb_rp_forbidden(const char *r)
{
    const char *slash = strrchr(r, '/');
    if (mb_starts(r, "decls/renderprogs/"))
        return "a shared render-program include (decls/renderprogs/) changes every program that includes it";
    if (!strcmp(slash ? slash + 1 : r, "vulkan_pipelines.bin"))
        return "vulkan_pipelines.bin is the engine's pipeline warm-up list";
    if (mb_starts(r, "generated/glslbinaries/"))
        return "generated/glslBinaries/ is the OpenGL driver's binary cache";
    if (mb_starts(r, "generated/glsl/"))
        return "generated/glsl/ is the engine's debug dump of generated GLSL";
    return NULL;
}

typedef struct mb_rp {
    sh_mb_bundle *b;
    const wchar_t *root;
    unsigned char *used;
} mb_rp;

#define MB_RP_ERR(strict, ...) do { if (strict) mb_error(rp->b, __VA_ARGS__); else mb_warn(rp->b, __VA_ARGS__); } while (0)

static sh_mb_file *mb_rp_find(mb_rp *rp, const char *request)
{
    size_t i;
    for (i = 0; i < rp->b->file_count; i++)
        if (!strcmp(rp->b->files[i].request, request)) { rp->used[i] = 1; return &rp->b->files[i]; }
    return NULL;
}

/* The file's bytes: a carried file from the folder, a pointer from the
 * installed game. Free with mb_rp_release. */
static unsigned char *mb_rp_bytes(mb_rp *rp, const sh_mb_file *f, size_t *len, int *heap)
{
    *heap = 0;
    *len = 0;
    if (f->stock) {
        unsigned char *bytes = NULL;
        if (!f->stock_source || sh_mb_stock_read(f->stock_source, f->blob, &bytes, len, f->path, NULL) != SH_MB_STOCK_OK) {
            mb_error(rp->b, "cannot read %s to check its render program", f->path);
            return NULL;
        }
        *heap = 1;
        return bytes;
    } else {
        unsigned char *bytes;
        wchar_t *full = sh_mb_payload_wpath(rp->root, f->path);
        if (!full) return NULL;
        bytes = mb_read_wfile(full, MB_ANY_SIZE, len);
        free(full);
        if (!bytes) mb_error(rp->b, "cannot read %s to check its render program", f->path);
        return bytes;
    }
}

static void mb_rp_release(unsigned char *p, int heap)
{
    if (!p) return;
    if (heap) HeapFree(GetProcessHeap(), 0, p);
    else free(p);
}

/* Check 1: magic 0xB68800AD, then the checksum SetText (VK 0x141563030)
 * stores: MD5fold of the decl text without trailing spaces, CRs and LFs.
 * Returns the cooked bytes on success (the caller releases them). */
static unsigned char *mb_rp_check_bin(mb_rp *rp, const sh_mb_file *decl, const sh_mb_file *bin, int strict,
                                      size_t *bin_len, int *bin_heap)
{
    size_t dlen = 0, blen = 0;
    int dheap = 0, bheap = 0;
    unsigned char *d = mb_rp_bytes(rp, decl, &dlen, &dheap), *c;
    unsigned want, got;
    if (!d) return NULL;
    while (dlen && (d[dlen - 1] == ' ' || d[dlen - 1] == '\r' || d[dlen - 1] == '\n')) dlen--;
    want = sh_mb_md5fold(d, dlen);
    mb_rp_release(d, dheap);
    c = mb_rp_bytes(rp, bin, &blen, &bheap);
    if (!c) return NULL;
    if (blen < 8 || mb_be32(c) != 0xB68800ADu) {
        MB_RP_ERR(strict, "%s is not a cooked render program (magic 0xB68800AD missing)", bin->path);
        mb_rp_release(c, bheap);
        return NULL;
    }
    got = mb_be32(c + 4);
    if (got != want) {
        MB_RP_ERR(strict, "%s has checksum %08x but MD5fold of %s is %08x: the engine ignores it and compiles the decl text",
                  bin->path, got, decl->path, want);
        mb_rp_release(c, bheap);
        return NULL;
    }
    *bin_len = blen;
    *bin_heap = bheap;
    return c;
}

/* Check 2 on one SPIR-V file: header {4, hashA, hashB, length}, big-endian;
 * hashA is MD5fold of the stage text when it is known (stage != NULL). */
static void mb_rp_check_spirv(mb_rp *rp, const sh_mb_file *f, const unsigned char *stage, size_t stage_n, int strict)
{
    size_t len = 0;
    int heap = 0;
    unsigned char *s = mb_rp_bytes(rp, f, &len, &heap);
    if (!s) return;
    if (len < 16 || mb_be32(s) != 4u)
        MB_RP_ERR(strict, "%s: SPIR-V header version is not 4 (the engine stops with \"out of date\" at a map load)", f->path);
    else if (mb_be32(s + 12) != len - 16)
        MB_RP_ERR(strict, "%s: SPIR-V header length %u but %llu bytes follow it", f->path, mb_be32(s + 12),
                  (unsigned long long)(len - 16));
    else if (stage && mb_be32(s + 4) != sh_mb_md5fold(stage, stage_n))
        MB_RP_ERR(strict, "%s: SPIR-V hash %08x is not MD5fold of its stage text in the cooked program (%08x): "
                  "the engine stops with \"out of date\" at a map load",
                  f->path, mb_be32(s + 4), sh_mb_md5fold(stage, stage_n));
    mb_rp_release(s, heap);
}

/* One program unit (the program or one permutation): checks 1 to 3 for the
 * Vulkan files, check 1 for an OpenGL _pc.bin if one ships. `name` is what
 * the engine builds the SPIR-V names from. */
static void mb_rp_unit(mb_rp *rp, const sh_mb_file *decl, const char *stem, const char *name, int strict)
{
    static const char *const ext[3] = { ".vspv", ".fspv", ".cspv" };
    static const char *const stage_name[3] = { "vertex", "fragment", "compute" };
    char *req;
    const sh_mb_file *bin, *gl;
    unsigned char *c;
    size_t blen = 0, off[3], n[3];
    int heap = 0, k, r;

    req = sh_textf("%s_pc.bin", stem);
    if (!req) { mb_error(rp->b, "out of memory"); return; }
    gl = mb_rp_find(rp, req);
    free(req);
    if (gl) {
        size_t gl_len = 0;
        int gl_heap = 0;
        mb_rp_release(mb_rp_check_bin(rp, decl, gl, strict, &gl_len, &gl_heap), gl_heap);
    }
    req = sh_textf("%s_pc_vulkan.bin", stem);
    if (!req) { mb_error(rp->b, "out of memory"); return; }
    bin = mb_rp_find(rp, req);
    if (!bin) {
        MB_RP_ERR(strict, "%s ships no native/%s: Vulkan needs the cooked program", decl->path, req);
        free(req);
        return;
    }
    free(req);
    c = mb_rp_check_bin(rp, decl, bin, strict, &blen, &heap);
    if (!c) return;
    r = sh_mb_rp_stages(c, blen, off, n);
    for (k = 0; k < 3; k++) {
        const sh_mb_file *s;
        if (r == 1 && n[k] == 0) continue;
        if (!(req = sh_mb_spirv_request(name, ext[k]))) { mb_error(rp->b, "out of memory"); break; }
        s = mb_rp_find(rp, req);
        if (!s) {
            /* With the stage texts unknown, only the two stages every
             * drawing program has are required. */
            if (r == 1 || k < 2)
                MB_RP_ERR(strict, "%s needs native/%s (its %s stage): the engine stops with \"not found\" when it binds",
                          decl->path, req, stage_name[k]);
            free(req);
            continue;
        }
        free(req);
        mb_rp_check_spirv(rp, s, r == 1 ? c + off[k] : NULL, r == 1 ? n[k] : 0, strict);
    }
    if (r != 1)
        mb_warn(rp->b, "%s: the stage texts were not found, so SPIR-V hashes were not checked (version and length only)",
                bin->path);
    mb_rp_release(c, heap);
}

/* A permutation decl is decl text the engine parses like the program's. */
static int mb_rp_decl_ok(mb_rp *rp, const sh_mb_file *f, int strict)
{
    size_t len = 0;
    int heap = 0, ok;
    unsigned char *t = mb_rp_bytes(rp, f, &len, &heap);
    if (!t) return 0;
    ok = sh_decl_text_well_formed(t, len);
    if (!ok) MB_RP_ERR(strict, "%s is not a well-formed decl", f->path);
    mb_rp_release(t, heap);
    return ok;
}

static int mb_rp_last_has_dot(const char *name, size_t n)
{
    size_t i = n;
    while (i > 0 && name[i - 1] != '/') i--;
    return memchr(name + i, '.', n - i) != NULL;
}

/* Check 6: a material names a program in quotes (the lexer cuts a bare name
 * at '/', '.' or '-'), and a mod program has no '.' in its last component
 * (the cooked-name builder strips from the last '.'). */
static void mb_rp_check_material(mb_rp *rp, const sh_mb_file *f)
{
    static const char *const keys[] = { "addProgram", "ambientProgram", "blendProgram", "depthFixupProgram",
                                        "fadePerturbProgram", "interactionProgram", "particleLightAtlasProgram",
                                        "shadowProgram", "stageProgram", "zprepassProgram", NULL };
    size_t len = 0, pos = 0;
    int heap = 0, strict = 1;
    unsigned char *t = mb_rp_bytes(rp, f, &len, &heap);
    mb_tok prev = { TK_END, NULL, 0 }, k;
    if (!t) return;
    for (;;) {
        k = mb_next_tok(t, len, &pos);
        if (k.kind == TK_END) break;
        if (prev.kind == TK_WORD && (k.kind == TK_WORD || k.kind == TK_STR)) {
            int i;
            for (i = 0; keys[i]; i++) if (mb_ieq_n(prev.p, prev.n, keys[i])) break;
            if (keys[i]) {
                size_t j;
                int bare_bad = 0;
                if (k.kind == TK_WORD)
                    for (j = 0; j < k.n; j++) if (strchr("/\\:.$-", k.p[j])) { bare_bad = 1; break; }
                if (bare_bad)
                    MB_RP_ERR(strict, "%s: %s %.*s must be quoted (the engine reads a bare program name only up to '/', '.' or '-')",
                              f->path, keys[i], (int)k.n, k.p);
                else if (k.n > 5 && mb_ieq_n(k.p, 5, "mods/") && mb_rp_last_has_dot(k.p, k.n))
                    MB_RP_ERR(strict, "%s: program %.*s has a '.' in its last component, which the engine's file names cut",
                              f->path, (int)k.n, k.p);
                prev.kind = TK_END;
                continue;
            }
        }
        prev = k;
    }
    mb_rp_release(t, heap);
}

static int mb_rp_relevant(const char *r)
{
    return mb_starts(r, "generated/renderprogs/") || mb_starts(r, "generated/spirv/") ||
           mb_starts(r, "generated/decls/renderprog/");
}

void mb_check_renderprogs(sh_mb_bundle *b, const wchar_t *root)
{
    mb_rp ctx, *rp = &ctx;
    size_t i, j, any = 0;
    char *program, mask[17], *stem;
    ctx.b = b;
    ctx.root = root;
    ctx.used = (unsigned char *)calloc(b->file_count ? b->file_count : 1, 1);
    if (!ctx.used) { mb_error(b, "out of memory"); return; }

    for (i = 0; i < b->file_count; i++) {
        const sh_mb_file *f = &b->files[i];
        if (!f->ptype || !f->pname || f->stock) continue;
        if ((f->is_decl || sh_mb_is_map_material_decl(f->request)) &&
            (!strcmp(f->ptype, "material") || !strcmp(f->ptype, "material2")))
            mb_rp_check_material(rp, f);
        if (mb_rp_relevant(f->request)) any = 1;
    }
    if (!any) { free(ctx.used); return; }

    /* Each program decl, its permutations and their files. A shadow replaces
     * a stock program, whose other files the game may still provide, so its
     * missing files only warn. */
    for (i = 0; i < b->file_count; i++) {
        const sh_mb_file *f = &b->files[i];
        int strict, perms = 0;
        if (!f->is_decl || !f->ptype || !f->pname || strcmp(f->ptype, "renderProg") != 0) continue;
        ctx.used[i] = 1;
        strict = !f->shadowed;
        if (f->shadowed)
            mb_warn(b, "%s replaces the built-in render program %s for every material that names it", f->path, f->pname);
        if (mb_rp_last_has_dot(f->pname, strlen(f->pname))) {
            MB_RP_ERR(1, "%s: program %s has a '.' in its last component, which the engine's file names cut",
                      f->path, f->pname);
            continue;
        }
        if (!(stem = sh_textf("generated/renderprogs/%s", f->pname))) { mb_error(b, "out of memory"); break; }
        mb_rp_unit(rp, f, stem, f->pname, strict);
        free(stem);
        for (j = 0; j < b->file_count; j++) {
            const sh_mb_file *p = &b->files[j];
            int same;
            program = NULL;
            same = sh_mb_rp_permutation(p->request, &program, mask) && strcmp(program, f->pname) == 0;
            free(program);
            if (!same) continue;
            ctx.used[j] = 1;
            perms++;
            if (!mb_rp_decl_ok(rp, p, strict)) continue;
            /* the stem is the request without ".decl" */
            if (!(stem = sh_textn(p->request, strlen(p->request) - 5))) { mb_error(b, "out of memory"); break; }
            mb_rp_unit(rp, p, stem, p->request, strict);
            free(stem);
        }
        if (!perms)
            MB_RP_ERR(strict, "%s ships no permutation decl (generated/renderprogs/permutations/%s_<16 hex digits>.decl): "
                      "on GPUs with the AMD shader extensions the program binds no shaders",
                      f->path, f->pname);
    }

    /* Render-program files no program of the bundle reads. */
    for (i = 0; i < b->file_count; i++) {
        const sh_mb_file *f = &b->files[i];
        const char *r = f->request;
        if (ctx.used[i] || !f->ptype) continue;
        if (mb_starts(r, "generated/renderprogs/permutations/") && mb_ends(r, ".decl")) {
            program = NULL;
            if (sh_mb_rp_permutation(r, &program, mask))
                MB_RP_ERR(1, "%s is a permutation of %s, which this mod does not include; add the program's decl or delete the permutation", f->path, program);
            else if (!program)
                MB_RP_ERR(1, "%s: a permutation decl is named <program>_<16 hex digits>.decl", f->path);
            free(program);
        } else if (mb_starts(r, "generated/renderprogs/") && mb_ends(r, ".bin")) {
            MB_RP_ERR(1, "%s: no render program of this mod reads it; add its decl or delete the file", f->path);
        } else if (mb_starts(r, "generated/spirv/")) {
            mb_rp_check_spirv(rp, f, NULL, 0, 1);
            mb_warn(b, "%s: no render program of this mod uses it; it can be deleted", f->path);
        }
    }
    free(ctx.used);
}

/* ------------------------------------------------------ classification ---- */

static size_t mb_text_end(const unsigned char *t, size_t n)
{
    while (n && (t[n - 1] == '\n' || t[n - 1] == '\r')) n--;
    return n;
}

int sh_mb_text_same(const unsigned char *a, size_t an, const unsigned char *b, size_t bn)
{
    size_t i = 0, j = 0;
    if (!a || !b) return 0;
    an = mb_text_end(a, an);
    bn = mb_text_end(b, bn);
    for (;;) {
        if (i + 1 < an && a[i] == '\r' && a[i + 1] == '\n') i++;
        if (j + 1 < bn && b[j] == '\r' && b[j + 1] == '\n') j++;
        if (i == an || j == bn) return i == an && j == bn;
        if (a[i] != b[j]) return 0;
        i++;
        j++;
    }
}

/* Decl-grammar text: a decl under generated/decls/, a snapModule decl, a raw .decl-suffixed map material,
 * or a render program's permutation decl (generated/renderprogs/permutations/<program>_<mask>.decl), which
 * the engine parses like its program's decl. Its identity is its text and a copy at a game name is never a binary. */
int mb_decl_text(const sh_mb_file *f)
{
    return f->is_decl || f->is_module || sh_mb_is_map_material_decl(f->request) ||
           sh_mb_rp_permutation(f->request, NULL, NULL);
}

/* A decl-grammar copy at a game name whose text is the game's but for line ends (an export that turned CRLF
 * into LF) is the game's file: a pointer recording the game's bytes, served from the player's disk. Anything
 * else (an edited copy, or a name the game does not hold) stays as it is. */
void mb_text_pointer(sh_mb_bundle *b, sh_mb_file *f, const wchar_t *root)
{
    char sha[SH_MB_HASH_HEX + 1];
    unsigned long long size = 0;
    unsigned char *game = NULL, *copy;
    size_t glen = 0, clen = 0;
    wchar_t *full;
    if (sh_mb_stock_identify(f->request, sha, &size) != SH_MB_STOCK_OK) return;
    if (sh_mb_stock_read(f->request, sha, &game, &glen, f->path, NULL) != SH_MB_STOCK_OK) return;
    full = sh_mb_payload_wpath(root, f->path);
    copy = full ? mb_read_wfile(full, MB_ANY_SIZE, &clen) : NULL;
    free(full);
    if (!copy || !sh_mb_text_same(game, glen, copy, clen))
        copy = mb_engine_text(b, copy, &clen);
    if (copy && sh_mb_text_same(game, glen, copy, clen)) {
        char *source = mb_strdup(f->request);
        if (!source) {
            mb_error(b, "out of memory");
        } else {
            f->stock = 1;
            f->stock_source = source;
            memcpy(f->blob, sha, sizeof sha);
            f->size = size;
        }
    }
    free(copy);
    HeapFree(GetProcessHeap(), 0, game);
}

/* Whether f's name is under the mod's own namespace: 1 yes; 0 no, with the rule it misses in `why`. A decl
 * is named mods/<salt>/...; a skins decl by the mesh it skins and a raw file by its path, either containing
 * /mods/<salt>/ or the engine's '_' spelling of it; a module lives in maps/modules/mods/<salt>/; a bank's
 * stem starts with the key. Pure: the sub-rules of a name under it are the caller's. */
int mb_ns_test(const sh_mb_bundle *b, const sh_mb_file *f, char **why)
{
    char ns_decl[SH_MB_ID_MAX + 8], ns_raw[SH_MB_ID_MAX + 8];
    char *slashed;
    int under;
    _snprintf_s(ns_decl, sizeof ns_decl, _TRUNCATE, "mods/%s/", b->id);
    _snprintf_s(ns_raw, sizeof ns_raw, _TRUNCATE, "/mods/%s/", b->id);
    if (f->is_module) {
        char mod_ns[SH_MB_ID_MAX + 32];
        _snprintf_s(mod_ns, sizeof mod_ns, _TRUNCATE, "maps/modules/mods/%s/", b->id);
        if (mb_starts(f->request, mod_ns)) return 1;
        return mb_cause(why, "a snapModule decl must be maps/modules/mods/<this folder's name>/<name>.decl");
    }
    if (f->is_decl && f->ptype && _stricmp(f->ptype, "skins") == 0) {
        char *p;
        if (!(slashed = sh_textf("/%s", f->pname ? f->pname : ""))) return mb_cause(why, "out of memory");
        for (p = slashed; *p; p++) *p = (char)tolower((unsigned char)*p);
        under = strstr(slashed, ns_raw) != NULL;
        free(slashed);
        if (under) return 1;
        return mb_cause(why, "skins decl %s does not name a mesh under /mods/<this folder's name>/", f->pname ? f->pname : "");
    }
    if (f->is_decl) {
        if (f->pname && mb_starts(f->pname, ns_decl)) return 1;
        return mb_cause(why, "decl %s %s is outside mods/<this folder's name>/", f->ptype ? f->ptype : "", f->pname ? f->pname : "");
    }
    if (mb_ends(f->request, ".bnk")) {
        return sh_mb_bank_rule(f->request, b->id, why);
    }
    if (!(slashed = sh_textf("/%s", f->request))) return mb_cause(why, "out of memory");
    under = strstr(slashed, ns_raw) != NULL;
    free(slashed);
    if (under) return 1;
    return mb_cause(why, "it is not under a mods folder named like this mod folder");
}

/* SH_MB_CLASS_* of one file of a built or loaded bundle. */
int mb_class_of(const sh_mb_bundle *b, const sh_mb_file *f)
{
    int restore = f->stock && f->stock_source && sh_mb_stock_restore(f->request, f->stock_source);
    int in_ns = !restore && mb_ns_test(b, f, NULL);
    /* An editor type outside the key is a local tweak; under the key it is a
     * Toybox row the mod adds and travels with it */
    if (sh_mb_editor_time(f->request) && !in_ns) return SH_MB_CLASS_EDITOR;
    if (restore) return SH_MB_CLASS_SURFACE;
    if (in_ns) return f->stock ? SH_MB_CLASS_BORROW : SH_MB_CLASS_ADD;
    return SH_MB_CLASS_REPLACE;
}

void mb_classify_all(sh_mb_bundle *b)
{
    size_t i;
    memset(&b->classes, 0, sizeof b->classes);
    for (i = 0; i < b->file_count; i++) {
        sh_mb_file *f = &b->files[i];
        f->edited = 0;
        f->cls = mb_class_of(b, f);
        switch (f->cls) {
        case SH_MB_CLASS_ADD: b->classes.adds++; break;
        case SH_MB_CLASS_BORROW: b->classes.borrows++; break;
        case SH_MB_CLASS_REPLACE: b->classes.replaces++; break;
        case SH_MB_CLASS_EDITOR: b->classes.editor++; break;
        case SH_MB_CLASS_SURFACE: b->classes.surfaces++; break;
        default: break;
        }
    }
}

/* The canonical shadows of a bundle that is not grandfathered: every file
 * the classification put at a game name outside the namespace. */
void mb_derive_shadows(sh_mb_bundle *b)
{
    size_t i, n = 0;
    for (i = 0; i < b->shadow_count; i++) free(b->shadows[i]);
    free(b->shadows);
    b->shadows = NULL;
    b->shadow_count = 0;
    for (i = 0; i < b->file_count; i++) if (b->files[i].shadowed) n++;
    if (!n) return;
    b->shadows = (char **)calloc(n, sizeof(char *));
    if (!b->shadows) { mb_error(b, "out of memory"); return; }
    for (i = 0; i < b->file_count; i++) {
        if (!b->files[i].shadowed) continue;
        b->shadows[b->shadow_count] = mb_strdup(b->files[i].request);
        if (!b->shadows[b->shadow_count]) { mb_error(b, "out of memory"); return; }
        b->shadow_count++;
    }
    qsort(b->shadows, b->shadow_count, sizeof(char *), mb_str_cmp);
}

static int mb_cstr_cmp(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }

static sh_mb_bank_need_fn volatile g_bank_need;
void sh_mb_set_bank_need(sh_mb_bank_need_fn fn) { InterlockedExchangePointer((void *volatile *)&g_bank_need, (void *)fn); }

/* registries "banks": the stock banks the mod's sound decls need loaded on
 * demand (each once, byte order), with one note per bank naming the first
 * decl that needs it. */
static void mb_registry_banks(sh_mb_bundle *b, mb_buf *o, int *first)
{
    /* As many banks as the mod's sounds need, with no count of its own. */
    sh_mb_bank_need_fn need = g_bank_need;
    char (*banks)[80] = NULL, **ord = NULL;
    const char **why = NULL;
    size_t i, n = 0, k, cap = 0;
    if (!need) return;
    /* A sound is its decl's name: one of the mod's own (whose event carries the namespace, so it is the mod's
     * bank's), or one of DOOM's a text names, such as a stock event's own name (every event is a sound decl). */
    for (i = 0; i < b->file_count; i++) {
        const sh_mb_file *f = &b->files[i];
        size_t q;
        for (q = 0; q <= f->event_count; q++) {
            char bank[80];
            const char *name = q < f->event_count ? f->events[q] : f->pname;
            const char *type = q < f->event_count ? "sound" : f->ptype;
            if (!type || !name || _stricmp(type, "sound") != 0) continue;
            if (!need(name, bank, sizeof bank) || !bank[0]) continue;
            for (k = 0; k < n && strcmp(banks[k], bank); k++) {}
            if (k < n) continue;
            if (n == cap) {
                size_t next = cap ? cap * 2 : 16;
                char (*nb)[80] = (char (*)[80])realloc(banks, next * sizeof *banks);
                const char **nw = nb ? (const char **)realloc((void *)why, next * sizeof *why) : NULL;
                if (nb) banks = nb;
                if (!nb || !nw) { mb_error(b, "out of memory listing the game's sound banks the mod needs"); free(banks); free((void *)why); return; }
                why = nw;
                cap = next;
            }
            strcpy_s(banks[n], sizeof banks[n], bank);
            why[n] = name;
            n++;
        }
    }
    if (!n || !(ord = (char **)malloc(n * sizeof *ord))) {
        if (n) mb_error(b, "out of memory listing the game's sound banks the mod needs");
        free(banks);
        free((void *)why);
        return;
    }
    for (i = 0; i < n; i++) {
        ord[i] = banks[i];
        mb_note(b, "sound %s plays a game event only %s holds, a bank SnapMap skips; it is loaded once per session "
                "for a map that declares this mod", why[i], banks[i]);
    }
    qsort(ord, n, sizeof ord[0], mb_cstr_cmp);
    mb_puts(o, *first ? "\"banks\":[" : ",\"banks\":[");
    for (i = 0; i < n; i++) {
        if (i) mb_put(o, ",", 1);
        mb_put_jcstr(o, ord[i]);
    }
    mb_put(o, "]", 1);
    *first = 0;
    free(ord);
    free(banks);
    free((void *)why);
}

/* The product block's "registries" object: what the
 * product will generate from this bundle when a map declares it. Keys in
 * byte order; members only when not empty. */
/* A strings key is `<salt>_<name>`: the salt, an underscore, and a name of letters, digits and underscores.
 * No '/': the engine's string ids are only exercised with [a-z0-9_]. Keys compare without case. */
static int mb_string_key_ok(const char *key, const char *salt)
{
    size_t n = strlen(salt), i;
    if (!n || _strnicmp(key, salt, n) != 0 || key[n] != '_' || !key[n + 1]) return 0;
    for (i = n + 1; key[i]; i++)
        if (!((key[i] >= 'a' && key[i] <= 'z') || (key[i] >= 'A' && key[i] <= 'Z') ||
              (key[i] >= '0' && key[i] <= '9') || key[i] == '_')) return 0;
    return 1;
}

typedef struct mb_ce_ctx { sh_mb_bundle *b; const wchar_t *root; } mb_ce_ctx;

static int mb_ce_name_same(const char *a, const char *b)
{
    for (; *a && *b; ++a, ++b) {
        char x = *a == '\\' ? '/' : (char)tolower((unsigned char)*a);
        char y = *b == '\\' ? '/' : (char)tolower((unsigned char)*b);
        if (x != y) return 0;
    }
    return !*a && !*b;
}

/* The text of the mod's own md6Def `name`, read from its folder (clip events' build check). */
static int mb_ce_text(void *context, const char *name, char **text, size_t *len)
{
    mb_ce_ctx *c = (mb_ce_ctx *)context;
    size_t i;
    *text = NULL;
    *len = 0;
    for (i = 0; i < c->b->file_count; i++) {
        const sh_mb_file *f = &c->b->files[i];
        wchar_t *path;
        unsigned char *data;
        if (!f->ptype || !f->pname || _stricmp(f->ptype, "md6Def") != 0 || !mb_ce_name_same(f->pname, name)) continue;
        if (f->absent || !c->root) return 0;
        path = sh_mb_payload_wpath(c->root, f->path);
        data = path ? mb_read_wfile(path, MB_ANY_SIZE, len) : NULL;
        free(path);
        data = mb_engine_text(c->b, data, len);
        if (!data) return -1;
        *text = (char *)data;
        return 1;
    }
    return 0;
}

/* 1 when the author's "animation_events" lists the md6Def `name`. */
int mb_ce_listed(const sh_mb_bundle *b, const char *name)
{
    mpj *extra = name && b->extra ? mb_json_parse(b->extra, strlen(b->extra), NULL) : NULL;
    const mpj *list = extra ? mpj_get(extra, "animation_events") : NULL;
    int i, found = 0;
    for (i = 0; list && list->type == MPJ_ARR && i < list->n && !found; i++)
        found = list->items[i] && list->items[i]->type == MPJ_STR && mb_ce_name_same(list->items[i]->text, name);
    mpj_free(extra);
    return found;
}

static void mb_ce_warn(void *context, const char *line)
{
    mb_warn((sh_mb_bundle *)context, "%s", line);
}

/* registries "clipEvents": the author's "animation_events" checked and recorded (clip_events.h). A value that is
 * not a list, or an entry that is not a name, is left out with a warning, never failing the build. */
static void mb_registry_clip_events(sh_mb_bundle *b, const wchar_t *root, const mpj *extra, mb_buf *o, int *first)
{
    const mpj *list = extra ? mpj_get(extra, "animation_events") : NULL;
    const char **names;
    char *json;
    int i, n = 0, oom = 0;
    mb_ce_ctx c;
    if (!list) return;
    if (list->type != MPJ_ARR) {
        mb_warn(b, "mod.json \"animation_events\" is not a list, so it was ignored. Write it as a list of this mod's md6Def "
                "names, like \"animation_events\": [\"mods/<folder name>/<path>.md6\"].");
        return;
    }
    if (!list->n) return;
    names = (const char **)calloc((size_t)list->n, sizeof *names);
    if (!names) { mb_error(b, "out of memory"); return; }
    for (i = 0; i < list->n; i++) {
        const mpj *e = list->items[i];
        if (!e || e->type != MPJ_STR || !e->len || strlen(e->text) != e->len || strchr(e->text, '"') || strchr(e->text, '\\')) {
            mb_warn(b, "mod.json \"animation_events\" entry %zu is not an md6Def name, so it was ignored. Write each entry "
                    "as a name in quotes, like \"mods/<folder name>/<path>.md6\".", (size_t)i + 1);
            continue;
        }
        names[n++] = e->text;
    }
    c.b = b;
    c.root = root;
    json = n ? sh_ce_build_registry(b->id, names, n, mb_ce_text, &c, mb_ce_warn, b, &oom) : NULL;
    free((void *)names);
    if (oom) { free(json); mb_error(b, "out of memory"); return; }
    if (!json) return;
    mb_puts(o, *first ? "\"clipEvents\":" : ",\"clipEvents\":");
    mb_puts(o, json);
    *first = 0;
    free(json);
}

/* registries "attachmentTags": the author's "attachment_tags" checked and recorded (attach_tags.h), as the
 * "animation_events" are above: a value that is not a list, or an entry that is not a name, is left out with a
 * warning, never failing the build. */
static void mb_registry_attach_tags(sh_mb_bundle *b, const wchar_t *root, const mpj *extra, mb_buf *o, int *first)
{
    const mpj *list = extra ? mpj_get(extra, "attachment_tags") : NULL;
    const char **names;
    char *json;
    int i, n = 0, oom = 0;
    mb_ce_ctx c;
    if (!list) return;
    if (list->type != MPJ_ARR) {
        mb_warn(b, "mod.json \"attachment_tags\" is not a list, so it was ignored. Write it as a list of this mod's "
                "md6Def names, like \"attachment_tags\": [\"mods/<folder name>/<path>.md6\"].");
        return;
    }
    if (!list->n) return;
    names = (const char **)calloc((size_t)list->n, sizeof *names);
    if (!names) { mb_error(b, "out of memory"); return; }
    for (i = 0; i < list->n; i++) {
        const mpj *e = list->items[i];
        if (!e || e->type != MPJ_STR || !e->len || strlen(e->text) != e->len || strchr(e->text, '"') || strchr(e->text, '\\')) {
            mb_warn(b, "mod.json \"attachment_tags\" entry %zu is not an md6Def name, so it was ignored. Write each "
                    "entry as a name in quotes, like \"mods/<folder name>/<path>.md6\".", (size_t)i + 1);
            continue;
        }
        names[n++] = e->text;
    }
    c.b = b;
    c.root = root;
    json = n ? sh_at_build_registry(b->id, names, n, mb_ce_text, &c, mb_ce_warn, b, &oom) : NULL;
    free((void *)names);
    if (oom) { free(json); mb_error(b, "out of memory"); return; }
    if (!json) return;
    mb_puts(o, *first ? "\"attachmentTags\":" : ",\"attachmentTags\":");
    mb_puts(o, json);
    *first = 0;
    free(json);
}

/* The text of one hands_subweb fragment listed by author path (or engine request path). */
static int mb_hs_read(void *context, const char *author_path, char **text, size_t *len, char **request)
{
    mb_ce_ctx *c = (mb_ce_ctx *)context;
    size_t i;
    *text = NULL;
    *len = 0;
    if (request) *request = NULL;
    for (i = 0; i < c->b->file_count; i++) {
        const sh_mb_file *f = &c->b->files[i];
        wchar_t *wpath;
        unsigned char *data;
        if (!f->path || !f->request) continue;
        if (!mb_ce_name_same(f->path, author_path) && !mb_ce_name_same(f->request, author_path)) continue;
        if (f->absent || !c->root) return 0;
        wpath = sh_mb_payload_wpath(c->root, f->path);
        data = wpath ? mb_read_wfile(wpath, MB_ANY_SIZE, len) : NULL;
        free(wpath);
        data = mb_engine_text(c->b, data, len);
        if (!data) return -1;
        *text = (char *)data;
        if (request) *request = sh_text(f->request);
        return 1;
    }
    return 0;
}

/* Link each weapon decl that names one of this mod's hands_subweb subWebs to that fragment file
 * as a handsSubweb need so unit closures and Play views keep the fragment and its animations. */
static void mb_link_hands_subwebs(sh_mb_bundle *b, const wchar_t *root, const char *hs_json)
{
    mpj *arr = mb_json_parse(hs_json, strlen(hs_json), NULL);
    typedef struct { const char *subweb; const char *req; } hs_pair;
    hs_pair *pairs = NULL;
    size_t np = 0, cp = 0, i, k;
    int ai, aj;
    if (!arr || arr->type != MPJ_ARR) { mpj_free(arr); return; }
    for (ai = 0; ai < arr->n; ai++) {
        const mpj *ent = arr->items[ai];
        const mpj *req = ent && ent->type == MPJ_OBJ ? mpj_get(ent, "request") : NULL;
        const mpj *sws = ent && ent->type == MPJ_OBJ ? mpj_get(ent, "subwebs") : NULL;
        if (!req || req->type != MPJ_STR || !req->text || !req->text[0] || !sws || sws->type != MPJ_ARR) continue;
        for (aj = 0; aj < sws->n; aj++) {
            const mpj *sw = sws->items[aj];
            if (!sw || sw->type != MPJ_STR || !sw->text || !sw->text[0]) continue;
            if (np == cp) {
                size_t nc = cp ? cp * 2 : 8;
                hs_pair *g = (hs_pair *)realloc(pairs, nc * sizeof *g);
                if (!g) { free(pairs); mpj_free(arr); mb_error(b, "out of memory"); return; }
                pairs = g; cp = nc;
            }
            pairs[np].subweb = sw->text;
            pairs[np].req = req->text;
            np++;
        }
    }
    if (!np) { free(pairs); mpj_free(arr); return; }
    for (i = 0; i < b->file_count; i++) {
        sh_mb_file *f = &b->files[i];
        wchar_t *full;
        size_t len = 0;
        unsigned char *text;
        int added = 0;
        if (!f->is_decl || f->stock || !f->ptype || _stricmp(f->ptype, "weapon") != 0) continue;
        full = sh_mb_payload_wpath(root, f->path);
        if (!full) { mb_error(b, "out of memory"); break; }
        text = mb_read_wfile(full, MB_ANY_SIZE, &len);
        free(full);
        if (!text) continue;
        for (k = 0; k < np; k++) {
            size_t sl = strlen(pairs[k].subweb);
            const char *p = (const char *)text, *end = (const char *)text + len;
            int found = 0;
            while (p < end) {
                const char *q = (const char *)memchr(p, '"', (size_t)(end - p));
                if (!q || (size_t)(end - q) < sl + 2) break;
                if (q[sl + 1] == '"' && _strnicmp(q + 1, pairs[k].subweb, sl) == 0) { found = 1; break; }
                p = q + 1;
            }
            if (found) {
                if (!mb_add_need(f, "handsSubweb", pairs[k].req, strlen(pairs[k].req))) mb_error(b, "out of memory");
                else added = 1;
            }
        }
        if (added) qsort(f->needs, f->need_count, sizeof(sh_mb_need), mb_need_cmp);
        free(text);
    }
    free(pairs);
    mpj_free(arr);
}

/* registries "handsSubwebs": the author's "hands_subwebs" checked and recorded (hands_subweb.h).
 * In a unit composition (b->from_unit) whose legacy unit manifests lacked mod.hands_subwebs, recover any carried
 * handsSubweb fragments (sorted by f->path) so already-published maps compose without republishing. */
static void mb_registry_hands_subwebs(sh_mb_bundle *b, const wchar_t *root, const mpj *extra, mb_buf *o, int *first)
{
    const mpj *list = extra ? mpj_get(extra, "hands_subwebs") : NULL;
    const char **paths = NULL;
    char *json;
    int i, n = 0, oom = 0;
    size_t fi;
    mb_ce_ctx c;
    if (!list && !b->from_unit) return;
    if (list) {
        if (list->type != MPJ_ARR) {
            mb_warn(b, "mod.json \"hands_subwebs\" is not a list, so it was ignored. Write it as a list of relative "
                    "paths inside this mod, like \"hands_subwebs\": [\"decls/hands_subweb/example.decl\"].");
            return;
        }
        if (!list->n) return;
        paths = (const char **)calloc((size_t)list->n, sizeof *paths);
        if (!paths) { mb_error(b, "out of memory"); return; }
        for (i = 0; i < list->n; i++) {
            const mpj *e = list->items[i];
            if (!e || e->type != MPJ_STR || !e->len || strlen(e->text) != e->len || strchr(e->text, '"')) {
                mb_warn(b, "mod.json \"hands_subwebs\" entry %zu is not a path string, so it was ignored.", (size_t)i + 1);
                continue;
            }
            paths[n++] = e->text;
        }
    } else {
        size_t count = 0;
        for (fi = 0; fi < b->file_count; fi++) {
            const sh_mb_file *f = &b->files[fi];
            if (!f->stock && !f->absent && f->path && f->ptype && !strcmp(f->ptype, "handsSubweb")) count++;
        }
        if (!count) return;
        if (count > (size_t)INT_MAX || !(paths = (const char **)calloc(count, sizeof *paths))) {
            mb_error(b, "out of memory");
            return;
        }
        for (fi = 0; fi < b->file_count; fi++) {
            const sh_mb_file *f = &b->files[fi];
            if (!f->stock && !f->absent && f->path && f->ptype && !strcmp(f->ptype, "handsSubweb"))
                paths[n++] = f->path;
        }
    }
    c.b = b;
    c.root = root;
    json = n ? sh_hs_build_registry(b->id, paths, n, mb_hs_read, &c, mb_ce_warn, b, &oom) : NULL;
    free((void *)paths);
    if (oom) { free(json); mb_error(b, "out of memory"); return; }
    if (!json) return;
    mb_link_hands_subwebs(b, root, json);
    mb_puts(o, *first ? "\"" SH_HS_REGISTRY_KEY "\":" : ",\"" SH_HS_REGISTRY_KEY "\":");
    mb_puts(o, json);
    *first = 0;
    free(json);
}

#include "modbundle_weapon_links.inc"

void mb_registries(sh_mb_bundle *b, const wchar_t *root)
{
    mb_buf o = {0};
    size_t i;
    int any, first = 1;
    mpj *extra = NULL;
    const mpj *strings = NULL;
    if (b->extra) extra = mb_json_parse(b->extra, strlen(b->extra), NULL);
    else extra = mpj_new(MPJ_OBJ);
    if (!extra) { mb_error(b, "out of memory"); return; }
    mb_weapon_links(b, root, extra);
    mb_put(&o, "{", 1);
    mb_registry_attach_tags(b, root, extra, &o, &first);   /* "attachmentTags" sorts first */
    mb_registry_banks(b, &o, &first);   /* then "banks" */
    mb_registry_clip_events(b, root, extra, &o, &first);   /* then "clipEvents" */
    for (i = 0, any = 0; i < b->file_count; i++) {
        const sh_mb_file *f = &b->files[i];
        if (!f->ptype || !f->pname || _stricmp(f->ptype, "snapAIEncounter") != 0) continue;
        mb_puts(&o, any ? "," : first ? "\"conductor\":[" : ",\"conductor\":[");
        mb_put_jcstr(&o, f->pname);
        any = 1;
    }
    if (any) { mb_put(&o, "]", 1); first = 0; }
    mb_registry_hands_subwebs(b, root, extra, &o, &first); /* then "handsSubwebs" */
    strings = extra ? mpj_get(extra, "strings") : NULL;
    if (strings && strings->type == MPJ_OBJ && strings->n) {
        /* A key the game or the product defines, of any prefix ("#swf_..." whole, "#str_<name>" as <name>), is an
         * edit of that string ("stringEdits"); every other key is the mod's own, named under its salt ("strings"). */
        char **keys = (char **)calloc((size_t)strings->n, sizeof(char *)), **edits = (char **)calloc((size_t)strings->n, sizeof(char *));
        size_t n = 0, ne = 0;
        int ei;
        for (ei = 0; keys && edits && ei < strings->n; ei++) {
            char *k = mb_strndup(strings->keys[ei], strings->klens[ei]);
            if (!k) continue;
            if (sh_strkey_is_edit(k, strlen(k))) edits[ne++] = k;
            else keys[n++] = k;
        }
        if (edits && ne) {
            qsort(edits, ne, sizeof(char *), mb_cstr_cmp);
            mb_puts(&o, first ? "\"stringEdits\":[" : ",\"stringEdits\":[");
            for (i = 0; i < ne; i++) {
                if (i) mb_put(&o, ",", 1);
                mb_put_jcstr(&o, edits[i]);
            }
            mb_put(&o, "]", 1);
            first = 0;
            mb_note(b, "changes the text of %zu string%s the game or Snapmap+ defines: they apply %s", ne,
                    ne == 1 ? "" : "s", "where this mod's other edits apply");
        }
        if (keys && n) {
            qsort(keys, n, sizeof(char *), mb_cstr_cmp);
            mb_puts(&o, first ? "\"strings\":[" : ",\"strings\":[");
            for (i = 0; i < n; i++) {
                if (i) mb_put(&o, ",", 1);
                mb_put_jcstr(&o, keys[i]);
                if (!mb_string_key_ok(keys[i], b->id)) {
                    size_t sl = strlen(b->id);
                    if (!_strnicmp(keys[i], b->id, sl) && keys[i][sl] == '_' && keys[i][sl + 1])
                        mb_error(b, "the strings key %s is not one of the game's, so it is this mod's own, and a mod's "
                                 "own key holds only letters, digits and '_'; rename it (to change one of the game's "
                                 "strings, write its key exactly: #str_..., #swf_...)", keys[i] + sl + 1);
                    else
                        mb_error(b, "mod.json strings key %s does not start with %s_; press Refresh and Snapmap+ "
                                 "names it so (a key the game already defines changes that game string instead)",
                                 keys[i], b->id);
                }
            }
            mb_put(&o, "]", 1);
        }
        for (i = 0; keys && i < n; i++) free(keys[i]);
        for (i = 0; edits && i < ne; i++) free(edits[i]);
        free(keys);
        free(edits);
    }
    mpj_free(extra);
    mb_put(&o, "}", 1);
    free(b->registries);
    b->registries = o.oom ? NULL : o.p;
    if (o.oom) { free(o.p); mb_error(b, "out of memory"); }
}

static void mb_counts_cb(void *context, const char *file, const sh_dt_counts *counts)
{
    (void)file;
    *(sh_dt_counts *)context = *counts;
}

/* The wide path of a file under the folder. */
wchar_t *mb_file_wpath(const wchar_t *root, const char *path)
{
    wchar_t *w, *full, *q;
    int wn = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    if (wn <= 0 || !(w = (wchar_t *)malloc(sizeof(wchar_t) * (size_t)wn))) return NULL;
    MultiByteToWideChar(CP_UTF8, 0, path, -1, w, wn);
    for (q = w; *q; q++) if (*q == L'/') *q = L'\\';
    full = mb_wjoin(root, w);
    free(w);
    return full;
}


static int compiled_font(const char *rel)
{
    return (mb_starts(rel, "materials/__sh_fonts/") && mb_ends(rel, ".decl")) ||
           (mb_starts(rel, "images/__sh_fonts/") && mb_ends(rel, ".bimage"));
}

static int compiled_room(const char *rel)
{
    return mb_starts(rel, "map-modules/") || mb_starts(rel, "decls/snapmoduleinfo/");
}

/* A generated declaration travels under its normal author path in a unit.
 * The loose file always wins, including when a release is materialized. */
static int mb_compiled_decl(const char *rel)
{
    return mb_ends(rel, ".decl") &&
           (mb_starts(rel, "decls/snapeditorentitydef/") || mb_starts(rel, "decls/snapaiencounter/") ||
            mb_starts(rel, "entities/_encounter/") || mb_starts(rel, "decls/entitydamage/_enemy/") ||
            mb_starts(rel, "decls/targeting/_enemy/") || mb_starts(rel, "meshes/_enemy/") ||
            mb_starts(rel, "meshes/_rig/") || mb_starts(rel, "decls/hands_subweb/_rig/"));
}

/* Compiled rows use a stable file per author ID across rebuilds. */
wchar_t *mb_compiled_path(const wchar_t *root, const char *rel, int create)
{
    wchar_t *manifest, *leaf, *path;
    char digest[65];
    DWORD attrs;
    if (!compiled_room(rel) && !compiled_font(rel) && !mb_compiled_decl(rel)) return NULL;
    manifest = mb_manifest_path(root, create);
    if (!manifest) return NULL;
    leaf = wcsrchr(manifest, L'\\');
    *leaf = 0;
    sh_mb_sha256_hex(rel, strlen(rel), digest);
    path = compiled_room(rel) ? sh_wtextf(L"%s\\module-%hs%hs", manifest, digest, strrchr(rel, '.')) :
           compiled_font(rel) ? sh_wtextf(L"%s\\font-%hs%hs", manifest, digest, strrchr(rel, '.')) :
           mb_starts(rel, "decls/snapeditorentitydef/") ? sh_wtextf(L"%s\\tile-%hs.decl", manifest, digest) :
                                sh_wtextf(L"%s\\decl-%hs.decl", manifest, digest);
    free(manifest);
    attrs = path ? GetFileAttributesW(path) : INVALID_FILE_ATTRIBUTES;
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))) {
        free(path); return NULL;
    }
    return path;
}

/* Where the build keeps the line a speech decl speaks, served as the mod's file `rel` (audio/<name>.wav):
 * <folder>\.build\speech\<SHA-256 of rel>.wav. `create` makes the folders. */
wchar_t *mb_speech_path(const wchar_t *root, const char *rel, int create)
{
    wchar_t *manifest = mb_manifest_path(root, create), *leaf, *dir, *path = NULL;
    char digest[65];
    if (!manifest) return NULL;
    leaf = wcsrchr(manifest, L'\\');
    *leaf = 0;
    dir = sh_wtextf(L"%s\\speech", manifest);
    free(manifest);
    if (dir && (!create || CreateDirectoryW(dir, NULL) || GetLastError() == ERROR_ALREADY_EXISTS)) {
        sh_mb_sha256_hex(rel, strlen(rel), digest);
        path = sh_wtextf(L"%s\\%hs.wav", dir, digest);
    }
    free(dir);
    return path;
}

wchar_t *sh_mb_payload_wpath(const wchar_t *root, const char *rel)
{
    wchar_t *plain = mb_file_wpath(root, rel), *compiled;
    int alias = mb_starts(rel, "native/") && sh_mb_editor_time(rel + 7);
    int decl = mb_compiled_decl(rel);
    int spoken = mb_starts(rel, "audio/") && mb_ends(rel, ".wav");
    int room = compiled_room(rel);
    int lowered = 0;
    if (plain && room && mb_ends(rel, ".decl") && mb_starts(rel,"map-modules/")) {
        char kind[32];
        size_t n = 0;
        char *text = (char *)mb_read_wfile(plain, 64u<<20, &n);
        lowered = text && sdk_first_type(text,n,kind,sizeof kind) && !strcmp(kind,"module");
        free(text);
    }
    if (plain && (decl || alias || spoken || compiled_font(rel) || room) &&
        (lowered || GetFileAttributesW(plain) == INVALID_FILE_ATTRIBUTES)) {
        if (alias) {
            char *aliased = sh_textf("editor/%s", rel);
            compiled = aliased ? mb_file_wpath(root, aliased) : NULL;
            free(aliased);
        } else if (spoken) compiled = mb_speech_path(root, rel, 0);
        else compiled = mb_compiled_path(root, rel, 0);
        DWORD attr = compiled ? GetFileAttributesW(compiled) : INVALID_FILE_ATTRIBUTES;
        if (attr != INVALID_FILE_ATTRIBUTES && !(attr & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))) {
            free(plain); return compiled;
        }
        free(compiled);
    }
    return plain;
}

char *sh_mb_payload_path(const char *folder, const char *rel)
{
    wchar_t *root = folder ? sh_mb_wpath(folder) : NULL;
    wchar_t *path = root && rel ? sh_mb_payload_wpath(root, rel) : NULL;
    char *utf8 = sh_mb_utf8(path);
    free(root); free(path);
    return utf8;
}

/* Derived edits: every decl the mod carries at a game name with other bytes is an edited copy. Its
 * structural diff against the game's text of the same decl is recorded (b->edits); the product applies it
 * per map and never serves the copy. A copy or a game text outside the decl grammar is refused. */
/* The edited copies (sh_mb_file.edited): each REPLACE file the bundle's edits
 * name moves from classes.replaces to classes.edits. After mb_classify_all,
 * once the edits are derived (a build) or read (a load). */
static void mb_mark_edited_cb(void *context, const char *file, const sh_dt_counts *counts)
{
    sh_mb_bundle *b = (sh_mb_bundle *)context;
    size_t i;
    (void)counts;
    for (i = 0; file && i < b->file_count; i++) {
        sh_mb_file *f = &b->files[i];
        if (f->cls != SH_MB_CLASS_REPLACE || f->edited || _stricmp(f->request, file)) continue;
        f->edited = 1;
        if (b->classes.replaces) b->classes.replaces--;
        b->classes.edits++;
    }
}

void mb_mark_edited(sh_mb_bundle *b)
{
    if (b->edits) (void)sh_dt_edits_files(b->edits, strlen(b->edits), mb_mark_edited_cb, b);
}

/* The names of the bundle's own namespace that a file needs and nothing resolves (the build's own resolution). */

void mb_names_add(mb_names *s, const char *name)
{
    size_t i;
    char **g;
    for (i = 0; i < s->n; i++) if (!_stricmp(s->v[i], name)) return;
    if (!(g = (char **)realloc(s->v, (s->n + 1) * sizeof *g))) return;
    s->v = g;
    if ((s->v[s->n] = sh_text(name)) != NULL) s->n++;
}

void mb_names_free(mb_names *s)
{
    size_t i;
    for (i = 0; i < s->n; i++) free(s->v[i]);
    free(s->v);
    memset(s, 0, sizeof *s);
}

/* An edit's entry is kept unless it names a name of the bundle's own namespace that nothing resolves: a
 * unit, or a composition of units, carries the mod's edited copy of a DOOM decl whole, and its entries for
 * the mod's other objects would name what is not served. */
static int mb_edit_entry_keep(void *context, const char *entry)
{
    const mb_names *absent = (const mb_names *)context;
    return sh_dt_entry_kept(entry, (const char *const *)absent->v, absent->n);
}

void mb_derive_edits(sh_mb_bundle *b, const wchar_t *root, const mb_names *absent_own)
{
    mb_buf o = {0};
    size_t i;
    const char *unit_root = sh_mb_placeable(b) ? "support" : "map";
    free(b->edits);
    b->edits = NULL;
    b->edit_files = 0;
    free(b->scope_edits);
    b->scope_edits = NULL;
    b->scope_support = b->scope_rule = 0;
    for (i = 0; i < b->file_count; i++) {
        sh_mb_file *f = &b->files[i];
        unsigned char *copy = NULL, *stock = NULL;
        size_t clen = 0, slen = 0;
        unsigned long long size = 0;
        char sha[SH_MB_HASH_HEX + 1], cause[SH_DT_CAUSE_CAP];
        wchar_t *full;
        sh_dt_counts counts;
        char *json;
        free(f->edit);
        f->edit = NULL;
        if (f->shadowed && !f->stock && sh_mb_rp_permutation(f->request, NULL, NULL)) {
            /* modserve generates edited game files under generated/decls/
             * only (ms_registry_files): an edit here would build and never
             * apply. */
            mb_error(b, "%s edits the game's render-program permutation %s, which the product cannot generate per map "
                     "(it generates edited decls under generated/decls/ only, and a permutation is opened with its "
                     "program's cooked .bin and SPIR-V); delete your copy and the mod borrows the game's, or ship your "
                     "program whole under mods/%s/ (decl, .bin, SPIR-V and permutations) and point your material at it",
                     f->path, f->request, b->id);
            continue;
        }
        if (!f->shadowed || !f->is_decl || f->stock || f->is_module || sh_mb_editor_time(f->request)) continue;
        full = sh_mb_payload_wpath(root, f->path);
        copy = full ? mb_read_wfile(full, MB_ANY_SIZE, &clen) : NULL;
        free(full);
        copy = mb_engine_text(b, copy, &clen);
        if (!copy) { mb_error(b, "cannot read %s", f->path); continue; }
        if (sh_mb_stock_identify(f->request, sha, &size) != SH_MB_STOCK_OK ||
            sh_mb_stock_read(f->request, sha, &stock, &slen, f->path, NULL) != SH_MB_STOCK_OK) {
            mb_error(b, "%s: the game's %s cannot be read, so the edits this copy makes cannot be derived", f->path,
                     f->request);
            free(copy);
            continue;
        }
        json = sh_dt_diff(f->request, (const char *)stock, slen, (const char *)copy, clen, &counts, cause, sizeof cause);
        free(copy);

        if (!json) {
            HeapFree(GetProcessHeap(), 0, stock);
            if (!strncmp(cause, "the game's text", 15))
                mb_error(b, "%s: %s, so the edits this copy makes cannot be derived", f->path, cause);
            else
                mb_error(b, "%s does not parse as a decl (%s); the product derives the edits from the whole edited copy "
                         "of %s, so the copy must be a whole decl", f->path, cause, f->request);
            continue;
        }
        {
            int dropped = 0;
            char *kept = absent_own && absent_own->n
                             ? sh_dt_edits_keep(json, strlen(json), mb_edit_entry_keep, (void *)absent_own, &counts, &dropped)
                             : NULL;
            if (kept && dropped) {
                free(json);
                json = kept;
                mb_note(b, "edits %s: %d entr%s name%s objects of this mod it does not carry and %s left out", f->request,
                        dropped, dropped == 1 ? "y" : "ies", dropped == 1 ? "s" : "", dropped == 1 ? "is" : "are");
            } else free(kept);
        }
        {
            /* A placeable mod brings all its operations with its first placement. */
            char ns[SH_MB_ID_MAX + 16];
            sh_dt_scope scope;
            char *scoped;
            _snprintf_s(ns, sizeof ns, _TRUNCATE, "mods/%s/", b->id);
            scoped = sh_dt_classify(json, strlen(json), (const char *)stock, slen, ns, unit_root, &scope);
            if (!scoped) { mb_error(b, "out of memory"); sh_dt_scope_free(&scope); }
            else {
                free(json);
                json = scoped;
                b->scope_support += (unsigned)scope.support;
                b->scope_rule += (unsigned)scope.rule;
                if (scope.edits) {
                    char *all = b->scope_edits ? sh_textf("%s; %s: %s", b->scope_edits, f->request, scope.edits)
                                               : sh_textf("%s: %s", f->request, scope.edits);
                    if (all) { free(b->scope_edits); b->scope_edits = all; }
                }
                sh_dt_scope_free(&scope);
            }
        }
        HeapFree(GetProcessHeap(), 0, stock);
        f->edit = json;
        mb_put(&o, b->edit_files ? "," : "[", 1);
        mb_puts(&o, json);
        b->edit_files++;
    }
    if (b->edit_files) {
        mb_put(&o, "]", 1);
        if (o.oom) { free(o.p); mb_error(b, "out of memory"); }
        else b->edits = o.p;
    }
    mb_mark_edited(b);
}

/* The build's report lines about the files (sh_mb_bundle.notes). */
void mb_report(sh_mb_bundle *b)
{
    size_t i;
    unsigned declared = 0;
    for (i = 0; i < b->file_count; i++) {
        const sh_mb_file *f = &b->files[i];
        if (f->cls == SH_MB_CLASS_REPLACE && f->edit) {
            /* an edited copy: its diff is applied per map, the copy never served */
            sh_dt_counts c;
            int ops;
            size_t el = strlen(f->edit);
            char *arr = (char *)malloc(el + 3);
            memset(&c, 0, sizeof c);
            if (arr) {
                arr[0] = '[';
                memcpy(arr + 1, f->edit, el);
                arr[el + 1] = ']';
                arr[el + 2] = 0;
                (void)sh_dt_edits_files(arr, el + 2, mb_counts_cb, &c);
                free(arr);
            }
            ops = sh_dt_counts_total(&c);
            mb_note(b, "edits %s: %d operation%s (%d set, %d removed, %d list entr%s added, %d keyed, %d bag entr%s added, "
                    "%d entr%s removed); generated per map from the game's text, the copy is never served", f->request, ops,
                    ops == 1 ? "" : "s", c.set, c.remove, c.list, c.list == 1 ? "y" : "ies", c.keyed, c.bag,
                    c.bag == 1 ? "y" : "ies", c.drop, c.drop == 1 ? "y" : "ies");
            declared++;
        } else if (f->cls == SH_MB_CLASS_REPLACE) {
            mb_note(b, "replaces %s", f->request);
            mb_note(b, SH_MB_SCOPE_REPLACE_TEXT, f->path, f->request);
        }
    }
    if (b->scope_support)
        mb_note(b, SH_MB_SCOPE_SUPPORT_TEXT, b->scope_support, b->scope_support == 1 ? "" : "s");
    if (b->scope_rule)
        mb_note(b, SH_MB_SCOPE_RULE_TEXT, b->scope_rule, b->scope_rule == 1 ? "" : "s",
                b->scope_edits ? b->scope_edits : "");
    if (b->classes.surfaces) mb_note(b, "surfaces %u game file%s", b->classes.surfaces, b->classes.surfaces == 1 ? "" : "s");
    if (b->edit_files)
        mb_note(b, "edits %u game file%s: maps that declare this mod get the game's text with these edits", b->edit_files,
                b->edit_files == 1 ? "" : "s");
    (void)declared;
}

/* -------------------------------------------- campaign-only closure ---- */
/* SnapMap's session loads snap_gameresources, never the campaign's gameresources, so a served decl naming
 * content only the campaign archive holds leaves a hole the engine logs. Every such name becomes a pointer
 * at the game's own path (served from the player's disk, never carried), and a decl brought along is scanned
 * for its own needs in turn. A movie brings its atlas (generated/swf/<stem>.bimage); an image no archive
 * holds standalone may be an atlas of that name; a virtual-textured material's image needs nothing when it
 * has an installed row. The set derives from this build's needs alone; the first name past the file-count or
 * manifest-size bound fails the build. */


typedef struct mb_closure {
    sh_mb_bundle *b;
    const sh_mb_resolver *r;
    const sh_mb_stock_ops *ops;
    const wchar_t *root;
    size_t *by_req;        /* file indices sorted by request */
    size_t n, cap;
    size_t manifest;       /* canonical bytes so far (estimated before the hash and number) */
    unsigned borrowed;     /* files this build added */
    unsigned derived;      /* of them, files of the product's derived render programs (modprog.h) */
    const char *first_derived;
    const char *first;     /* the first of them, for the build note */
    int stopped;
    char **vt_rows;        /* material names of the installed virtual-texture rows, sorted */
    size_t vt_n;
    int vt_state;          /* 0 not read, 1 read */
    char **programs;       /* the render programs closed so far (mb_closure_program) */
    size_t nprograms;
    sh_mb_file *bridges;   /* snap_gameresources decls crossed from campaign content, scanned once */
    size_t nbridges, cap_bridges;
} mb_closure;

static size_t mb_closure_find(const mb_closure *c, const char *request, int *found)
{
    size_t lo = 0, hi = c->n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int d = strcmp(c->b->files[c->by_req[mid]].request, request);
        if (d == 0) { *found = 1; return mid; }
        if (d < 0) lo = mid + 1; else hi = mid;
    }
    *found = 0;
    return lo;
}

/* The installed virtual-texture tables (virtualtextures/_vmtr.vmtr and _vmtr_dlc<N>.vmtr, loose files at the
 * install root): every quoted string of a table is the material name of one row. Read once per build, and
 * only when a virtual-textured material's image would otherwise be added. */
static void mb_closure_vt_load(mb_closure *c)
{
    unsigned u;
    c->vt_state = 1;
    for (u = 0; u < 16; u++) {
        char src[64], sha[SH_MB_HASH_HEX + 1];
        unsigned long long size = 0;
        unsigned char *text = NULL;
        size_t len = 0, i;
        if (u == 0) strcpy_s(src, sizeof src, "virtualtextures/_vmtr.vmtr");
        else _snprintf_s(src, sizeof src, _TRUNCATE, "virtualtextures/_vmtr_dlc%u.vmtr", u);
        if (c->ops->identify(c->ops->context, src, sha, &size) != SH_MB_STOCK_OK) {
            if (u == 0) continue;
            break;
        }
        if (c->ops->read(c->ops->context, src, sha, &text, &len) != SH_MB_STOCK_OK) continue;
        for (i = 0; i < len; i++) {
            size_t s, n;
            char **grown, *name;
            if (text[i] != '"') continue;
            s = ++i;
            while (i < len && text[i] != '"' && text[i] != '\n') i++;
            n = i - s;
            if (!n || i >= len || text[i] != '"') continue;
            grown = (char **)realloc(c->vt_rows, sizeof(char *) * (c->vt_n + 1));
            if (grown) c->vt_rows = grown;
            name = grown ? (char *)malloc(n + 1) : NULL;
            if (!name) break;
            memcpy(name, text + s, n);
            name[n] = 0;
            mb_lower(name);
            c->vt_rows[c->vt_n++] = name;
        }
        HeapFree(GetProcessHeap(), 0, text);
    }
    if (c->vt_n > 1) qsort(c->vt_rows, c->vt_n, sizeof(char *), mb_str_cmp);
}

/* 1 when material `f` sets usevirtualmapping, names `image` in a
 * virtual-texture source field and has an installed virtual-texture row: the
 * engine samples the baked pages, not a standalone image. A material that also
 * gives the same name to a texture parm as a bare word (cooked text: `transmap
 * textures/common/glow` beside `diffusemap "textures/common/glow"`) samples the
 * standalone image too, so that one is not served by its pages alone. */
static int mb_closure_vt_served(mb_closure *c, const sh_mb_file *f, const char *image)
{
    static const char *const fields[] = { "diffusemap", "bumpmap", "powermap", "specularmap", "bloommask", "sssmap",
                                          "colormaskmap", NULL };
    unsigned char *text = NULL;
    size_t len = 0, pos = 0, in = strlen(image);
    int heap = 0, virt = 0, named = 0, sampled = 0, after = 0, hit = 0;
    mb_tok t;
    if (!f->ptype || (strcmp(f->ptype, "material") && strcmp(f->ptype, "material2")) || !f->pname) return 0;
    if (f->stock) {
        if (!f->stock_source || sh_mb_stock_read(f->stock_source, f->blob, &text, &len, f->path, NULL) != SH_MB_STOCK_OK)
            return 0;
        heap = 1;
    } else {
        char *rel = mb_strdup(f->path), *p;
        wchar_t *wrel = NULL, *full = NULL;
        int wn;
        if (!rel || !c->root) { free(rel); return 0; }
        for (p = rel; *p; p++) if (*p == '/') *p = '\\';
        wn = MultiByteToWideChar(CP_UTF8, 0, rel, -1, NULL, 0);
        if (wn > 0 && (wrel = (wchar_t *)malloc(sizeof(wchar_t) * (size_t)wn)) != NULL)
            MultiByteToWideChar(CP_UTF8, 0, rel, -1, wrel, wn);
        free(rel);
        if (wrel) full = mb_wjoin(c->root, wrel);
        free(wrel);
        if (full) text = mb_read_wfile(full, MB_ANY_SIZE, &len);
        free(full);
        text = mb_engine_text(c->b, text, &len);
        if (!text) return 0;
    }
    /* `key [=] value` at any depth: a source field naming the image, and
     * usevirtualmapping with a non-zero value. */
    for (;;) {
        t = mb_next_tok(text, len, &pos);
        if (t.kind == TK_END) break;
        if (t.kind == TK_EQ) continue;
        if (after == 1) {
            if ((t.kind == TK_WORD || t.kind == TK_STR) && t.n) {
                char num[32];
                _snprintf_s(num, sizeof num, _TRUNCATE, "%.*s", (int)t.n, t.p);
                virt = atof(num) != 0.0;
            }
            after = 0;
            continue;
        }
        if (after == 2) {
            if ((t.kind == TK_WORD || t.kind == TK_STR) && t.n == in && mb_ieq_n(t.p, t.n, image)) named = 1;
            after = 0;
            continue;
        }
        if (t.kind == TK_WORD && mb_ieq_n(t.p, t.n, "usevirtualmapping")) { after = 1; continue; }
        if (t.kind == TK_WORD && t.n == in && mb_ieq_n(t.p, t.n, image)) { sampled = 1; continue; }
        if (t.kind == TK_WORD) {
            int k;
            for (k = 0; fields[k]; k++)
                if (mb_ieq_n(t.p, t.n, fields[k])) { after = 2; break; }
        }
    }
    if (heap) HeapFree(GetProcessHeap(), 0, text); else free(text);
    if (!virt || !named || sampled) return 0;
    if (!c->vt_state) mb_closure_vt_load(c);
    if (c->vt_n) {
        char *name = mb_strdup(f->pname);
        if (!name) return 0;
        mb_lower(name);
        hit = bsearch(&name, c->vt_rows, c->vt_n, sizeof(char *), mb_str_cmp) != NULL;
        free(name);
    }
    return hit;
}

/* ----------------------------------------------------- whole models ---- */
/* A model is one unit: the engine loads an md6Def's mesh, then the skeleton whose name the cooked mesh
 * carries (a little-endian u32 length at 0x0C and the name, "MM" at 2), then that skeleton's default clip
 * <skeleton>/_default.md6anim. The builder reads the skeleton's name from the mesh bytes (the bundle's own
 * copy, else the installed one SnapMap loads first) and records the skeleton and the default clip as needs
 * of the md6Def. A kept md6Def keeps all three for the session (sh_modserve_holds_raise), and only a name
 * only the campaign archives hold becomes a pointer; a name nothing holds is not recorded. */

#define MB_MESH_PREFIX 4096u

/* The first bytes of a carried file of the bundle (malloc'd). */
unsigned char *mb_read_prefix(const wchar_t *root, const char *path, size_t max, size_t *len)
{
    char *rel = mb_strdup(path), *p;
    wchar_t *wrel = NULL, *full = NULL;
    unsigned char *buf = NULL;
    HANDLE h;
    DWORD got = 0;
    int wn;
    *len = 0;
    if (!rel || !root) { free(rel); return NULL; }
    for (p = rel; *p; p++) if (*p == '/') *p = '\\';
    wn = MultiByteToWideChar(CP_UTF8, 0, rel, -1, NULL, 0);
    if (wn > 0 && (wrel = (wchar_t *)malloc(sizeof(wchar_t) * (size_t)wn)) != NULL)
        MultiByteToWideChar(CP_UTF8, 0, rel, -1, wrel, wn);
    free(rel);
    if (wrel) full = mb_wjoin(root, wrel);
    free(wrel);
    if (!full) return NULL;
    h = CreateFileW(full, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    free(full);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    buf = (unsigned char *)malloc(max);
    if (buf && (!ReadFile(h, buf, (DWORD)max, &got, NULL) || !got)) { free(buf); buf = NULL; }
    CloseHandle(h);
    if (buf) *len = got;
    return buf;
}

/* The skeleton name a cooked mesh carries, or 0. */
char *mb_mesh_skeleton(const unsigned char *d, size_t len)
{
    uint32_t n, i;
    char *out;
    if (len < 16 || d[2] != 'M' || d[3] != 'M') return NULL;
    n = (uint32_t)d[12] | ((uint32_t)d[13] << 8) | ((uint32_t)d[14] << 16) | ((uint32_t)d[15] << 24);
    if (n < 8 || n > len - 16) return NULL;
    for (i = 0; i < n; i++)
        if (d[16 + i] < 0x21 || d[16 + i] > 0x7e) return NULL;
    if (!(out = sh_textn((const char *)d + 16, n))) return NULL;
    mb_lower(out);
    if (mb_ends(out, ".md6skl")) return out;
    free(out);
    return NULL;
}

const sh_mb_file *mb_file_at(const sh_mb_bundle *b, const char *request)
{
    size_t i;
    for (i = 0; i < b->file_count; i++)
        if (b->files[i].request && strcmp(b->files[i].request, request) == 0) return &b->files[i];
    return NULL;
}

static int mb_snapmap_unavailable(const sh_mb_stock_ops *ops, const char *request, const char *where);
static int mb_snapmap_material_reaches_unavailable(const sh_mb_stock_ops *ops, const char *request);

/* A SnapMap-resident reference needs no manifest entry. Keep an authored, campaign-only or SnapMap-blacklisted provider. */
static void mb_optional_provider(mb_need_ctx *c, const char *type, const char *value, size_t len, const char *name, int concrete)
{
    const sh_mb_stock_ops *ops = mb_stock();
    char *req[SH_MB_NEED_REQUESTS], where[32];
    int count, i, needed;
    needed = concrete && mb_sdk_or_mod(value, len);
    count = sh_mb_need_requests(type, name, req, SH_MB_NEED_REQUESTS);
    for (i = 0; i < count && !needed; i++) {
        const sh_mb_file *own = c->bundle ? mb_file_at(c->bundle, req[i]) : NULL;
        if (own && own != c->file) needed = 1;
        else if (ops && ops->container && ops->container(ops->context, req[i], NULL, where, sizeof where) == SH_MB_STOCK_OK)
            needed = mb_snapmap_unavailable(ops, req[i], where) ||
                     (!strcmp(type, "material") && mb_snapmap_material_reaches_unavailable(ops, req[i]));
    }
    if (needed) mb_need_cb(c, type, name, len);
    sh_mb_requests_free(req, count);
}

typedef struct mb_poly_decl {
    const char *family, *target;
} mb_poly_decl;

static const mb_poly_decl MB_POLY_DECLS[] = {
#include "mod_poly_decls.inc"
};

int sh_mb_is_use_component(const char *type)
{
    for (size_t i = 0; i < sizeof MB_POLY_DECLS / sizeof *MB_POLY_DECLS; i++)
        if (!strcmp(MB_POLY_DECLS[i].family, "propUseComponent") && !_stricmp(type, MB_POLY_DECLS[i].target)) return 1;
    return 0;
}

static int mb_component_unclaimed(const char *bare, const sh_mb_resolver *r, const mb_req_index *own);

int mb_bind_local_component(void *context, const char *bare, const char *qualified)
{
    mb_component_lookup *lookup = context;
    int matches = 0;
    for (size_t i = 0; i < sizeof MB_POLY_DECLS / sizeof *MB_POLY_DECLS; i++) {
        const mb_poly_decl *p = &MB_POLY_DECLS[i];
        if (strcmp(p->family, "propUseComponent")) continue;
        char *request = NULL;
        if (!sh_mb_need_requests(p->target, qualified, &request, 1)) return -1;
        matches += mb_req_has(lookup->own, request);
        free(request);
    }
    return matches == 1 ? mb_component_unclaimed(bare, lookup->resolver, lookup->own) : 0;
}

static int mb_component_unclaimed(const char *bare, const sh_mb_resolver *r, const mb_req_index *own)
{
    const sh_mb_stock_ops *ops = mb_stock();
    for (size_t i = 0; i < sizeof MB_POLY_DECLS / sizeof *MB_POLY_DECLS; i++) {
        const mb_poly_decl *p = &MB_POLY_DECLS[i];
        if (strcmp(p->family, "propUseComponent")) continue;
        char *request = NULL, where[32];
        if (!sh_mb_need_requests(p->target, bare, &request, 1)) return -1;
        int held = own && mb_req_has(own, request) ? 1 :
                   r && r->stock ? r->stock(r->stock_context, request) :
                   ops && ops->container ? ops->container(ops->context, request, NULL, where, sizeof where) : -1;
        free(request);
        if (held != 0) return 0;
    }
    return 1;
}

int sh_mb_stock_use_component_absent(const char *name)
{
    return mb_component_unclaimed(name, NULL, NULL);
}

/* An inspector can belong to any concrete subclass. Only a complete archive lookup establishes absence. */
int mb_inspector_exists(const sh_mb_bundle *b, const sh_mb_resolver *r, const char *name)
{
    const sh_mb_stock_ops *ops = mb_stock();
    int known = 1;
    for (size_t i = 0; i < sizeof MB_POLY_DECLS / sizeof *MB_POLY_DECLS; i++) {
        if (strcmp(MB_POLY_DECLS[i].family, "snapPropertyInspector")) continue;
        char *request = NULL, where[32];
        if (!sh_mb_need_requests(MB_POLY_DECLS[i].target, name, &request, 1)) return -1;
        int found = mb_file_at(b, request) ? 1 :
                    r && r->stock ? r->stock(r->stock_context, request) :
                    ops && ops->container ? ops->container(ops->context, request, NULL, where, sizeof where) : -1;
        free(request);
        if (found == 1) return 1;
        if (found < 0) known = 0;
    }
    return known ? 0 : -1;
}

void mb_optional_need(void *context, const char *type, const char *value, size_t len)
{
    mb_need_ctx *c = (mb_need_ctx *)context;
    char *name = sh_textn(value, len);
    int ambiguous = type[0] == '?';
    size_t lo = 0, hi = sizeof MB_POLY_DECLS / sizeof *MB_POLY_DECLS, i;
    if (!name) { c->oom = 1; return; }
    if (ambiguous) type++;
    if (!strcmp(type, "snapPropertyInspector") && c->bundle && c->file && c->file->ptype &&
        !strcmp(c->file->ptype, "snapEditorEntityDef") && !c->file->stock &&
        mb_inspector_exists(c->bundle, NULL, name) == 0) {
        mb_error(c->bundle, "%s names missing property inspector %s. Check its declaration path.",
                 c->file->path, name);
        free(name);
        return;
    }
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (strcmp(MB_POLY_DECLS[mid].family, type) < 0) lo = mid + 1;
        else hi = mid;
    }
    if (lo < sizeof MB_POLY_DECLS / sizeof *MB_POLY_DECLS && !strcmp(MB_POLY_DECLS[lo].family, type)) {
        for (i = lo; i < sizeof MB_POLY_DECLS / sizeof *MB_POLY_DECLS && !strcmp(MB_POLY_DECLS[i].family, type); i++)
            mb_optional_provider(c, MB_POLY_DECLS[i].target, value, len, name, 0);
    } else {
        /* A breakable can still simulate without its optional effect, and a model can spawn without a separate
         * cooked clip mesh. Follow the supplied provider when it exists. */
        int required = !ambiguous && strcmp(type, "cm") != 0 &&
                       (!c->file || !c->file->ptype || strcmp(c->file->ptype, "breakable"));
        mb_optional_provider(c, type, value, len, name, required);
    }
    free(name);
}

static int mb_model_string(const unsigned char *data, size_t len, size_t *at, size_t *size)
{
    if (*at > len || len - *at < 4) return 0;
    *size = mb_le32(data + *at);
    *at += 4;
    if (*size > len - *at) return 0;
    *at += *size;
    return 1;
}

/* Both static model versions put a material table after their surface and index records. */
static size_t mb_static_material_table(const unsigned char *data, size_t len)
{
    size_t at = 12, size;
    uint32_t i, j, magic, surfaces;
    if (len < 16) return 0;
    magic = mb_be32(data);
    surfaces = mb_be32(data + 8);
    if ((magic != 0x1a4c4d42 && magic != 0x1b4c4d42) || surfaces > len / 32) return 0;
    for (i = 0; i < surfaces; i++) {
        uint32_t patches, verts, indices;
        if (!mb_model_string(data, len, &at, &size)) return 0;
        if (magic == 0x1b4c4d42) {
            if (len - at < 4) return 0;
            at += 4;
        }
        if (len - at < 12) return 0;
        patches = mb_be32(data + at + 8); at += 12;
        if (patches > (len - at) / 4) return 0;
        for (j = 0; j < patches; j++) if (!mb_model_string(data, len, &at, &size)) return 0;
        if (len - at < 52 || mb_be32(data + at + 8) != 0x1801f) return 0;
        verts = mb_be32(data + at); indices = mb_be32(data + at + 4); at += 52;
        if (verts > (len - at) / 48) return 0;
        at += (size_t)verts * 48;
        if (indices > (len - at) / 2) return 0;
        at += (size_t)indices * 2;
        if (len - at < 32 || mb_be32(data + at + 28) != magic) return 0;
        at += 32;
    }
    return at;
}

static int mb_model_skip(size_t limit, size_t *at, uint32_t count, size_t width)
{
    if (*at > limit || (width && count > (limit - *at) / width)) return 0;
    *at += (size_t)count * width;
    return 1;
}

/* The skinned model has the same material table after its joints, shapes and mesh geometry. */
static size_t mb_md6_material_table(const unsigned char *d, size_t len)
{
    size_t at = 12, size;
    uint32_t count, i, vertices, triangles, blends;
    int morph;
    if (len < 16 || mb_be32(d) != 0x2b024d4d ||
        !mb_model_string(d, len, &at, &size) || !mb_model_skip(len, &at, 25, 1) ||
        !mb_model_string(d, len, &at, &size) || len - at < 2) return 0;
    count = ((uint32_t)d[at] << 8) | d[at+1]; at += 2;
    if (!mb_model_skip(len, &at, count, 1) || !mb_model_skip(len, &at, 24, 1) || len - at < 4) return 0;
    count = mb_be32(d+at); at += 4;
    for (i = 0; i < count; i++) if (!mb_model_string(d, len, &at, &size)) return 0;
    if (!mb_model_skip(len, &at, 36, 1) || len - at < 4) return 0;
    count = mb_be32(d+at); at += 4;
    for (i = 0; i < count; i++) {
        if (!mb_model_string(d, len, &at, &size) || !mb_model_string(d, len, &at, &size) || len-at < 37) return 0;
        vertices = mb_be32(d+at+5); triangles = mb_be32(d+at+9); at += 37;
        if (!mb_model_skip(len,&at,vertices,48) || !mb_model_skip(len,&at,triangles,6) || len-at < 13) return 0;
        morph = d[at+12]; at += 13;
        if (morph) {
            int wide;
            if (at == len) return 0;
            wide = d[at++];
            if (!mb_model_skip(len,&at,vertices,wide ? 8 : 4)) return 0;
        }
        if (len-at < 4) return 0;
        blends = mb_be32(d+at); at += 4;
        if (blends && !morph && !mb_model_skip(len,&at,blends,(size_t)vertices*8)) return 0;
    }
    return at;
}

/* Rewrite mods/<b->spelled>/ (and md6/mods/<b->spelled>/...) to mods/<b->id>/ when a copied mod's carried binaries
 * spell an earlier salt (serving rewrites the served bytes length-for-length in modserve_scope.c ms_respelled). */
static char *mb_respell_name(const sh_mb_bundle *b, const char *name, size_t len, size_t *out_len, int *oom)
{
    char *out = NULL;
    size_t count;
    if (out_len) *out_len = 0;
    if (!b || !name || !len || !b->spelled[0] || !b->id[0] || !_stricmp(b->spelled, b->id)) return NULL;
    count = sh_mb_rekey_text(name, len, b->spelled, b->id, &out, out_len);
    if (count == (size_t)-1) {
        if (oom) *oom = 1;
        return NULL;
    }
    return out;
}

typedef struct mb_mat_span {
    const char *raw;
    size_t len;
    uint32_t hash;
} mb_mat_span;

typedef struct mb_mat_set {
    mb_mat_span *items;
    size_t count, cap;
    size_t *slots;
    size_t slot_cap;
} mb_mat_set;

static void mb_mat_set_free(mb_mat_set *s)
{
    free(s->items);
    free(s->slots);
    memset(s, 0, sizeof *s);
}

static int mb_mat_set_grow(mb_mat_set *s)
{
    size_t ncap = s->slot_cap ? s->slot_cap * 2 : 64, i;
    size_t *nslots = (size_t *)calloc(ncap, sizeof *nslots);
    if (!nslots) return 0;
    for (i = 0; i < s->count; i++) {
        size_t pos = (size_t)s->items[i].hash & (ncap - 1);
        while (nslots[pos]) pos = (pos + 1) & (ncap - 1);
        nslots[pos] = i + 1;
    }
    free(s->slots);
    s->slots = nslots;
    s->slot_cap = ncap;
    return 1;
}

static int mb_mat_set_add(mb_mat_set *s, const char *raw, size_t len)
{
    uint32_t h = 2166136261u;
    size_t i, pos;
    if (!len || memchr(raw, 0, len)) return 1;
    for (i = 0; i < len; i++) h = (h ^ (unsigned char)raw[i]) * 16777619u;
    if (!s->slot_cap || (s->count + 1) * 2 > s->slot_cap) {
        if (!mb_mat_set_grow(s)) return 0;
    }
    pos = (size_t)h & (s->slot_cap - 1);
    while (s->slots[pos]) {
        const mb_mat_span *cur = &s->items[s->slots[pos] - 1];
        if (cur->hash == h && cur->len == len && memcmp(cur->raw, raw, len) == 0) return 1;
        pos = (pos + 1) & (s->slot_cap - 1);
    }
    if (s->count == s->cap) {
        size_t icap = s->cap ? s->cap * 2 : 32;
        mb_mat_span *g = (mb_mat_span *)realloc(s->items, icap * sizeof *g);
        if (!g) return 0;
        s->items = g;
        s->cap = icap;
    }
    s->items[s->count].raw = raw;
    s->items[s->count].len = len;
    s->items[s->count].hash = h;
    s->slots[pos] = ++s->count;
    return 1;
}

static int mb_collect_model_materials(const unsigned char *data, size_t len, int skinned, mb_mat_set *set, int *oom)
{
    size_t size, table, at;
    uint32_t i, remap;
    memset(set, 0, sizeof *set);
    if (skinned) {
        if (len < 8 || mb_be32(data + len - 4) != 0x2b024d4d) return 0;
        len -= 4;
        at = mb_md6_material_table(data, len);
    } else at = mb_static_material_table(data, len);
    if (!at || len - at < 4) return 0;

    remap = mb_be32(data + at); at += 4; table = at;
    if (remap > (len - at) / 16) return 0;
    for (i = 0; i < remap; i++) {
        if (!mb_model_string(data, len, &at, &size) || !size || len - at < 12 ||
            memchr(data + at - size, 0, size)) return 0;
        at += 12;
    }
    if (at != len) return 0;

    if (!skinned) {
        uint32_t magic = mb_be32(data), surfaces = mb_be32(data + 8), j;
        size_t pos = 12;
        for (i = 0; i < surfaces && (!oom || !*oom); i++) {
            uint32_t patches, verts, indices;
            mb_model_string(data, len, &pos, &size);
            if (!mb_mat_set_add(set, (const char *)data + pos - size, size)) { if (oom) *oom = 1; break; }
            if (magic == 0x1b4c4d42) pos += 4;
            patches = mb_be32(data + pos + 8); pos += 12;
            for (j = 0; j < patches; j++) {
                mb_model_string(data, len, &pos, &size);
                if (!mb_mat_set_add(set, (const char *)data + pos - size, size)) { if (oom) *oom = 1; break; }
            }
            verts = mb_be32(data + pos); indices = mb_be32(data + pos + 4); pos += 52;
            pos += (size_t)verts * 48 + (size_t)indices * 2 + 32;
        }
    }
    at = table;
    for (i = 0; i < remap && (!oom || !*oom); i++) {
        mb_model_string(data, len, &at, &size);
        if (!mb_mat_set_add(set, (const char *)data + at - size, size)) { if (oom) *oom = 1; break; }
        at += 12;
    }
    return !oom || !*oom;
}

static void mb_model_materials(const unsigned char *data, size_t len, int skinned, mb_need_ctx *c)
{
    size_t size;
    mb_mat_set set = {0};
    if (!mb_collect_model_materials(data, len, skinned, &set, &c->oom)) {
        mb_mat_set_free(&set);
        return;
    }
    for (size = 0; size < set.count && !c->oom; size++) {
        const char *raw = set.items[size].raw;
        size_t n = set.items[size].len, rlen = 0;
        char *respelled = NULL;
        if (!c->file || !c->file->stock) respelled = mb_respell_name(c->bundle, raw, n, &rlen, &c->oom);
        if (!c->oom)
            mb_optional_need(c, "material", respelled ? respelled : raw, respelled ? rlen : n);
        free(respelled);
    }
    mb_mat_set_free(&set);
}

/* DOOM 13954591's SnapMap blacklists (ResourceExcluded VK 0x140395150 / GL 0x1403949c0; ImageExcluded VK 0x140394fc0
 * / GL 0x140394830; wildcard matcher VK 0x14038df60 / GL 0x14038d800). Both renderers use the exact same tables. */
static const char *const MB_SNAPMAP_RES_BLACKLIST[] = {
    "models/monsters/spidermastermind/*",
    "models/monsters/oliviasguard/*",
    "models/monsters/worm/*",
    "models/monsters/smm/*",
    "zion/characters/monsters/cyberdemon/*",
    "zion/characters/monsters/talisman_guard/*",
    "zion/characters/monsters/spider_mastermind/*",
    "zion/characters/monsters/spider_mastermind_minion/*",
    "zion/characters/monsters/titan/*",
    "zion/characters/monsters/worm/*",
    "zion/characters/monsters/oliviasguard/*",
    "loadoutArmor/mp_phoenix_01",
    "loadoutArmor/mp_phoenix_02",
    "loadoutArmor/mp_phoenix_03",
    "unlockarmor/phoenix01/*",
    "unlockarmor/phoenix02/*",
    "unlockarmor/phoenix03/*",
    "material/models/characters/mp/Phoenix01/*",
    "material/models/characters/mp/Phoenix02/*",
    "material/models/characters/mp/Phoenix03/*"
};

static const char *const MB_SNAPMAP_IMG_BLACKLIST[] = {
    "fonts/idakagi_semibold/*",
    "fonts/korataki_rg/*",
    "fonts/microgrammadbolext/*",
    "fonts/uniwars_rg/*",
    "fonts/zero_threes/*",
    "env/default_hdr_prefiltered.bimage",
    "generated/swf/watermark.bimage",
    "generated/swf/vegasim/*",
    "generated/swf/interactables/nightmare/*",
    "models/characters/female_scientist/*",
    "models/characters/hair/*",
    "models/characters/helmet_interior/*",
    "models/characters/olivia/*",
    "models/characters/spidermastermind/*",
    "models/effects/scanner/*",
    "models/effects/dynamic_sky/*",
    "models/monsters/spidermastermind/*",
    "models/monsters/cyberdemon/*",
    "models/monsters/pinky/*",
    "models/monsters/mp_harvester/*",
    "models/props_char/chargeball/*",
    "models/weapons/salvo_cannon/*",
    "models/characters/mp/Phoenix01/*",
    "models/characters/mp/Phoenix02/*",
    "models/characters/mp/Phoenix03/*",
    "textures/automap/*",
    "textures/dossier/*",
    "textures/effects/hud/hud_broken*",
    "textures/effects/particles/hud/cracks_dir*",
    "textures/effects/particles/hud/hud_boot_up*",
    "textures/effects/particles/hud/hud_edgerough*",
    "textures/effects/particles/misc/powerup_eyeball_invis",
    "textures/guis/menu_shell/classicmaps/*",
    "textures/guis/menu_shell/hellchallenges/*",
    "textures/guis/menu_shell/level_screens/*",
    "textures/guis/icons/researchprojects/*",
    "textures/guis/icons/perks/*",
    "textures/guis/icons/upgrades/*",
    "textures/guis/icons/weapons/dossier/*",
    "textures/guis/codex_images/*",
    "textures/guis/hud/online/medals/*",
    "textures/guis/hud/online/map_icons/*",
    "textures/guis/hud/online/doomguys/*",
    "textures/guis/hud/online/gamemode_icons/*",
    "textures/guis/hud/online/commendations/*",
    "textures/guis/hud/online/hackmodules/*",
    "textures/guis/loading/mp/*",
    "textures/guis/tooltip_icons/echelon/*",
    "textures/guis/hud/doomguys/*",
    "textures/hud/icon/commendations/*",
    "textures/skies/*"
};

static char mb_bl_char(char c)
{
    if (c == '\\') return '/';
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static int mb_bl_match(const char *pat, const char *s, size_t slen)
{
    size_t plen = strlen(pat), i;
    int prefix = plen > 0 && pat[plen - 1] == '*';
    if (prefix) {
        plen--;
        if (slen < plen) return 0;
    } else if (slen != plen) {
        return 0;
    }
    for (i = 0; i < plen; i++)
        if (mb_bl_char(pat[i]) != mb_bl_char(s[i])) return 0;
    return 1;
}

static int mb_bl_any(const char *const *table, size_t count, const char *s, size_t slen)
{
    size_t i;
    if (!s || !slen) return 0;
    for (i = 0; i < count; i++)
        if (mb_bl_match(table[i], s, slen)) return 1;
    return 0;
}

int sh_mb_snapmap_resource_blacklisted(const char *type, const char *name)
{
    const size_t count = sizeof MB_SNAPMAP_RES_BLACKLIST / sizeof *MB_SNAPMAP_RES_BLACKLIST;
    size_t nlen;
    if (!name || !name[0]) return 0;
    nlen = strlen(name);
    if (mb_bl_any(MB_SNAPMAP_RES_BLACKLIST, count, name, nlen)) return 1;
    if (type && type[0]) {
        char stack[512], *heap = NULL, *typed = stack;
        size_t tlen = strlen(type), total = tlen + 1 + nlen;
        int hit;
        if (total >= sizeof stack) {
            if (!(heap = (char *)malloc(total + 1))) return 0;
            typed = heap;
        }
        memcpy(typed, type, tlen);
        typed[tlen] = '/';
        memcpy(typed + tlen + 1, name, nlen + 1);
        hit = mb_bl_any(MB_SNAPMAP_RES_BLACKLIST, count, typed, total);
        free(heap);
        if (hit) return 1;
    }
    return 0;
}

static int mb_img_bl_span(const char *s, size_t len)
{
    const size_t count = sizeof MB_SNAPMAP_IMG_BLACKLIST / sizeof *MB_SNAPMAP_IMG_BLACKLIST;
    const char *dollar;
    if (!s || !len) return 0;
    if (mb_bl_any(MB_SNAPMAP_IMG_BLACKLIST, count, s, len)) return 1;
    dollar = (const char *)memchr(s, '$', len);
    if (dollar && dollar > s && mb_bl_any(MB_SNAPMAP_IMG_BLACKLIST, count, s, (size_t)(dollar - s))) return 1;
    if (len > 7 && !_strnicmp(s + len - 7, ".bimage", 7) &&
        mb_bl_any(MB_SNAPMAP_IMG_BLACKLIST, count, s, len - 7))
        return 1;
    return 0;
}

int sh_mb_snapmap_image_blacklisted(const char *name)
{
    static const char *const prefixes[] = {
        "generated/image/",
        "generated/transsortatlas/",
        "generated/decalatlas/",
        "generated/lightatlas/"
    };
    size_t len, i;
    if (!name || !name[0]) return 0;
    len = strlen(name);
    if (mb_img_bl_span(name, len)) return 1;
    for (i = 0; i < sizeof prefixes / sizeof *prefixes; i++) {
        size_t plen = strlen(prefixes[i]);
        if (len > plen && !_strnicmp(name, prefixes[i], plen) && mb_img_bl_span(name + plen, len - plen))
            return 1;
    }
    return 0;
}

/* 1 when a stock cooked model in snap_gameresources names any material that SnapMap blocks or omits. When loaded
 * under g_useResourceBlackList=1, idMD6Model::Load / idStaticModel resolves those surfaces to NULL materials while
 * still returning load state 0, so the model itself must join the mod's stock closure for gated reload. */
static int mb_snapmap_model_tainted(const sh_mb_stock_ops *ops, const char *request, int skinned)
{
    char sha[SH_MB_HASH_HEX + 1];
    unsigned long long size = 0;
    unsigned char *bytes = NULL;
    size_t len = 0, i;
    mb_mat_set set = {0};
    int oom = 0, tainted = 0;
    if (!ops || !ops->identify || !ops->read || !ops->container) return 0;
    if (ops->identify(ops->context, request, sha, &size) != SH_MB_STOCK_OK ||
        ops->read(ops->context, request, sha, &bytes, &len) != SH_MB_STOCK_OK)
        return 0;
    if (mb_collect_model_materials(bytes, len, skinned, &set, &oom)) {
        for (i = 0; i < set.count && !tainted; i++) {
            char *mname = sh_textn(set.items[i].raw, set.items[i].len);
            char *mreq[SH_MB_NEED_REQUESTS], mwhere[32];
            int count, k;
            if (!mname) break;
            mb_lower(mname);
            if (sh_mb_snapmap_resource_blacklisted("material", mname)) tainted = 1;
            count = !tainted ? sh_mb_need_requests("material", mname, mreq, SH_MB_NEED_REQUESTS) : 0;
            for (k = 0; k < count && !tainted; k++)
                if (ops->container(ops->context, mreq[k], NULL, mwhere, sizeof mwhere) == SH_MB_STOCK_OK &&
                    (!strcmp(mwhere, "gameresources") || !strcmp(mwhere, SH_MODPROG_CONTAINER)))
                    tainted = 1;
            if (count > 0) sh_mb_requests_free(mreq, count);
            free(mname);
        }
    }
    mb_mat_set_free(&set);
    HeapFree(GetProcessHeap(), 0, bytes);
    return tainted;
}

static int mb_snapmap_unavailable(const sh_mb_stock_ops *ops, const char *request, const char *where)
{
    char type[SH_MB_TYPE_CAP], *name = NULL;
    int unavailable = 0;
    if (!where || !where[0] || !request || !request[0]) return 0;
    if (!strcmp(where, "gameresources") || !strcmp(where, SH_MODPROG_CONTAINER)) return 1;
    if (!sh_mb_logical_name(request, type, &name))
        return sh_mb_snapmap_resource_blacklisted(NULL, request) || sh_mb_snapmap_image_blacklisted(request);
    if (sh_mb_snapmap_resource_blacklisted(type, name) || sh_mb_snapmap_resource_blacklisted(NULL, request))
        unavailable = 1;
    else if ((!strcmp(type, "image") || !strcmp(type, "transsortatlas") || !strcmp(type, "decalatlas") ||
              !strcmp(type, "lightatlas") || mb_ends(request, ".bimage")) &&
             (sh_mb_snapmap_image_blacklisted(name) || sh_mb_snapmap_image_blacklisted(request)))
        unavailable = 1;
    else if (!strcmp(type, "baseModel") && mb_ends(request, ".bmd6model") &&
             mb_snapmap_model_tainted(ops, request, 1))
        unavailable = 1;
    free(name);
    return unavailable;
}

/* 1 when a SnapMap-resident material decl names an image or render program that SnapMap blocks or omits. */
static int mb_snapmap_material_reaches_unavailable(const sh_mb_stock_ops *ops, const char *request)
{
    char sha[SH_MB_HASH_HEX + 1], where[32];
    unsigned long long size = 0;
    unsigned char *text = NULL;
    size_t len = 0, i;
    sh_mb_file tmp;
    int reaches = 0;
    if (!ops || !ops->identify || !ops->read || !ops->container) return 0;
    if (ops->identify(ops->context, request, sha, &size) != SH_MB_STOCK_OK ||
        ops->read(ops->context, request, sha, &text, &len) != SH_MB_STOCK_OK)
        return 0;
    memset(&tmp, 0, sizeof tmp);
    if (sh_decl_text_well_formed(text, len)) {
        mb_need_ctx nc = { &tmp, 0, NULL };
        mb_scan_refs("material", text, len, NULL, mb_need_cb, &nc);
        for (i = 0; i < tmp.need_count && !reaches; i++) {
            char *cand[SH_MB_NEED_REQUESTS];
            int n = sh_mb_need_requests(tmp.needs[i].type, tmp.needs[i].name, cand, SH_MB_NEED_REQUESTS), k;
            for (k = 0; k < n && !reaches; k++)
                if (ops->container(ops->context, cand[k], NULL, where, sizeof where) == SH_MB_STOCK_OK &&
                    mb_snapmap_unavailable(ops, cand[k], where))
                    reaches = 1;
            sh_mb_requests_free(cand, n);
        }
    }
    for (i = 0; i < tmp.need_count; i++) { free(tmp.needs[i].type); free(tmp.needs[i].name); }
    free(tmp.needs);
    HeapFree(GetProcessHeap(), 0, text);
    return reaches;
}

int mb_cooked_material_needs(sh_mb_bundle *b, size_t i, const wchar_t *root)
{
    sh_mb_file *f = &b->files[i];
    mb_need_ctx c = { f, 0, b };
    unsigned char *bytes = NULL;
    size_t len = 0, k;
    mb_cache *cache = (mb_cache *)b->file_cache;
    mb_fact *fact = cache && i < cache->nof && !f->stock ? cache->of[i] : NULL;
    int skinned = f->ptype && !strcmp(f->ptype, "baseModel") && mb_ends(f->request, ".bmd6model");
    if (!skinned && (!f->ptype || strcmp(f->ptype, "model") || !mb_ends(f->request, ".bmodel"))) return 1;
    if (fact && fact->kind == 'b' && fact->needs_known && cache->hit[i]) {
        /* the materials an unchanged model names, as the build that read it found them */
        for (k = 0; k < fact->need_count; k++)
            if (!mb_add_need(f, fact->needs[k].type, fact->needs[k].name, strlen(fact->needs[k].name))) return 0;
        return 1;
    }
    if (fact && fact->kind == 'b' && !f->need_count) {
        size_t n;
        bytes = f->size < SIZE_MAX ? mb_read_prefix(root, f->path, (size_t)f->size, &len) : NULL;
        if (bytes) mb_model_materials(bytes, len, skinned, &c);
        free(bytes);
        if (f->need_count > 1) qsort(f->needs, f->need_count, sizeof(sh_mb_need), mb_need_cmp);
        if (bytes && !c.oom) {
            for (n = 0; n < fact->need_count; n++) { free(fact->needs[n].type); free(fact->needs[n].name); }
            free(fact->needs);
            fact->needs = NULL;
            fact->need_count = 0;
            fact->needs_known = mb_fact_needs(fact, f, 0);
            cache->dirty = 1;
        }
        return !c.oom;
    }
    if (f->stock) {
        if (f->stock_source && sh_mb_stock_read(f->stock_source, f->blob, &bytes, &len, f->path, NULL) == SH_MB_STOCK_OK) {
            mb_model_materials(bytes, len, skinned, &c);
            HeapFree(GetProcessHeap(), 0, bytes);
        }
    } else if (f->size < SIZE_MAX && (bytes = mb_read_prefix(root, f->path, (size_t)f->size, &len)) != NULL) {
        mb_model_materials(bytes, len, skinned, &c);
        free(bytes);
    }
    if (f->need_count > 1) qsort(f->needs, f->need_count, sizeof(sh_mb_need), mb_need_cmp);
    return !c.oom;
}

/* 1 when a need of (type, name) names something: a file of the bundle
 * or an installed archive's. */
static int mb_need_held(const sh_mb_bundle *b, const sh_mb_resolver *r, const char *type, const char *name)
{
    const sh_mb_stock_ops *ops = mb_stock();
    char *cand[SH_MB_NEED_REQUESTS], where[32];
    int n = sh_mb_need_requests(type, name, cand, SH_MB_NEED_REQUESTS), i, held = 0;
    for (i = 0; i < n && !held; i++)
        held = mb_file_at(b, cand[i]) ||
               (ops && ops->container && ops->container(ops->context, cand[i], NULL, where, sizeof where) == SH_MB_STOCK_OK);
    sh_mb_requests_free(cand, n);
    return held;
}

static int mb_has_need(const sh_mb_file *f, const char *type, const char *name)
{
    size_t i;
    for (i = 0; i < f->need_count; i++)
        if (strcmp(f->needs[i].type, type) == 0 && _stricmp(f->needs[i].name, name) == 0) return 1;
    return 0;
}

/* Record the skeleton and the default clip of each mesh md6Def `file`
 * names. Returns 0 only when memory ran out. */
int mb_model_needs(sh_mb_bundle *b, size_t file, const sh_mb_resolver *r, const wchar_t *root)
{
    const sh_mb_stock_ops *ops = mb_stock();
    size_t k, count;
    int added = 0;
    if (!b->files[file].ptype || strcmp(b->files[file].ptype, "md6Def") != 0) return 1;
    count = b->files[file].need_count;
    for (k = 0; k < count; k++) {
        char *mesh = NULL, *skl, *clip;
        const sh_mb_need *need = &b->files[file].needs[k];
        const sh_mb_file *own;
        const char *known = NULL;
        unsigned char *bytes = NULL;
        size_t len = 0;
        int heap = 0, ok = 1;
        if (strcmp(need->type, "baseModel") != 0 || sh_mb_need_requests("baseModel", need->name, &mesh, 1) != 1) continue;
        own = mb_file_at(b, mesh);
        if (own && own->stock) {
            if (own->stock_source &&
                sh_mb_stock_read(own->stock_source, own->blob, &bytes, &len, own->path, NULL) == SH_MB_STOCK_OK)
                heap = 1;
        } else if (own) {
            /* an unchanged mesh's skeleton is what the build that read it found */
            mb_cache *cache = (mb_cache *)b->file_cache;
            size_t at = (size_t)(own - b->files);
            mb_fact *fact = cache && at < cache->nof ? cache->of[at] : NULL;
            if (fact && fact->skeleton) {
                known = fact->skeleton;
            } else {
                bytes = mb_read_prefix(root, own->path, MB_MESH_PREFIX, &len);
                if (bytes && fact && fact->kind == 'b') {
                    char *found = mb_mesh_skeleton(bytes, len);
                    fact->skeleton = mb_strdup(found ? found : "");
                    free(found);
                    cache->dirty = 1;
                }
            }
        } else if (ops && ops->identify && ops->read) {
            char sha[SH_MB_HASH_HEX + 1];
            unsigned long long size = 0;
            if (ops->identify(ops->context, mesh, sha, &size) == SH_MB_STOCK_OK &&
                ops->read(ops->context, mesh, sha, &bytes, &len) == SH_MB_STOCK_OK)
                heap = 1;
        }
        free(mesh);
        if (known) {
            skl = known[0] ? mb_strdup(known) : NULL;
        } else {
            if (!bytes) continue;
            skl = mb_mesh_skeleton(bytes, len);
            if (heap) HeapFree(GetProcessHeap(), 0, bytes); else free(bytes);
        }
        if (!skl) continue;
        if (own && !own->stock) {
            int oom = 0;
            char *respelled = mb_respell_name(b, skl, strlen(skl), NULL, &oom);
            if (oom) { free(skl); return 0; }
            if (respelled) { free(skl); skl = respelled; }
        }
        if (!(clip = sh_textf("%s/_default.md6anim", skl))) { free(skl); return 0; }
        if (!mb_has_need(&b->files[file], "skeleton", skl) && mb_need_held(b, r, "skeleton", skl)) {
            if (!mb_add_need(&b->files[file], "skeleton", skl, strlen(skl))) ok = 0;
            added = 1;
        }
        if (ok && !mb_has_need(&b->files[file], "anim", clip) && mb_need_held(b, r, "anim", clip)) {
            if (!mb_add_need(&b->files[file], "anim", clip, strlen(clip))) ok = 0;
            added = 1;
        }
        free(skl);
        free(clip);
        if (!ok) return 0;
    }
    if (added) qsort(b->files[file].needs, b->files[file].need_count, sizeof(sh_mb_need), mb_need_cmp);
    return 1;
}

/* Add `request` (installed only in gameresources) as a surface pointer at
 * sorted position `at`; returns 0 when the walk must stop. */
static int mb_closure_add(mb_closure *c, size_t at, const char *request, const sh_mb_need *need, const char *by)
{
    sh_mb_bundle *b = c->b;
    sh_mb_file *f;
    char sha[SH_MB_HASH_HEX + 1], type[SH_MB_TYPE_CAP], *name = NULL;
    unsigned long long size = 0;
    size_t idx;
    mb_buf one = {0};
    if (c->ops->identify(c->ops->context, request, sha, &size) != SH_MB_STOCK_OK || strlen(sha) != SH_MB_HASH_HEX ||
        !sh_mb_logical_name(request, type, &name))
        return 1;   /* left to the need check, which reports it */
    if (c->n == c->cap) {
        size_t grown_cap = c->cap * 2 + 64, *grown = (size_t *)realloc(c->by_req, sizeof(size_t) * grown_cap);
        if (!grown) { free(name); mb_error(b, "out of memory"); return 0; }
        c->by_req = grown;
        c->cap = grown_cap;
    }
    f = mb_add_file(b);
    if (!f) { free(name); mb_error(b, "out of memory"); return 0; }
    idx = b->file_count - 1;
    f->path = sh_ma_path(b->id, request);   /* native/<request>: DOOM's own file at its own path */
    f->request = mb_strdup(request);
    f->stock_source = mb_strdup(request);
    f->ptype = mb_strdup(type);
    f->pname = name;
    if (!f->path || !f->request || !f->stock_source || !f->ptype || !f->pname) { mb_error(b, "out of memory"); return 0; }
    memcpy(f->blob, sha, sizeof sha);
    f->size = size;
    f->stock = 1;
    f->absent = 1;
    f->closure = 1;
    f->is_decl = mb_starts(request, "generated/decls/");
    if (f->is_decl || sh_mb_is_map_material_decl(request)) {
        unsigned char *text = NULL;
        size_t len = 0;
        if (sh_mb_stock_read(request, sha, &text, &len, f->path, NULL) == SH_MB_STOCK_OK) {
            if (sh_decl_text_well_formed(text, len)) {
                mb_need_ctx nc = { f, 0, b };
                mb_scan_refs(f->ptype, text, len, mb_optional_need, mb_need_cb, &nc);
                if (nc.oom) { HeapFree(GetProcessHeap(), 0, text); mb_error(b, "out of memory"); return 0; }
                qsort(f->needs, f->need_count, sizeof(sh_mb_need), mb_need_cmp);
            }
            HeapFree(GetProcessHeap(), 0, text);
        }
        if (!mb_model_needs(b, idx, c->r, c->root)) { mb_error(b, "out of memory"); return 0; }
        f = &b->files[idx];
    } else if (mb_starts(request, "decls/renderprogs/")) {
        /* A campaign include reads the includes its own text names. */
        unsigned char *text = NULL;
        size_t len = 0;
        if (sh_mb_stock_read(request, sha, &text, &len, f->path, NULL) == SH_MB_STOCK_OK) {
            mb_need_ctx nc = { f, 0, b };
            mb_scan_refs(SH_MB_RENDER_INCLUDE, text, len, mb_optional_need, mb_need_cb, &nc);
            HeapFree(GetProcessHeap(), 0, text);
            if (nc.oom) { mb_error(b, "out of memory"); return 0; }
            qsort(f->needs, f->need_count, sizeof(sh_mb_need), mb_need_cmp);
        }
    }
    if (!mb_cooked_material_needs(b, idx, c->root)) { mb_error(b, "out of memory"); return 0; }
    mb_emit_file(&one, f);
    if (one.oom) { free(one.p); mb_error(b, "out of memory"); return 0; }
    c->manifest += one.n + 1;
    free(one.p);
    memmove(c->by_req + at + 1, c->by_req + at, sizeof(size_t) * (c->n - at));
    c->by_req[at] = idx;
    c->n++;
    c->borrowed++;
    if (!c->first) c->first = f->request;
    return 1;
}

static const sh_mb_file *mb_closure_src(const mb_closure *c, int is_bridge, size_t file)
{
    return is_bridge ? &c->bridges[file] : &c->b->files[file];
}

/* Queue a SnapMap-resident stock decl or cooked model (`snap_gameresources`) reached during closure so any
 * campaign-only or SnapMap-blacklisted assets it still names (such as additive twitch .bmd6anim clips stripped
 * from snap_gameresources, or blacklisted .bimage textures on a non-blacklisted model's materials) are closed
 * over without adding the shared parent itself to the manifest. */
static void mb_closure_bridge(mb_closure *c, const char *request)
{
    char sha[SH_MB_HASH_HEX + 1], type[SH_MB_TYPE_CAP], *name = NULL;
    unsigned long long size = 0;
    unsigned char *bytes = NULL;
    size_t i, len = 0;
    sh_mb_file *bf;
    int is_decl = mb_starts(request, "generated/decls/") || sh_mb_is_map_material_decl(request);
    int skinned = !is_decl && mb_starts(request, "generated/basemodel/") && mb_ends(request, ".bmd6model");
    if (!is_decl && !skinned) return;
    for (i = 0; i < c->nbridges; i++)
        if (!strcmp(c->bridges[i].request, request)) return;
    if (c->ops->identify(c->ops->context, request, sha, &size) != SH_MB_STOCK_OK || strlen(sha) != SH_MB_HASH_HEX ||
        !sh_mb_logical_name(request, type, &name))
        return;
    if (c->nbridges == c->cap_bridges) {
        size_t next = c->cap_bridges ? c->cap_bridges * 2 : 16;
        sh_mb_file *grown = (sh_mb_file *)realloc(c->bridges, next * sizeof *grown);
        if (!grown) { free(name); mb_error(c->b, "out of memory"); c->stopped = 1; return; }
        c->bridges = grown;
        c->cap_bridges = next;
    }
    bf = &c->bridges[c->nbridges];
    memset(bf, 0, sizeof *bf);
    bf->path = mb_strdup(request);
    bf->request = mb_strdup(request);
    bf->stock_source = mb_strdup(request);
    bf->ptype = mb_strdup(type);
    bf->pname = name;
    if (!bf->path || !bf->request || !bf->stock_source || !bf->ptype || !bf->pname) {
        free(bf->path); free(bf->request); free(bf->stock_source); free(bf->ptype); free(bf->pname);
        mb_error(c->b, "out of memory");
        c->stopped = 1;
        return;
    }
    memcpy(bf->blob, sha, sizeof sha);
    bf->size = size;
    bf->stock = 1;
    bf->closure = 1;
    bf->is_decl = mb_starts(request, "generated/decls/");
    c->nbridges++;
    if (c->ops->read(c->ops->context, request, sha, &bytes, &len) == SH_MB_STOCK_OK) {
        if (is_decl && sh_decl_text_well_formed(bytes, len)) {
            mb_need_ctx nc = { bf, 0, c->b };
            mb_scan_refs(bf->ptype, bytes, len, mb_optional_need, mb_need_cb, &nc);
            if (nc.oom) { HeapFree(GetProcessHeap(), 0, bytes); mb_error(c->b, "out of memory"); c->stopped = 1; return; }
            if (!strcmp(bf->ptype, "md6Def")) {
                size_t k, count = bf->need_count;
                for (k = 0; k < count; k++) {
                    char *mesh = NULL, *skl = NULL, *clip = NULL, msha[SH_MB_HASH_HEX + 1];
                    unsigned long long msize = 0;
                    unsigned char *mbytes = NULL;
                    size_t mlen = 0;
                    if (strcmp(bf->needs[k].type, "baseModel") != 0 ||
                        sh_mb_need_requests("baseModel", bf->needs[k].name, &mesh, 1) != 1) continue;
                    if (c->ops->identify(c->ops->context, mesh, msha, &msize) == SH_MB_STOCK_OK &&
                        c->ops->read(c->ops->context, mesh, msha, &mbytes, &mlen) == SH_MB_STOCK_OK) {
                        skl = mb_mesh_skeleton(mbytes, mlen);
                        HeapFree(GetProcessHeap(), 0, mbytes);
                    }
                    free(mesh);
                    if (!skl) continue;
                    clip = sh_textf("%s/_default.md6anim", skl);
                    if (!mb_has_need(bf, "skeleton", skl) && mb_need_held(c->b, c->r, "skeleton", skl))
                        (void)mb_add_need(bf, "skeleton", skl, strlen(skl));
                    if (clip && !mb_has_need(bf, "anim", clip) && mb_need_held(c->b, c->r, "anim", clip))
                        (void)mb_add_need(bf, "anim", clip, strlen(clip));
                    free(skl);
                    free(clip);
                }
            }
            if (bf->need_count > 1) qsort(bf->needs, bf->need_count, sizeof(sh_mb_need), mb_need_cmp);
        } else if (skinned) {
            mb_mat_set set = {0};
            int oom = 0;
            if (mb_collect_model_materials(bytes, len, 1, &set, &oom)) {
                mb_need_ctx nc = { bf, 0, c->b };
                for (i = 0; i < set.count && !nc.oom; i++)
                    mb_need_cb(&nc, "material", set.items[i].raw, set.items[i].len);
                oom |= nc.oom;
            }
            mb_mat_set_free(&set);
            if (oom) { HeapFree(GetProcessHeap(), 0, bytes); mb_error(c->b, "out of memory"); c->stopped = 1; return; }
            if (bf->need_count > 1) qsort(bf->needs, bf->need_count, sizeof(sh_mb_need), mb_need_cmp);
        }
        HeapFree(GetProcessHeap(), 0, bytes);
    }
}

/* One need of file `(is_bridge, file)`, met by any of the `n` (at most SH_MB_NEED_REQUESTS) candidate requests. Returns 1 when it is
 * settled (in the bundle, loaded by SnapMap on its own, or added), 0 when no archive holds any candidate.
 * Another installed mod pointing at the same campaign file does not settle it: that mod is served only where
 * a map declares it, so this bundle carries its own pointer. */
static int mb_closure_offer(mb_closure *c, int is_bridge, size_t file, const sh_mb_need *need, char *const cand[], int n)
{
    sh_mb_bundle *b = c->b;
    char *by;
    size_t at[SH_MB_NEED_REQUESTS] = { 0 };
    int i, found, campaign = -1, derived = 0;
    if (n > SH_MB_NEED_REQUESTS) n = SH_MB_NEED_REQUESTS;
    for (i = 0; i < n; i++) {
        size_t pos = mb_closure_find(c, cand[i], &found);
        if (found) return 1;
        at[i] = pos;
    }
    for (i = 0; i < n; i++) {
        char where[32];
        if (c->ops->container(c->ops->context, cand[i], NULL, where, sizeof where) != SH_MB_STOCK_OK) continue;
        /* SnapMap loads it on its own unless the campaign archive, derived programs or SnapMap blacklists hold it back */
        if (!mb_snapmap_unavailable(c->ops, cand[i], where)) {
            mb_closure_bridge(c, cand[i]);
            return 1;
        }
        if (campaign < 0) { campaign = i; derived = !strcmp(where, SH_MODPROG_CONTAINER); }
    }
    if (campaign < 0) return 0;
    if (strcmp(need->type, "image") == 0 && mb_closure_vt_served(c, mb_closure_src(c, is_bridge, file), need->name))
        return 1;
    /* A copy: the files array may move while the closure grows. */
    if (!(by = mb_strdup(mb_closure_src(c, is_bridge, file)->path))) { mb_error(b, "out of memory"); c->stopped = 1; return 1; }
    {
        unsigned before = c->borrowed;
        if (!mb_closure_add(c, at[campaign], cand[campaign], need, by)) c->stopped = 1;
        if (derived && c->borrowed > before) {
            c->derived++;
            if (!c->first_derived) c->first_derived = b->files[c->by_req[at[campaign]]].request;
        }
    }
    free(by);
    return 1;
}

/* One member of a program, by its request path. */
static int mb_closure_member(mb_closure *c, int is_bridge, size_t file, const char *request)
{
    char *cand[1];
    sh_mb_need need;
    int r;
    if (!(cand[0] = mb_strdup(request))) { mb_error(c->b, "out of memory"); c->stopped = 1; return 0; }
    need.type = "renderProg";
    need.name = cand[0];
    r = mb_closure_offer(c, is_bridge, file, &need, cand, 1);
    free(cand[0]);
    return r;
}

static void mb_closure_missing(mb_closure *c, int is_bridge, size_t file, const char *program, const char *member)
{
    mb_error(c->b, "%s uses the campaign render program %s, but no archive holds its %s; a program is served whole or "
             "not at all, since the game stops when it binds a missing one (check the game's files in Steam)",
             mb_closure_src(c, is_bridge, file)->path, program, member);
    c->stopped = 1;
}

/* A program unit (the program or one permutation): its cooked Vulkan .bin (required), an OpenGL .bin and the
 * SPIR-V stages the archive holds. Which stages a unit needs is checked afterwards from the .bin itself
 * (mb_check_renderprogs). */
static void mb_closure_unit(mb_closure *c, int is_bridge, size_t file, const char *program, const char *stem, const char *spirv_name)
{
    static const char *const ext[3] = { ".vspv", ".fspv", ".cspv" };
    char *req;
    int k;
    if (!(req = sh_textf("%s_pc_vulkan.bin", stem))) { mb_error(c->b, "out of memory"); c->stopped = 1; return; }
    if (!mb_closure_member(c, is_bridge, file, req)) {
        if (!c->stopped) mb_closure_missing(c, is_bridge, file, program, req);
        free(req);
        return;
    }
    free(req);
    if (c->stopped) return;
    if ((req = sh_textf("%s_pc.bin", stem)) != NULL) (void)mb_closure_member(c, is_bridge, file, req);
    free(req);
    for (k = 0; k < 3 && !c->stopped; k++)
        if ((req = sh_mb_spirv_request(spirv_name, ext[k])) != NULL) { (void)mb_closure_member(c, is_bridge, file, req); free(req); }
}

typedef struct mb_perm_list {
    const char *program;
    char **req;
    size_t n, cap;
    int oom;
} mb_perm_list;

static void mb_perm_cb(void *context, const char *path)
{
    mb_perm_list *l = (mb_perm_list *)context;
    char *program = NULL;
    size_t i;
    int same;
    if (l->oom) return;
    same = sh_mb_rp_permutation(path, &program, NULL) && strcmp(program, l->program) == 0;
    free(program);
    if (!same) return;
    for (i = 0; i < l->n; i++) if (!strcmp(l->req[i], path)) return;
    if (l->n == l->cap) {
        size_t cap = l->cap ? l->cap * 2 : 8;
        void *g = realloc(l->req, cap * sizeof *l->req);
        if (!g) { l->oom = 1; return; }
        l->req = (char **)g;
        l->cap = cap;
    }
    if (!(l->req[l->n] = mb_strdup(path))) { l->oom = 1; return; }
    l->n++;
}

/* A material's program is one unit with its files: the decl, the cooked .bin and SPIR-V, and every
 * permutation's decl, .bin and SPIR-V, at the paths the archive stores (split SPIR-V names included), for all
 * 923 programs of 13954591. The includes under decls/renderprogs/ are no members: SnapMap holds the shared ones,
 * and one only the campaign holds is a need of the decl that names it (mb_scan_includes). Shipping a program
 * without its permutation files is fatal (0xE06D7363 when the permutation open fails), so a campaign-only
 * program comes whole or the build fails naming the first missing member. SnapMap's own programs add
 * nothing. */
static void mb_closure_program(mb_closure *c, int is_bridge, size_t file, const char *name)
{
    char *program, *decl, *stem, where[32];
    mb_perm_list perms;
    size_t i, n = strlen(name);
    int listed;
    if (n == 0 || (n > 5 && mb_ieq_n(name, 5, "mods/"))) return;
    if (!(program = mb_strdup(name))) { mb_error(c->b, "out of memory"); c->stopped = 1; return; }
    mb_lower(program);
    /* A program many materials name is closed once: every member it brings is in the bundle after the first. */
    for (i = 0; i < c->nprograms; i++) if (!strcmp(c->programs[i], program)) { free(program); return; }
    {
        char **g = (char **)realloc(c->programs, (c->nprograms + 1) * sizeof *g);
        if (g) {
            c->programs = g;
            if ((g[c->nprograms] = mb_strdup(program)) != NULL) c->nprograms++;
        }
    }
    decl = sh_textf("generated/decls/renderprog/%s.decl", program);
    if (!decl || c->ops->container(c->ops->context, decl, NULL, where, sizeof where) != SH_MB_STOCK_OK ||
        (strcmp(where, "gameresources") != 0 && strcmp(where, SH_MODPROG_CONTAINER) != 0) || !c->ops->list) {
        free(decl);
        free(program);
        return;
    }
    free(decl);
    if (!(stem = sh_textf("generated/renderprogs/%s", program))) {
        mb_error(c->b, "out of memory");
        c->stopped = 1;
        free(program);
        return;
    }
    mb_closure_unit(c, is_bridge, file, program, stem, program);
    free(stem);
    if (c->stopped) { free(program); return; }
    memset(&perms, 0, sizeof perms);
    perms.program = program;
    stem = sh_textf("generated/renderprogs/permutations/%s_", program);
    listed = stem ? c->ops->list(c->ops->context, stem, mb_perm_cb, &perms) : SH_MB_STOCK_OK;
    if (!stem) perms.oom = 1;
    free(stem);
    if (listed != SH_MB_STOCK_OK) {
        mb_error(c->b, "%s uses render program %s, and Snapmap+ could not read the game's files to find its parts; "
                 "start DOOM normally and press Refresh", mb_closure_src(c, is_bridge, file)->path, program);
        c->stopped = 1;
    } else if (perms.oom) {
        mb_error(c->b, "out of memory");
        c->stopped = 1;
    } else if (!perms.n) {
        char *member = sh_textf("permutation (generated/renderprogs/permutations/%s_<16 hex digits>.decl)", program);
        mb_closure_missing(c, is_bridge, file, program, member ? member : "permutation");
        free(member);
    }
    for (i = 0; i < perms.n && !c->stopped; i++) {
        if (!mb_closure_member(c, is_bridge, file, perms.req[i]) || c->stopped) continue;
        if (!(stem = sh_textn(perms.req[i], strlen(perms.req[i]) - 5))) {
            mb_error(c->b, "out of memory");
            c->stopped = 1;
            break;
        }
        mb_closure_unit(c, is_bridge, file, program, stem, perms.req[i]);
        free(stem);
    }
    for (i = 0; i < perms.n; i++) free(perms.req[i]);
    free(perms.req);
    free(program);
}

static void mb_closure_need(mb_closure *c, int is_bridge, size_t file, size_t k)
{
    char *cand[SH_MB_NEED_REQUESTS];
    sh_mb_need need = mb_closure_src(c, is_bridge, file)->needs[k];
    int n = sh_mb_need_requests(need.type, need.name, cand, SH_MB_NEED_REQUESTS), held;
    if (n <= 0) return;
    held = mb_closure_offer(c, is_bridge, file, &need, cand, n);
    if (c->stopped) { sh_mb_requests_free(cand, n); return; }
    if (_stricmp(need.type, "renderProg") == 0) {
        char *name = mb_strdup(need.name);   /* the files array may move while the closure grows */
        if (name) mb_closure_program(c, is_bridge, file, name);
        else { mb_error(c->b, "out of memory"); c->stopped = 1; }
        free(name);
    } else if (strcmp(need.type, "swf") == 0) {
        /* The movie's atlas travels with it (sh_mb_need_companions). */
        char *with[SH_MB_NEED_REQUESTS];
        int wn = sh_mb_need_companions(need.type, need.name, with, SH_MB_NEED_REQUESTS), wi;
        for (wi = 0; wi < wn && !c->stopped; wi++) (void)mb_closure_offer(c, is_bridge, file, &need, &with[wi], 1);
        sh_mb_requests_free(with, wn);
    } else if (strcmp(need.type, "model") == 0) {
        /* A static or brush model placed directly without an entityDef still needs its cooked clip mesh. */
        char *cm[SH_MB_NEED_REQUESTS];
        int cn = sh_mb_need_requests("cm", need.name, cm, SH_MB_NEED_REQUESTS);
        if (cn > 0) {
            sh_mb_need cm_need;
            cm_need.type = "cm";
            cm_need.name = need.name;
            (void)mb_closure_offer(c, is_bridge, file, &cm_need, cm, cn);
            sh_mb_requests_free(cm, cn);
        }
    } else if (!held && strcmp(need.type, "image") == 0) {
        /* No standalone image: a transparency or decal atlas of that name. */
        char *atlas[2];
        atlas[0] = mb_binary_name("generated", "transsortatlas", need.name, "bimage");
        atlas[1] = mb_binary_name("generated", "decalatlas", need.name, "bimage");
        if (atlas[0] && atlas[1]) mb_closure_offer(c, is_bridge, file, &need, atlas, 2);
        free(atlas[0]);
        free(atlas[1]);
    }
    sh_mb_requests_free(cand, n);
}

/* The walk itself: every need of every file, the files it adds walked in turn. 0 when the stock operations are not
 * bound (nothing walked). `estimate` 1 counts the build's manifest toward its size bound. */
static int mb_closure_walk(mb_closure *c, sh_mb_bundle *b, const sh_mb_resolver *r, const wchar_t *root, int estimate)
{
    size_t i, bi, k, len = 0;
    char *text;
    memset(c, 0, sizeof *c);
    c->b = b;
    c->r = r;
    c->root = root;
    c->ops = mb_stock();
    if (!c->ops || !c->ops->container || !c->ops->identify || !c->ops->read) return 0;
    c->cap = b->file_count + 64;
    c->by_req = (size_t *)malloc(sizeof(size_t) * c->cap);
    if (!c->by_req) { mb_error(b, "out of memory"); return 0; }
    for (i = 0; i < b->file_count; i++) c->by_req[c->n++] = i;
    qsort_s(c->by_req, c->n, sizeof *c->by_req, mb_by_request_cmp, b);
    if (estimate) {
        text = mb_emit(b, 1, &len);
        c->manifest = len + SH_MB_HASH_HEX + 20;
        free(text);
    }
    /* The bundle and any shared snap_gameresources bridge decls grow while walked: drain both queues. */
    i = 0;
    bi = 0;
    while (!c->stopped && (i < b->file_count || bi < c->nbridges)) {
        while (i < b->file_count && !c->stopped) {
            for (k = 0; k < b->files[i].need_count && !c->stopped; k++) mb_closure_need(c, 0, i, k);
            i++;
        }
        while (bi < c->nbridges && !c->stopped) {
            for (k = 0; k < c->bridges[bi].need_count && !c->stopped; k++) mb_closure_need(c, 1, bi, k);
            bi++;
        }
    }
    free(c->by_req);
    c->by_req = NULL;
    for (i = 0; i < c->vt_n; i++) free(c->vt_rows[i]);
    free(c->vt_rows);
    c->vt_rows = NULL;
    for (i = 0; i < c->nprograms; i++) free(c->programs[i]);
    free(c->programs);
    c->programs = NULL;
    for (bi = 0; bi < c->nbridges; bi++) {
        sh_mb_file *bf = &c->bridges[bi];
        for (k = 0; k < bf->need_count; k++) { free(bf->needs[k].type); free(bf->needs[k].name); }
        free(bf->needs);
        free(bf->path);
        free(bf->request);
        free(bf->stock_source);
        free(bf->ptype);
        free(bf->pname);
    }
    free(c->bridges);
    c->bridges = NULL;
    return 1;
}

/* The probes of a name a map spells: every kind of DOOM file a map's entity can name (its inherit, the values
 * the Assets tab writes, and component or gameplay decl overrides written in Entity State). */
static const char *const mb_stock_probe_types[] = {
    "entityDef", "material", "model", "md6Def", "discreteAnimation", "staticParticleModel", "cm",
    "particle", "fx", "sound", "image", "swf", "env", "animWeb", "breakable", "ribbon",
    "damage", "projectile", "weapon", "ammo", "lootDrop", "articulatedFigure", "statusEffect",
    "explosion", "ebolt", "flare", "table", "skins", "goreGraph", "gorewounds", "syncInteractions",
    "renderParm", "renderProg", "actorModifier", "advancedScreenViewShake", "aiBehavior",
    "aiMovementGraph", "AIPainGraph", "aiPositioningParms", "aiSensorySettings", "aiThreatManagement",
    "aiTurnParms", "attackGraph", "boostPack", "entityDamage", "faction", "gameDifficulty",
    "goreBehavior", "inventoryItem", "outlines", "perks", "projectileImpactEffect", "rumble",
    "spawnInfluencer", "targeting", "throwable", "trackingParms", "twitchPain", "upgrade",
    "propArcadeMode", "propAttribs", "propBecomeDemon", "propBecomeDemonThink", "propBillboard",
    "propBreakable", "propCoopAmmo", "propCoopBackpack", "propCoopRotateBob", "propDamage",
    "propHealth", "propIncomingDemon", "propItem", "propMoveable", "propStatusEffect",
    "propThinkFreezeTag", "propThinkSoulDrop", "propUniversalAmmo", "propUseFreezeTag", "propUseSoulDrop",
    NULL
};

void sh_mb_stock_ptrs_free(sh_mb_stock_ptr *p, size_t count)
{
    size_t i;
    for (i = 0; p && i < count; i++) free(p[i].path);
    free(p);
}

static int mb_stock_ptr_cmp(const void *a, const void *b)
{
    return strcmp(((const sh_mb_stock_ptr *)a)->path, ((const sh_mb_stock_ptr *)b)->path);
}

/* Native palette entries, modules and loadout choices already work in an unmodified map.
 * Their definitions can mention campaign variants which the native placement never loads.
 * A placed asset (for example a model on Unknown) is a separate root and still walks its dependencies. */
static int mb_native_placement(const char *name)
{
    static const char *const types[] = { "entityDef", "snapEditorEntityDef", "snapModuleInfo", "weapon" };
    const sh_mb_stock_ops *ops = mb_stock();
    char where[32];
    if (!ops || !ops->container) return 0;
    if (mb_ends(name, ".decl")) {
        char type[SH_MB_TYPE_CAP], *logical = NULL;
        if (!sh_mb_logical_name(name, type, &logical)) return 0;
        free(logical);
        int placement = !_stricmp(type, "snapModule");
        for (size_t i = 0; i < sizeof types / sizeof types[0]; i++)
            if (!_stricmp(type, types[i])) placement = 1;
        return placement && ops->container(ops->context, name, NULL, where, sizeof where) == SH_MB_STOCK_OK &&
               !mb_snapmap_unavailable(ops, name, where);
    }
    for (size_t i = 0; i < sizeof types / sizeof types[0]; i++) {
        char *path = NULL;
        if (!sh_mb_need_requests(types[i], name, &path, 1)) continue;
        int resident = ops->container(ops->context, path, NULL, where, sizeof where) == SH_MB_STOCK_OK &&
                       !mb_snapmap_unavailable(ops, path, where);
        free(path);
        if (resident) return 1;
    }
    return 0;
}

void sh_mb_stock_field(const char *field, size_t length, int list, const char *value,
                       void (*take)(void *, char *), void *context)
{
    const sh_mb_stock_ops *ops = mb_stock();
    const char *type = mb_entity_field_type(field, length, list, 0);
    if (!type || !ops || !ops->container || !mb_native_placement(value)) return;
    for (size_t i = 0; type; type = mb_entity_field_type(field, length, list, ++i)) {
        char *requests[SH_MB_NEED_REQUESTS], where[32];
        /* RenderModelInfo accepts a model definition or a static mesh at its authored spelling. */
        if (!strcmp(type, "anyModel")) type = mb_ends(value, ".md6") ? "md6Def" : "model";
        int count = sh_mb_need_requests(type, value, requests, SH_MB_NEED_REQUESTS);
        for (int k = 0; k < count; k++) {
            if (_stricmp(value, requests[k]) && !mb_native_placement(requests[k]) &&
                ops->container(ops->context, requests[k], NULL, where, sizeof where) == SH_MB_STOCK_OK)
                take(context, requests[k]);
            else free(requests[k]);
        }
    }
}

static int mb_stock_closure(const char *name, sh_mb_stock_ptr **out, size_t *count, char **why, int historical)
{
    sh_mb_bundle b;
    sh_mb_file *seed;
    sh_mb_stock_ptr *p = NULL;
    mb_closure c;
    size_t i, n = 0, cap = 0;
    int t, ok = 0;
    if (why) *why = NULL;
    if (out) *out = NULL;
    if (count) *count = 0;
    if (!name || !name[0] || !out || !count) { if (why) *why = sh_text("no name was given"); return 0; }
    if (!historical && mb_native_placement(name)) return 1;
    memset(&b, 0, sizeof b);
    strcpy_s(b.id, sizeof b.id, "stock");
    /* One file of no path the game knows, needing the name as every kind it can be: the walk adds what only the
     * campaign's archive holds and walks its needs in turn, exactly as a build's campaign closure does. */
    if (!(seed = mb_add_file(&b)) || !(seed->path = mb_strdup("stock")) || !(seed->request = mb_strdup(""))) goto oom;
    if (!historical && mb_starts(name, "generated/decls/") && mb_ends(name, ".decl")) {
        char type[SH_MB_TYPE_CAP], *logical = NULL;
        if (sh_mb_logical_name(name, type, &logical)) {
            int added = mb_add_need(seed, type, logical, strlen(logical));
            free(logical);
            if (!added) goto oom;
        }
    } else {
        for (t = 0; mb_stock_probe_types[t]; t++)
            if (!mb_add_need(seed, mb_stock_probe_types[t], name, strlen(name))) goto oom;
    }
    if (!mb_closure_walk(&c, &b, NULL, NULL, 0)) {
        if (why) *why = sh_text(b.errors ? sh_mb_first_cause(&b) : "the game's files cannot be read");
        goto done;
    }
    if (b.errors) { if (why) *why = sh_text(sh_mb_first_cause(&b)); goto done; }
    for (i = 0; i < b.file_count; i++) {
        const sh_mb_file *f = &b.files[i];
        char where[32] = "";
        if (!f->closure || !f->request || strlen(f->blob) != SH_MB_HASH_HEX) continue;
        if (c.ops->container(c.ops->context, f->request, f->blob, where, sizeof where) != SH_MB_STOCK_OK) {
            if (why) *why = sh_textf("the game's file %s cannot be read", f->request);
            goto done;
        }
        if (n == cap) {
            size_t next = cap ? cap * 2 : 16;
            sh_mb_stock_ptr *g = (sh_mb_stock_ptr *)realloc(p, next * sizeof *g);
            if (!g) goto oom;
            p = g;
            cap = next;
        }
        memset(&p[n], 0, sizeof p[n]);
        if (!(p[n].path = mb_strdup(f->request))) goto oom;
        strcpy_s(p[n].sha256, sizeof p[n].sha256, f->blob);
        strcpy_s(p[n].source, sizeof p[n].source, where);
        p[n].size = f->size;
        n++;
    }
    if (n > 1) qsort(p, n, sizeof *p, mb_stock_ptr_cmp);
    ok = 1;
    goto done;
oom:
    if (why) { free(*why); *why = sh_text("out of memory"); }
done:
    sh_mb_free(&b);
    if (ok) { *out = p; *count = n; }
    else sh_mb_stock_ptrs_free(p, n);
    return ok;
}

int sh_mb_stock_closure(const char *name, sh_mb_stock_ptr **out, size_t *count, char **why)
{
    return mb_stock_closure(name, out, count, why, 0);
}

int sh_mb_stock_closure_legacy(const char *name, sh_mb_stock_ptr **out, size_t *count, char **why)
{
    return mb_stock_closure(name, out, count, why, 1);
}

void mb_close_campaign(sh_mb_bundle *b, const sh_mb_resolver *r, const wchar_t *root)
{
    mb_closure c;
    if (!mb_closure_walk(&c, b, r, root, 1)) return;
    if (c.borrowed > c.derived)
        mb_note(b, "%u game file%s borrowed for completeness: campaign content a served decl needs, which SnapMap does "
                "not load on its own (first %s)", c.borrowed - c.derived, c.borrowed - c.derived == 1 ? "" : "s", c.first);
    if (c.derived)
        mb_note(b, "%u file%s of Snapmap+'s own render programs, which a material names, made from the game's own "
                "programs on this computer (first %s)", c.derived, c.derived == 1 ? "" : "s", c.first_derived);
    qsort(b->files, b->file_count, sizeof(sh_mb_file), mb_file_cmp);
}

/* ------------------------------------------------- scripts at build ---- */

/* The event words of on.<event>(name, ...) that bind an entityDef, in the
 * order the builder block lists them. */
static const char *const mb_script_events[] = { "spawn", "think", "remove", "damage", "death", "animation", "pain",
                                                 "projectile", "frame_event", NULL };


void mb_scripts_free(mb_scripts *s)
{
    size_t i;
    for (i = 0; i < s->n; i++) { free(s->u[i].name); free(s->u[i].file); free(s->u[i].call); }
    free(s->u);
    for (i = 0; i < s->nhooks; i++) free(s->hooks[i]);
    free(s->hooks);
    memset(s, 0, sizeof *s);
}

static void mb_script_use_cb(void *context, int what, const char *event, const char *name, size_t len, int line)
{
    mb_scripts *s = (mb_scripts *)context;
    mb_script_use *u;
    unsigned k;
    int kind = what & 0xff;
    if (kind == SH_MB_SCRIPT_MAP) return;
    if (kind == SH_MB_SCRIPT_HOOK) {
        size_t i;
        char **grown;
        for (i = 0; i < s->nhooks; i++) if (!strcmp(s->hooks[i], event)) return;
        if (!(grown = (char **)realloc(s->hooks, (s->nhooks + 1) * sizeof *grown))) { s->oom = 1; return; }
        s->hooks = grown;
        if (!(grown[s->nhooks] = mb_strdup(event))) { s->oom = 1; return; }
        s->nhooks++;
        return;
    }
    /* A name computed while running is the runtime's to check; a computed uses() is said (mb_scripts_finish). */
    if ((what & SH_MB_SCRIPT_DYNAMIC) && kind == SH_MB_SCRIPT_ASSET) return;
    if ((what & SH_MB_SCRIPT_DYNAMIC) && kind != SH_MB_SCRIPT_USES && kind != SH_MB_SCRIPT_OWNS) {
        /* A module chosen while running is the runtime's to check. */
        if (kind != SH_MB_SCRIPT_REQUIRE) s->dynamic++;
        return;
    }
    if (s->n == s->cap) {
        size_t cap = s->cap ? s->cap * 2 : 32;
        mb_script_use *grown = (mb_script_use *)realloc(s->u, cap * sizeof *grown);
        if (!grown) { s->oom = 1; return; }
        s->u = grown;
        s->cap = cap;
    }
    u = &s->u[s->n];
    memset(u, 0, sizeof *u);
    u->what = kind;
    u->native = (what & SH_MB_SCRIPT_NATIVE) != 0;
    for (k = 0; kind == SH_MB_SCRIPT_BIND && mb_script_events[k]; k++)
        if (!strcmp(event, mb_script_events[k])) u->events = 1u << k;
    u->name = name ? mb_strndup(name, len) : NULL;
    u->file = mb_strdup(s->cur);
    u->call = kind == SH_MB_SCRIPT_ASSET ? mb_strdup(event) : NULL;
    if ((name && !u->name) || !u->file || (kind == SH_MB_SCRIPT_ASSET && !u->call)) {
        free(u->name);
        free(u->file);
        free(u->call);
        s->oom = 1;
        return;
    }
    u->line = line;
    s->n++;
}

/* One of DOOM's own decls a script names is a need of the script, so the build brings what SnapMap does not load
 * on its own (mb_close_campaign) and a unit that carries the script points to it. Only a name DOOM holds is
 * recorded: a name it lacks is the runtime's to refuse, where the script's own line says so. With no type the
 * call gives none (a native("<name>") kept for later), and every decl type DOOM has that name under is a need. */
static void mb_script_game_need(sh_mb_bundle *b, sh_mb_file *f, const sh_mb_resolver *r, const char *type,
                                const char *name)
{
    size_t n = strlen(name), k;
    if (!r || !r->stock || !n) return;
    if (type) {
        char *cand[SH_MB_NEED_REQUESTS];
        int got = sh_mb_need_requests(type, name, cand, SH_MB_NEED_REQUESTS), i, held = 0;
        for (i = 0; i < got && !held; i++) held = r->stock(r->stock_context, cand[i]) == 1;
        sh_mb_requests_free(cand, got);
        if (held && !mb_add_need(f, type, name, n)) mb_error(b, "out of memory");
        return;
    }
    if (sh_mb_is_map_material_decl(name)) {
        char *request = mb_strdup(name);
        if (!request) { mb_error(b, "out of memory"); return; }
        mb_lower(request);
        if (r->stock(r->stock_context, request) == 1 && !mb_add_need(f, "material", name, n))
            mb_error(b, "out of memory");
        free(request);
        return;
    }
    for (k = 0; k < MB_DECL_TYPES_COUNT; k++) {
        char *request = sh_textf("generated/decls/%s/%s.decl", MB_DECL_TYPES[k].folder, name);
        if (!request) { mb_error(b, "out of memory"); return; }
        mb_lower(request);
        if (r->stock(r->stock_context, request) == 1 && !mb_add_need(f, MB_DECL_TYPES[k].type, name, n))
            mb_error(b, "out of memory");
        free(request);
    }
}

/* What a script's asset calls give the build: DOOM's decls as needs, and the events it posts for the stock-bank
 * question (registries "banks"; an event the mod's own bank holds is the mod's, and asking costs nothing). The
 * mod's own names are the closure's to reach (modunit.c). */
static void mb_script_asset(sh_mb_bundle *b, sh_mb_file *f, const sh_mb_resolver *r, const mb_script_use *u)
{
    const char *call = u->call, *type = NULL;
    int event = 0, any = 0;
    if (!strcmp(call, "sound")) event = u->native;
    else if (!strcmp(call, "audio.post_event")) event = 1;
    else if (!strcmp(call, "spawn") || !strcmp(call, "play_effect") || !strcmp(call, "enemy.bind")) type = "entityDef";
    else if (!strcmp(call, "weapon.register")) type = "weapon";
    else if (!strcmp(call, "hud.image") || !strcmp(call, "hud.image_rot")) type = "material";
    else if (!strncmp(call, "decl ", 5)) { if (!(type = sh_mb_decl_type(call + 5, strlen(call + 5)))) return; }
    else if (!strcmp(call, "native") || !strcmp(call, "decl")) any = 1;
    else return;                                           /* audio.play_wav, audio.play_speech: the mod's own files */
    if (event) {
        mb_need_ctx nc = { f, 0, b };
        mb_need_cb(&nc, MB_SOUND_EVENT, u->name, strlen(u->name));
        if (nc.oom) mb_error(b, "out of memory");
        return;
    }
    /* weapon.register takes a weapon's full name, DOOM's or the mod's, with no native() */
    if (!u->native && strcmp(call, "weapon.register")) return;
    mb_script_game_need(b, f, r, any ? NULL : type, u->name);
}

/* Well-formed UTF-8 (no overlong form, surrogate or code point past U+10FFFF). */
static int mb_utf8_ok(const unsigned char *t, size_t n)
{
    size_t i = 0;
    while (i < n) {
        unsigned char c = t[i];
        size_t k, more;
        unsigned long cp;
        if (c < 0x80) { i++; continue; }
        if (c >= 0xC2 && c <= 0xDF) { more = 1; cp = c & 0x1Fu; }
        else if (c >= 0xE0 && c <= 0xEF) { more = 2; cp = c & 0x0Fu; }
        else if (c >= 0xF0 && c <= 0xF4) { more = 3; cp = c & 0x07u; }
        else return 0;
        if (i + more >= n) return 0;
        for (k = 1; k <= more; k++) {
            if ((t[i + k] & 0xC0) != 0x80) return 0;
            cp = (cp << 6) | (t[i + k] & 0x3Fu);
        }
        if ((more == 2 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) || (more == 3 && (cp < 0x10000 || cp > 0x10FFFF)))
            return 0;
        i += more + 1;
    }
    return 1;
}

/* A script message: "scripts\x.lua line N: what. Todo." (without the line
 * when there is none), as the runtime's stop line words a file and line. */
static void mb_script_error(sh_mb_bundle *b, const char *file, int line, const char *what, const char *todo)
{
    char *where = line > 0 ? sh_textf("%s line %d", file, line) : mb_strdup(file);
    char first[8];
    if (!where) { mb_error(b, "out of memory"); return; }
    if (todo && todo[0]) {
        first[0] = (char)toupper((unsigned char)todo[0]);
        first[1] = 0;
        mb_error(b, "%s: %s. %s%s.", where, what, first, todo + 1);
    } else {
        mb_error(b, "%s: %s.", where, what);
    }
    free(where);
}

/* One script's text: the checks of modbundle.h, the compile check, then the
 * static pass (only for a file that compiles). */
void mb_script_file(sh_mb_bundle *b, size_t fi, const unsigned char *text, size_t len, mb_scripts *s,
                           const sh_mb_resolver *r)
{
    sh_mb_file *f = &b->files[fi];
    size_t before = s->n, k;
    sh_mb_script_check_fn check = g_mb_script_check;
    char *file, *what = NULL, *todo = NULL;
    int line = 0;
    if (!(file = sh_mb_script_file_name(f->request))) { mb_error(b, "out of memory"); return; }
    if (len >= 4 && !memcmp(text, "\x1bLua", 4)) {
        mb_script_error(b, file, 0, "the file is compiled Lua, not script text", "put the .lua source text in the file");
    } else if (memchr(text, 0, len) || !mb_utf8_ok(text, len)) {
        mb_script_error(b, file, 0, "the file is not UTF-8 text", "save it as UTF-8 text");
    } else if (!check) {
        mb_script_error(b, file, 0, "the file cannot be checked by this program", "build the mod in Snapmap+");
    } else if (!check(file, sh_mb_script_request(f->request, NULL, NULL) == SH_MB_SCRIPT_ENTRY, (const char *)text, len,
                      &line, &what, &todo)) {
        mb_script_error(b, file, line, what && what[0] ? what : "does not compile", todo);
    } else {
        s->cur = file;
        sh_mb_script_scan((const char *)text, len, mb_script_use_cb, s);
        s->cur = NULL;
        if (sh_script_node_registers_input((const char *)text, len)) s->node = 1;
        for (k = before; k < s->n; k++)
            if (s->u[k].what == SH_MB_SCRIPT_ASSET) mb_script_asset(b, f, r, &s->u[k]);
        if (f->need_count) qsort(f->needs, f->need_count, sizeof(sh_mb_need), mb_need_cmp);
    }
    free(what);
    free(todo);
    free(file);
}

/* A use's name with this mod's own "mods/<salt>/" taken off: the
 * mod-relative name (points into name); NULL when it names another mod's
 * namespace. */
static const char *mb_script_own_name(const sh_mb_bundle *b, const char *name)
{
    size_t sl = strlen(b->id);
    if (_strnicmp(name, "mods/", 5) != 0) return name;
    if (_strnicmp(name + 5, b->id, sl) != 0 || name[5 + sl] != '/' || !name[6 + sl]) return NULL;
    return name + 6 + sl;
}

static int mb_script_name_cmp(const void *a, const void *b)
{
    const char *x = *(const char *const *)a, *y = *(const char *const *)b;
    int c = _stricmp(x, y);
    return c ? c : strcmp(x, y);
}

/* Sorted, one of each spelling without case, as a JSON array member. */
static void mb_script_put_names(mb_buf *o, const char *key, char **names, size_t n)
{
    size_t i;
    int first = 1;
    if (!n) return;
    qsort(names, n, sizeof(char *), mb_script_name_cmp);
    mb_puts(o, ",\"");
    mb_puts(o, key);
    mb_puts(o, "\":[");
    for (i = 0; i < n; i++) {
        if (i && !_stricmp(names[i - 1], names[i])) continue;
        if (!first) mb_put(o, ",", 1);
        first = 0;
        mb_put_jcstr(o, names[i]);
    }
    mb_put(o, "]", 1);
}

static int mb_script_entity_owned(const sh_mb_bundle *b, const char *rel)
{
    size_t i, sl = strlen(b->id);
    for (i = 0; i < b->file_count; i++) {
        const char *p = b->files[i].pname;
        if (b->files[i].ptype && p && !_stricmp(b->files[i].ptype, "entityDef") && !_strnicmp(p, "mods/", 5) &&
            !_strnicmp(p + 5, b->id, sl) && p[5 + sl] == '/' && !_stricmp(p + 6 + sl, rel))
            return 1;
    }
    return 0;
}

/* The mod's scripts as one: the per-mod caps, each literal require and name
 * checked against the mod's own files, and the builder block's "scripts". */
void mb_scripts_finish(sh_mb_bundle *b, const mb_req_index *own, mb_scripts *s)
{
    char **ent = NULL, **in = NULL, **outn = NULL;
    unsigned *ev = NULL;
    size_t nent = 0, nin = 0, nout = 0, i, k;
    mb_buf o = {0};
    char num[64];
    b->script_files = s->files;
    if (!s->files) return;
    if (s->oom) { mb_error(b, "out of memory"); return; }
    ent = (char **)calloc(s->n + 1, sizeof(char *));
    ev = (unsigned *)calloc(s->n + 1, sizeof(unsigned));
    in = (char **)calloc(s->n + 1, sizeof(char *));
    outn = (char **)calloc(s->n + 1, sizeof(char *));
    if (!ent || !ev || !in || !outn) { mb_error(b, "out of memory"); goto done; }
    for (i = 0; i < s->n; i++) {
        const mb_script_use *u = &s->u[i];
        const char *file = u->file, *rel;
        char *what = NULL;
        if (u->what == SH_MB_SCRIPT_ASSET) continue;
        if (u->what == SH_MB_SCRIPT_USES) {
            /* a prefix the closure follows (modunit.c); one the build cannot read does nothing, which is said */
            if (!u->name || !u->name[0])
                mb_warn(b, "%s line %d: uses() does nothing here, because its prefix is not written out: Snapmap+ reads "
                        "it without running the script. Write the prefix in quotes, as uses(\"effects/boss_\")", file,
                        u->line);
            continue;
        }
        if (u->what == SH_MB_SCRIPT_OWNS) {
            /* the object a script belongs to (modunit.c); one the build cannot read owns nothing, which is said */
            if (!u->name || !u->name[0])
                mb_warn(b, "%s line %d: owns() does nothing here, because its object is not written out: Snapmap+ reads "
                        "it without running the script. Write the object's name in quotes, as owns(\"entities/tyrant\")",
                        file, u->line);
            else if (!b->from_unit) {
                long index = sh_mb_script_owner(b, u->name, 0);
                if (index < 0)
                    mb_warn(b, "%s line %d: owns(\"%s\") names %s, so use the exact path of an object in this mod",
                            file, u->line, u->name, index == -2 ? "more than one object" : "a missing object");
            }
            continue;
        }
        if (u->what == SH_MB_SCRIPT_REQUIRE) {
            size_t n = strlen(u->name), c;
            int ok = n > 0;
            char *req;
            for (c = 0; ok && c < n; c++) ok = mb_script_name_char(u->name[c]);
            if (!ok) {
                what = sh_textf("\"require\" was given \"%s\", which is not a file of this mod's scripts\\lib", u->name);
                mb_script_error(b, file, u->line, what ? what : "out of memory", "use the file's name in scripts\\lib "
                                "without folders or \".lua\", as require(\"fsm\") for scripts\\lib\\fsm.lua; a script "
                                "loads only its own mod's files");
                free(what);
                continue;
            }
            if (!(req = sh_textf("mods/%s/scripts/lib/%s.lua", b->id, u->name))) { mb_error(b, "out of memory"); goto done; }
            mb_lower(req);
            /* one of the mod's own files, else one of the libraries Snapmap+ ships (script_sdk.h) */
            if (!mb_req_has(own, req) && !mb_sdk_lib(u->name)) {
                what = sh_textf("\"require\" found no scripts\\lib\\%s.lua in this mod", u->name);
                mb_script_error(b, file, u->line, what ? what : "out of memory", "add the file to scripts\\lib or "
                                "correct the name; a script loads only its own mod's files");
                free(what);
            }
            free(req);
            continue;
        }
        if (!(rel = mb_script_own_name(b, u->name))) {
            what = sh_textf("\"%s\" is another mod's name", u->name);
            mb_script_error(b, file, u->line, what ? what : "out of memory",
                            "name this mod's own content by its path inside the mod, as \"ai/imp\"");
            free(what);
            continue;
        }
        if (u->what == SH_MB_SCRIPT_BIND) {
            for (k = 0; k < nent && _stricmp(ent[k], rel); k++) {}
            if (k == nent) {
                if (!mb_script_entity_owned(b, rel)) {
                    const char *word = "spawn";
                    unsigned e;
                    for (e = 0; mb_script_events[e]; e++) if (u->events == 1u << e) word = mb_script_events[e];
                    mb_warn(b, "%s line %d: this mod has no entityDef \"%s\" for on.%s; check the name", file, u->line,
                            rel, word);
                }
                if (!(ent[nent] = mb_strdup(rel))) { mb_error(b, "out of memory"); goto done; }
                nent++;
            }
            ev[k] |= u->events;
        } else if (u->what == SH_MB_SCRIPT_INPUT) {
            if (!(in[nin++] = mb_strdup(rel))) { mb_error(b, "out of memory"); goto done; }
        } else if (u->what == SH_MB_SCRIPT_OUTPUT) {
            if (!(outn[nout++] = mb_strdup(rel))) { mb_error(b, "out of memory"); goto done; }
        }
    }
    _snprintf_s(num, sizeof num, _TRUNCATE, "{\"files\":%u", s->files);
    mb_puts(&o, num);
    if (nent) {
        /* Sort the names with their events. */
        for (i = 1; i < nent; i++) {
            char *nm = ent[i];
            unsigned e = ev[i];
            k = i;
            while (k > 0 && mb_script_name_cmp(&ent[k - 1], &nm) > 0) { ent[k] = ent[k - 1]; ev[k] = ev[k - 1]; k--; }
            ent[k] = nm;
            ev[k] = e;
        }
        mb_puts(&o, ",\"entities\":[");
        for (i = 0; i < nent; i++) {
            unsigned e;
            int first = 1;
            if (i) mb_put(&o, ",", 1);
            mb_puts(&o, "{\"name\":");
            mb_put_jcstr(&o, ent[i]);
            mb_puts(&o, ",\"events\":[");
            for (e = 0; mb_script_events[e]; e++) {
                if (!(ev[i] & (1u << e))) continue;
                if (!first) mb_put(&o, ",", 1);
                first = 0;
                mb_put_jcstr(&o, mb_script_events[e]);
            }
            mb_puts(&o, "]}");
        }
        mb_put(&o, "]", 1);
    }
    mb_script_put_names(&o, "hooks", s->hooks, s->nhooks);
    mb_script_put_names(&o, "inputs", in, nin);
    mb_script_put_names(&o, "outputs", outn, nout);
    if (s->node) mb_puts(&o, ",\"node\":true");
    if (s->dynamic) {
        _snprintf_s(num, sizeof num, _TRUNCATE, ",\"dynamic\":%u", s->dynamic);
        mb_puts(&o, num);
    }
    mb_put(&o, "}", 1);
    if (o.oom) { free(o.p); mb_error(b, "out of memory"); goto done; }
    {
        /* Canonical (keys in byte order), as a load of the block reads it. */
        mpj *parsed = mb_json_parse(o.p, o.n, NULL);
        mb_buf canon = {0};
        free(o.p);
        if (!parsed || !mb_json_canon(parsed, &canon, NULL) || canon.oom) {
            mpj_free(parsed);
            free(canon.p);
            mb_error(b, "out of memory");
            goto done;
        }
        mpj_free(parsed);
        free(b->scripts);
        b->scripts = canon.p;
    }
    mb_note(b, "carries %u script file%s; a build with scripts is never sliced", s->files, s->files == 1 ? "" : "s");
done:
    for (i = 0; ent && i < nent; i++) free(ent[i]);
    for (i = 0; in && i < nin; i++) free(in[i]);
    for (i = 0; outn && i < nout; i++) free(outn[i]);
    free(ent);
    free(ev);
    free(in);
    free(outn);
}

const char *const mb_campaign_cvars[] = { "g_useResourceBlackList", "g_useImageBlackList" };

size_t mb_cvar_index(const mpj *obj, const char *name)
{
    int i;
    for (i = 0; obj && i < obj->n; i++)
        if (mb_ieq_n(obj->keys[i], obj->klens[i], name)) return (size_t)i;
    return SIZE_MAX;
}

int mb_cvar_ownership(const mpj *identity, char **text)
{
    const mpj *history = mpj_get(identity, "campaign_cvars");
    mb_buf json = {0};
    size_t i, found = 0;
    int k;
    *text = NULL;
    if (!history) return 1;
    if (history->type != MPJ_OBJ || history->n > 2) return 0;
    for (k = 0; k < 2; k++) {
        char number[32];
        size_t len = 0;
        i = mb_cvar_index(history, mb_campaign_cvars[k]);
        if (i == SIZE_MAX) continue;
        if (history->items[i]->type != MPJ_NULL &&
            !mb_req_value(history->items[i], history->keys[i], number, sizeof number, &len, NULL)) return 0;
        found++;
    }
    if ((int)found != history->n) return 0;
    if (found && !mb_json_canon(history, &json, NULL)) { free(json.p); return 0; }
    *text = json.p;
    return 1;
}

int mb_uses_campaign(const sh_mb_bundle *b)
{
    size_t i;
    for (i = 0; i < b->file_count; i++)
        if (b->files[i].closure || b->files[i].cls == SH_MB_CLASS_SURFACE) return 1;
    return 0;
}


int mb_read_completed_requirements(sh_mb_bundle *b, const char *text, size_t len)
{
    mpj *doc = text ? mb_json_parse(text, len, NULL) : NULL;
    const mpj *req = mpj_get(doc, "requirements");
    char *settings = req ? mb_requirements(req, NULL) : NULL;
    int ok = doc && (!req || settings);
    mpj_free(doc);
    if (!ok) { mb_error(b, "cannot record the detected console settings in mod.json"); return 0; }
    free(b->requirements);
    b->requirements = settings;
    return 1;
}

/* A native/ file whose bytes are DOOM's own is a pointer, never carried, and the build says the mod does not
 * need it, but only where that is true: content SnapMap sees (snap_gameresources, a loose file) or campaign
 * content another file of the mod names (the closure finds it). A campaign file nothing names is what makes
 * it reach SnapMap, so it is needed. */
void mb_warn_native_same(sh_mb_bundle *b)
{
    size_t i, j, k;
    for (i = 0; i < b->file_count; i++) {
        const sh_mb_file *f = &b->files[i];
        char where[32] = "";
        int unneeded = 0;
        if (!f->stock || f->absent || !f->path || !mb_starts(f->path, SH_MA_NATIVE)) continue;
        if (f->stock_source && sh_mb_stock_container(f->stock_source, f->blob, where, sizeof where) &&
            !mb_snapmap_unavailable(mb_stock(), f->stock_source, where))
            unneeded = 1;
        for (j = 0; !unneeded && f->ptype && f->pname && j < b->file_count; j++) {
            const sh_mb_file *g = &b->files[j];
            if (j == i) continue;
            for (k = 0; k < g->need_count && !unneeded; k++)
                unneeded = g->needs[k].type && g->needs[k].name && !_stricmp(g->needs[k].type, f->ptype) &&
                           !_stricmp(g->needs[k].name, f->pname);
        }
        if (unneeded) mb_warn(b, "%s is the same as DOOM's own file, so the mod does not need it.", f->path);
    }
}

/* A text of the mod that spells one of its names as the engine does (mods/<salt>/x): served as written, it
 * breaks when the mod gets another salt, so the build says to write the name by its folder. One warning per
 * file, at the first such name; the namespace it spells counts for "spelled". */
void mb_spelled_text(sh_mb_bundle *b, const sh_mb_file *f, const unsigned char *t, size_t n, mb_spell *sp)
{
    size_t i, k, line = 1;
    mb_spell_at(sp, t, n, n);
    for (i = 0; i + 14 <= n; ++i) {
        if (t[i] == '\n') line++;
        if (memcmp(t + i, "mods/", 5) || t[i + 13] != '/' || (i && t[i - 1] != '"' && t[i - 1] != ' ' &&
                                                                t[i - 1] != '\t' && t[i - 1] != '(' && t[i - 1] != '='))
            continue;
        for (k = 0; k < 8 && mb_spell_salt_char(t[i + 5 + k], k == 0); ++k) {}
        if (k < 8 || strncmp((const char *)t + i + 5, b->id, 8)) continue;
        for (k = i + 14; k < n && (isalnum(t[k]) || t[k] == '_' || t[k] == '/' || t[k] == '.' || t[k] == '-'); ++k) {}
        mb_warn(b, "%s line %u writes %.*s, the engine's spelling of one of this mod's names; write it by the mod's "
                "folder for its kind (entities/, materials/, sounds/, ...) and Snapmap+ names it for the engine",
                f->path, (unsigned)line, (int)(k - i), (const char *)t + i);
        return;
    }
}

