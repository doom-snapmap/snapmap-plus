/* Built-in Vulkan and clustered-lighting corruption repairs (vanilla_vk.h). */
#include "vanilla_vk.h"
#include "vanilla_fixes.h"
#include "signatures.h"
#include "safe_read.h"
#ifndef SH_VANILLA_FIXES_PURE
#include "backend_log.h"
#include "hook.h"
#include "patch.h"
#endif
#include <windows.h>
#include <stdio.h>
#include <string.h>

/* ---- Constants ---- */

#define VF_VK_UBO_STOCK_BYTES   0x00400000u /* 4 MB stock ring */
#define VF_VK_UBO_EXPAND_BYTES  0x02000000u /* 32 MB (8x stock; fits inside 64 MB host-visible block) */

#define VF_SPIRV_MAGIC            0x07230203u
#define VF_SPIRV_OP_EXT_IMPORT    11u
#define VF_SPIRV_OP_EXT_INST      12u
#define VF_SPIRV_OP_CONSTANT      43u
#define VF_SPIRV_OP_CONST_COMP    44u
#define VF_SPIRV_OP_CONST_NULL    46u
#define VF_SPIRV_OP_FORD_NEQ      182u
#define VF_SPIRV_OP_FUNORD_NEQ    183u
#define VF_SPIRV_MAX_ID_BOUND     65536u
#define VF_GLSL450_FMIN           37u
#define VF_GLSL450_FMAX           40u

#define VF_CLUSTER_MAX_LIGHTS   0x400
#define VF_CLUSTER_MAX_SHAD_UBO 0x333
#define VF_CLUSTER_MAX_SHAD_SSB 0x400
#define VF_LIGHT_TYPE_ENVPROBE  3

/* ---- Endian helpers ---- */

static uint32_t vf_vk_be32(const unsigned char *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint32_t vf_vk_le32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void vf_vk_wr_le32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v & 0xffu);
    p[1] = (unsigned char)((v >> 8) & 0xffu);
    p[2] = (unsigned char)((v >> 16) & 0xffu);
    p[3] = (unsigned char)((v >> 24) & 0xffu);
}

/* ---- Angle 2: .bspirv OpFOrdNotEqual(182) -> OpFUnordNotEqual(183) + FMin/FMax const-first ---- */

static int vf_spirv_str_eq(const unsigned char *bytes, size_t max_bytes, const char *lit)
{
    size_t i = 0;
    while (i < max_bytes) {
        char c = (char)bytes[i];
        if (c != lit[i]) return 0;
        if (c == '\0') return 1;
        i++;
    }
    return 0;
}

static int vf_spirv_is_const(const uint32_t *bits, uint32_t id)
{
    return id < VF_SPIRV_MAX_ID_BOUND && (bits[id >> 5] & (1u << (id & 31u))) != 0u;
}

int sh_vanilla_vk_patch_bspirv(const unsigned char *orig, size_t orig_len,
                               unsigned char **out, size_t *out_len)
{
    uint32_t ver, code_size, bound;
    const unsigned char *code;
    size_t word_total, w;
    uint32_t glsl_ext_id = 0;
    uint32_t const_bits[VF_SPIRV_MAX_ID_BOUND / 32u];
    size_t hits = 0;
    unsigned char *dst;

    if (!out || !out_len) return 0;
    *out = NULL;
    *out_len = 0;
    if (!orig || orig_len < 36u) return 0;

    /* 16-byte big-endian DOOM .bspirv header: version(4), sourceHash, flags, codeSize. */
    ver = vf_vk_be32(orig);
    code_size = vf_vk_be32(orig + 12u);
    if (ver != 4u || (code_size & 3u) != 0 || (size_t)code_size != orig_len - 16u) return 0;

    code = orig + 16u;
    word_total = (size_t)code_size / 4u;
    if (word_total < 5u) return 0;
    if (vf_vk_le32(code) != VF_SPIRV_MAGIC || vf_vk_le32(code + 16u) != 0u) return 0;
    bound = vf_vk_le32(code + 12u);
    if (bound == 0u || bound > VF_SPIRV_MAX_ID_BOUND) return 0;

    memset(const_bits, 0, sizeof const_bits);

    /* Pass 1: validate the entire instruction stream, track constant SSA IDs, and count repairs. */
    w = 5u;
    while (w < word_total) {
        uint32_t word0 = vf_vk_le32(code + w * 4u);
        uint32_t wc = word0 >> 16;
        uint32_t op = word0 & 0xffffu;
        if (wc == 0u || w + (size_t)wc > word_total) return 0;

        if (op == VF_SPIRV_OP_EXT_IMPORT && wc >= 6u) {
            if (vf_spirv_str_eq(code + (w + 2u) * 4u, (size_t)(wc - 2u) * 4u, "GLSL.std.450"))
                glsl_ext_id = vf_vk_le32(code + (w + 1u) * 4u);
        } else if ((op == VF_SPIRV_OP_CONSTANT || op == VF_SPIRV_OP_CONST_COMP ||
                    op == VF_SPIRV_OP_CONST_NULL) && wc >= 3u) {
            uint32_t cid = vf_vk_le32(code + (w + 2u) * 4u);
            if (cid < VF_SPIRV_MAX_ID_BOUND)
                const_bits[cid >> 5] |= (1u << (cid & 31u));
        } else if (op == VF_SPIRV_OP_FORD_NEQ && wc == 5u) {
            hits++;
        } else if (op == VF_SPIRV_OP_EXT_INST && glsl_ext_id != 0u && wc == 7u) {
            uint32_t set_id = vf_vk_le32(code + (w + 3u) * 4u);
            uint32_t inst   = vf_vk_le32(code + (w + 4u) * 4u);
            if (set_id == glsl_ext_id && (inst == VF_GLSL450_FMIN || inst == VF_GLSL450_FMAX)) {
                uint32_t a = vf_vk_le32(code + (w + 5u) * 4u);
                uint32_t b = vf_vk_le32(code + (w + 6u) * 4u);
                if (!vf_spirv_is_const(const_bits, a) && vf_spirv_is_const(const_bits, b))
                    hits++;
            }
        }
        w += (size_t)wc;
    }
    if (w != word_total || hits == 0u) return 0;

    /* Pass 2: duplicate buffer (preserving big-endian sourceHash) and apply repairs in place. */
    dst = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, orig_len);
    if (!dst) return 0;
    memcpy(dst, orig, orig_len);

    w = 5u;
    while (w < word_total) {
        unsigned char *insn = dst + 16u + w * 4u;
        uint32_t word0 = vf_vk_le32(insn);
        uint32_t wc = word0 >> 16;
        uint32_t op = word0 & 0xffffu;
        if (op == VF_SPIRV_OP_FORD_NEQ && wc == 5u) {
            vf_vk_wr_le32(insn, (5u << 16) | VF_SPIRV_OP_FUNORD_NEQ);
        } else if (op == VF_SPIRV_OP_EXT_INST && glsl_ext_id != 0u && wc == 7u &&
                   vf_vk_le32(insn + 12u) == glsl_ext_id) {
            uint32_t inst = vf_vk_le32(insn + 16u);
            if (inst == VF_GLSL450_FMIN || inst == VF_GLSL450_FMAX) {
                uint32_t a = vf_vk_le32(insn + 20u);
                uint32_t b = vf_vk_le32(insn + 24u);
                if (!vf_spirv_is_const(const_bits, a) && vf_spirv_is_const(const_bits, b)) {
                    vf_vk_wr_le32(insn + 20u, b);
                    vf_vk_wr_le32(insn + 24u, a);
                }
            }
        }
        w += (size_t)wc;
    }

    *out = dst;
    *out_len = orig_len;
    return 1;
}

/* ---- Angle 4 helper: partition EnvProbes into candidate slots < 256 ---- */

static int vf_is_envprobe(const void *light)
{
    return light && *(const int *)((const uint8_t *)light + 0x60) == VF_LIGHT_TYPE_ENVPROBE;
}

void sh_vanilla_vk_partition_probes(void **cands, int count)
{
    int dst = 0, i;
    if (!cands || count <= 256 || count > 65536) return;
    for (i = 256; i < count; i++) {
        if (!vf_is_envprobe(cands[i])) continue;
        while (dst < 256 && vf_is_envprobe(cands[dst])) dst++;
        if (dst >= 256) break; /* Already 256 visible EnvProbes in [0..255]. */
        {
            void *tmp = cands[dst];
            cands[dst] = cands[i];
            cands[i] = tmp;
            dst++;
        }
    }
}

/* ---- Bind-time byte checks and RIP-relative global decoding ---- */

typedef struct vf_vk_buf_desc {
    uint32_t store_off; /* offset of `48 89 05 <disp32>` (`MOV [global], RAX`) */
    uint32_t byte_size; /* immediate of `41 B8 <u32>` (`MOV R8D, size`) at store_off - 0x10 */
} vf_vk_buf_desc;

static const vf_vk_buf_desc g_vf_ubo_buf_descs[8] = {
    { 0x088u, 0x010000u },
    { 0x0F4u, 0x010000u },
    { 0x160u, 0x00C000u },
    { 0x1CCu, 0x00FFF0u },
    { 0x238u, 0x00FFF0u },
    { 0x2A4u, 0x010000u },
    { 0x310u, 0x010000u },
    { 0x37Cu, 0x010000u },
};

static const vf_vk_buf_desc g_vf_ssbo_buf_descs[4] = {
    { 0x645u, 0x1602C0u },
    { 0x6B1u, 0x014000u },
    { 0x71Du, 0x014000u },
    { 0x789u, 0x0C0180u },
};

typedef struct vf_vk_sites {
    uint8_t *ubo_alloc_fn;
    uint8_t *ubo_bind_fn;
    void   **dyn_ubo_slot;
    uint8_t *staging_flush_fn;
    uint8_t *cluster_init_fn;
    uint8_t *cluster_collect_fn;
    uint8_t *cluster_upload_fn;
    uint8_t *ubo_mode_flag;
    void   **ubo_ptrs[8];
    void   **ssbo_ptrs[4];
} vf_vk_sites;

static void *vf_rip_target(const uint8_t *insn, size_t disp_off, size_t insn_len)
{
    uint8_t raw[4];
    int32_t disp = 0;
    if (!sh_safe_read(insn + disp_off, raw, 4u)) return NULL;
    memcpy(&disp, raw, 4u);
    return (void *)(insn + insn_len + (ptrdiff_t)disp);
}

static int vf_check_cluster_collect(const uint8_t *fn)
{
    uint8_t b_cnt[8], b_arr[12], b_probe[4], b_out[8];
    /* +0xCC:  49 63 84 24 88 01 00 00             MOVSXD RAX, dword ptr [R12 + 0x188] */
    static const uint8_t exp_cnt[8] = { 0x49, 0x63, 0x84, 0x24, 0x88, 0x01, 0x00, 0x00 };
    /* +0x190: 49 8B 84 24 78 01 00 00 48 8B 3C C8 MOV RAX, [R12 + 0x178]; MOV RDI, [RAX + RCX*8] */
    static const uint8_t exp_arr[12] = {
        0x49, 0x8B, 0x84, 0x24, 0x78, 0x01, 0x00, 0x00,
        0x48, 0x8B, 0x3C, 0xC8
    };
    /* +0x1DD: 83 7F 60 03                         CMP dword ptr [RDI + 0x60], 3 */
    static const uint8_t exp_probe[4] = { 0x83, 0x7F, 0x60, 0x03 };
    /* +0x7F3: 41 89 84 24 6C 02 00 00             MOV dword ptr [R12 + 0x26c], EAX */
    static const uint8_t exp_out[8] = { 0x41, 0x89, 0x84, 0x24, 0x6C, 0x02, 0x00, 0x00 };

    if (!fn) return 0;
    return sh_safe_read(fn + 0xCCu, b_cnt, sizeof b_cnt) &&
           sh_safe_read(fn + 0x190u, b_arr, sizeof b_arr) &&
           sh_safe_read(fn + 0x1DDu, b_probe, sizeof b_probe) &&
           sh_safe_read(fn + 0x7F3u, b_out, sizeof b_out) &&
           memcmp(b_cnt, exp_cnt, sizeof exp_cnt) == 0 &&
           memcmp(b_arr, exp_arr, sizeof exp_arr) == 0 &&
           memcmp(b_probe, exp_probe, sizeof exp_probe) == 0 &&
           memcmp(b_out, exp_out, sizeof exp_out) == 0;
}

static int vf_check_cluster_buf_slot(const uint8_t *fn, const vf_vk_buf_desc *d, void ***slot_out)
{
    uint8_t b_sz[6], b_st[3];
    if (!fn || !d || d->store_off < 0x10u) return 0;
    if (!sh_safe_read(fn + d->store_off - 0x10u, b_sz, sizeof b_sz)) return 0;
    if (!sh_safe_read(fn + d->store_off, b_st, sizeof b_st)) return 0;
    if (b_sz[0] != 0x41 || b_sz[1] != 0xB8 || vf_vk_le32(b_sz + 2) != d->byte_size) return 0;
    if (b_st[0] != 0x48 || b_st[1] != 0x89 || b_st[2] != 0x05) return 0;
    if (slot_out) *slot_out = (void **)vf_rip_target(fn + d->store_off, 3u, 7u);
    return slot_out ? (*slot_out != NULL) : 1;
}

static int vf_vk_bind(const uint8_t *module_base, int is_vulkan, vf_vk_sites *out)
{
    sig_result r;
    size_t i;
    if (out) memset(out, 0, sizeof *out);
    if (!module_base) return 0;

    /* Clustered light collection is shared across Vulkan and OpenGL. */
    if (sig_resolve_one(module_base, &SH_SIGNATURES[SH_SIG_VfClusterCollectLights], &r) != SIG_OK ||
        !vf_check_cluster_collect((const uint8_t *)r.addr)) {
        return 0;
    }
    if (out) out->cluster_collect_fn = (uint8_t *)r.addr;

    if (!is_vulkan) {
        /* Vulkan-only signatures must not resolve on OpenGL. */
        if (sig_resolve_one(module_base, &SH_SIGNATURES[SH_SIG_VfVkDynUboAlloc], &r) == SIG_OK) return 0;
        if (sig_resolve_one(module_base, &SH_SIGNATURES[SH_SIG_VfVkDynUboBind], &r) == SIG_OK) return 0;
        if (sig_resolve_one(module_base, &SH_SIGNATURES[SH_SIG_VfVkStagingFlush], &r) == SIG_OK) return 0;
        if (sig_resolve_one(module_base, &SH_SIGNATURES[SH_SIG_VfVkClusterInit], &r) == SIG_OK) return 0;
        if (sig_resolve_one(module_base, &SH_SIGNATURES[SH_SIG_VfVkClusterUpload], &r) == SIG_OK) return 0;
        return 1;
    }

    /* 1. Dynamic UBO ring allocator + suballocator pair (cross-checked via shared DAT_146fd31f8 slot). */
    {
        const uint8_t *alloc_fn, *bind_fn;
        uint8_t b_mov[3], b_alloc[10], b_cur1[2], b_ring[16], b_ubold[3];
        static const uint8_t exp_alloc[10] = {
            0x41, 0xB8, 0x00, 0x00, 0x40, 0x00, /* MOV R8D, 0x00400000 */
            0x48, 0x8B, 0xC8,                   /* MOV RCX, RAX */
            0xE8                                /* CALL AllocBufferObject */
        };
        static const uint8_t exp_ring[16] = {
            0x8D, 0x0C, 0x17,                   /* LEA ECX, [RDI + RDX] */
            0x8B, 0xC7,                         /* MOV EAX, EDI */
            0x81, 0xF9, 0x00, 0x00, 0x40, 0x00, /* CMP ECX, 0x00400000 */
            0x7D, 0x0C,                         /* JGE +0x0C */
            0xF0, 0x0F, 0xB1                    /* LOCK CMPXCHG [rip+disp32], ECX */
        };
        void **slot_a, **slot_b;
        void *cur_a, *cur_b;

        if (sig_resolve_one(module_base, &SH_SIGNATURES[SH_SIG_VfVkDynUboAlloc], &r) != SIG_OK) return 0;
        alloc_fn = (const uint8_t *)r.addr;
        if (sig_resolve_one(module_base, &SH_SIGNATURES[SH_SIG_VfVkDynUboBind], &r) != SIG_OK) return 0;
        bind_fn = (const uint8_t *)r.addr;

        if (!sh_safe_read(alloc_fn + 0x44u, b_mov, sizeof b_mov) ||
            b_mov[0] != 0x48 || b_mov[1] != 0x89 || b_mov[2] != 0x05) return 0;
        if (!sh_safe_read(alloc_fn + 0x59u, b_alloc, sizeof b_alloc) ||
            memcmp(b_alloc, exp_alloc, sizeof exp_alloc) != 0) return 0;

        if (!sh_safe_read(bind_fn + 0x1D1u, b_cur1, sizeof b_cur1) ||
            b_cur1[0] != 0x8B || b_cur1[1] != 0x3D) return 0;
        if (!sh_safe_read(bind_fn + 0x1D7u, b_ring, sizeof b_ring) ||
            memcmp(b_ring, exp_ring, sizeof exp_ring) != 0) return 0;
        {
            uint8_t modrm = 0;
            if (!sh_safe_read(bind_fn + 0x1E7u, &modrm, 1u) || modrm != 0x0D) return 0;
        }
        if (!sh_safe_read(bind_fn + 0x3AFu, b_ubold, sizeof b_ubold) ||
            b_ubold[0] != 0x48 || b_ubold[1] != 0x8B || b_ubold[2] != 0x15) return 0;

        slot_a = (void **)vf_rip_target(alloc_fn + 0x44u, 3u, 7u);
        slot_b = (void **)vf_rip_target(bind_fn + 0x3AFu, 3u, 7u);
        cur_a  = vf_rip_target(bind_fn + 0x1D1u, 2u, 6u);
        cur_b  = vf_rip_target(bind_fn + 0x1E4u, 4u, 8u);
        if (!slot_a || slot_a != slot_b || !cur_a || cur_a != cur_b) return 0;

        if (out) {
            out->ubo_alloc_fn = (uint8_t *)alloc_fn;
            out->ubo_bind_fn  = (uint8_t *)bind_fn;
            out->dyn_ubo_slot = slot_a;
        }
    }

    /* 2. idVulkanStagingManager::Flush command-buffer load before vkEndCommandBuffer. */
    {
        const uint8_t *flush_fn;
        uint8_t b_fl[24];
        static const uint8_t exp_fl[24] = {
            0x48, 0x63, 0x41, 0x08, /* MOVSXD RAX, [RCX+8] */
            0x48, 0x8B, 0xF1,       /* MOV RSI, RCX */
            0x48, 0x6B, 0xF8, 0x38, /* IMUL RDI, RAX, 0x38 */
            0x48, 0x03, 0x79, 0x18, /* ADD RDI, [RCX+0x18] */
            0x48, 0x8B, 0x4F, 0x28, /* MOV RCX, [RDI+0x28] */
            0x48, 0x8D, 0x5F, 0x28, /* LEA RBX, [RDI+0x28] */
            0xE8                    /* CALL vkEndCommandBuffer */
        };
        if (sig_resolve_one(module_base, &SH_SIGNATURES[SH_SIG_VfVkStagingFlush], &r) != SIG_OK) return 0;
        flush_fn = (const uint8_t *)r.addr;
        if (!sh_safe_read(flush_fn + 0x12u, b_fl, sizeof b_fl) ||
            memcmp(b_fl, exp_fl, sizeof exp_fl) != 0) return 0;
        if (out) out->staging_flush_fn = (uint8_t *)flush_fn;
    }

    /* 3. Clustered-lighting staging init + upload (cross-checked via shared DAT_146a3aee4 UBO-mode byte). */
    {
        const uint8_t *init_fn, *up_fn;
        uint8_t b_mode_w[2], b_up_cnt[14], b_mode_r[2], imm0 = 0xFF;
        static const uint8_t exp_up_cnt[14] = {
            0x8B, 0xB9, 0x6C, 0x02, 0x00, 0x00, /* MOV EDI, [RCX+0x26C] */
            0x33, 0xC0,                         /* XOR EAX, EAX */
            0x8B, 0xB1, 0x68, 0x02, 0x00, 0x00  /* MOV ESI, [RCX+0x268] */
        };
        uint8_t *mode_a, *mode_b;

        if (sig_resolve_one(module_base, &SH_SIGNATURES[SH_SIG_VfVkClusterInit], &r) != SIG_OK) return 0;
        init_fn = (const uint8_t *)r.addr;
        if (sig_resolve_one(module_base, &SH_SIGNATURES[SH_SIG_VfVkClusterUpload], &r) != SIG_OK) return 0;
        up_fn = (const uint8_t *)r.addr;

        if (!sh_safe_read(init_fn + 0x1Cu, b_mode_w, sizeof b_mode_w) ||
            b_mode_w[0] != 0x88 || b_mode_w[1] != 0x05) return 0;
        if (!sh_safe_read(up_fn + 0x0Fu, b_up_cnt, sizeof b_up_cnt) ||
            memcmp(b_up_cnt, exp_up_cnt, sizeof exp_up_cnt) != 0) return 0;
        if (!sh_safe_read(up_fn + 0x2Cu, b_mode_r, sizeof b_mode_r) ||
            !sh_safe_read(up_fn + 0x32u, &imm0, 1u) ||
            b_mode_r[0] != 0x80 || b_mode_r[1] != 0x3D || imm0 != 0x00) return 0;

        mode_a = (uint8_t *)vf_rip_target(init_fn + 0x1Cu, 2u, 6u);
        mode_b = (uint8_t *)vf_rip_target(up_fn + 0x2Cu, 2u, 7u);
        if (!mode_a || mode_a != mode_b) return 0;

        for (i = 0; i < 8u; i++) {
            void **slot = NULL;
            if (!vf_check_cluster_buf_slot(init_fn, &g_vf_ubo_buf_descs[i], &slot)) return 0;
            if (out) out->ubo_ptrs[i] = slot;
        }
        for (i = 0; i < 4u; i++) {
            void **slot = NULL;
            if (!vf_check_cluster_buf_slot(init_fn, &g_vf_ssbo_buf_descs[i], &slot)) return 0;
            if (out) out->ssbo_ptrs[i] = slot;
        }
        if (out) {
            out->cluster_init_fn   = (uint8_t *)init_fn;
            out->cluster_upload_fn = (uint8_t *)up_fn;
            out->ubo_mode_flag     = mode_a;
        }
    }
    return 1;
}

int sh_vanilla_vk_check_sites(const uint8_t *module_base, int is_vulkan)
{
    return vf_vk_bind(module_base, is_vulkan, NULL);
}

/* ---- Live patches and detours ---- */

#ifndef SH_VANILLA_FIXES_PURE
typedef struct vf_vk_memory_barrier {
    uint32_t    sType;          /* VK_STRUCTURE_TYPE_MEMORY_BARRIER = 46 */
    const void *pNext;
    uint32_t    srcAccessMask;
    uint32_t    dstAccessMask;
} vf_vk_memory_barrier;

typedef void (*vf_vk_cmd_pipeline_barrier_fn)(
    void                       *cmd_buf,
    uint32_t                    src_stage_mask,
    uint32_t                    dst_stage_mask,
    uint32_t                    dependency_flags,
    uint32_t                    memory_barrier_count,
    const vf_vk_memory_barrier *memory_barriers,
    uint32_t                    buffer_barrier_count,
    const void                 *buffer_barriers,
    uint32_t                    image_barrier_count,
    const void                 *image_barriers);

typedef uint64_t (*vf_vk_staging_flush_fn)(void *self);
typedef uint64_t (*vf_vk_cluster_init_fn)(void);
typedef uint64_t (*vf_cluster_collect_fn)(void *cluster);
typedef uint64_t (*vf_vk_cluster_upload_fn)(void *cluster);

static vf_vk_sites                   g_vk_sites;
static sh_patch_handle               g_vk_ubo_alloc_patch;
static sh_patch_handle               g_vk_ubo_bind_patch;
static vf_vk_staging_flush_fn        g_vk_staging_flush_orig;
static vf_vk_cluster_init_fn         g_vk_cluster_init_orig;
static vf_cluster_collect_fn         g_cluster_collect_orig;
static vf_vk_cluster_upload_fn       g_vk_cluster_upload_orig;
static vf_vk_cmd_pipeline_barrier_fn volatile g_vk_cmd_barrier;
static volatile LONG                 g_vk_cmd_barrier_probed;

static vf_vk_cmd_pipeline_barrier_fn vf_get_vk_cmd_barrier(void)
{
    vf_vk_cmd_pipeline_barrier_fn fn = g_vk_cmd_barrier;
    if (fn) return fn;
    if (InterlockedCompareExchange(&g_vk_cmd_barrier_probed, 1, 0) == 0) {
        HMODULE hvk = GetModuleHandleW(L"vulkan-1.dll");
        if (hvk) {
            fn = (vf_vk_cmd_pipeline_barrier_fn)GetProcAddress(hvk, "vkCmdPipelineBarrier");
            g_vk_cmd_barrier = fn;
        } else {
            InterlockedExchange(&g_vk_cmd_barrier_probed, 0);
        }
    }
    return g_vk_cmd_barrier;
}

static uint64_t vf_vk_staging_flush_detour(void *self)
{
    if (self && sh_vanilla_fixes_enabled()) {
        int slot = *(const int *)((const uint8_t *)self + 0x08);
        int cap  = *(const int *)((const uint8_t *)self + 0x0C);
        const uint8_t *entries = *(const uint8_t *const *)((const uint8_t *)self + 0x18);
        if (entries && slot >= 0 && cap > 0 && slot < cap) {
            void *cmd_buf = *(void *const *)(entries + (size_t)slot * 0x38u + 0x28u);
            vf_vk_cmd_pipeline_barrier_fn barrier = cmd_buf ? vf_get_vk_cmd_barrier() : NULL;
            if (barrier) {
                vf_vk_memory_barrier mb;
                mb.sType         = 46u;      /* VK_STRUCTURE_TYPE_MEMORY_BARRIER */
                mb.pNext         = NULL;
                mb.srcAccessMask = 0x01000u; /* VK_ACCESS_TRANSFER_WRITE_BIT */
                mb.dstAccessMask = 0x18000u; /* VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT */
                barrier(cmd_buf,
                        0x01000u, /* VK_PIPELINE_STAGE_TRANSFER_BIT */
                        0x10000u, /* VK_PIPELINE_STAGE_ALL_COMMANDS_BIT */
                        0u, 1u, &mb, 0u, NULL, 0u, NULL);
            }
        }
    }
    return g_vk_staging_flush_orig(self);
}

static uint64_t vf_vk_cluster_init_detour(void)
{
    uint64_t rc = g_vk_cluster_init_orig();
    if (sh_vanilla_fixes_enabled() && g_vk_sites.ubo_mode_flag) {
        size_t i;
        if (*g_vk_sites.ubo_mode_flag != 0) {
            for (i = 0; i < 8u; i++) {
                void *p = g_vk_sites.ubo_ptrs[i] ? *g_vk_sites.ubo_ptrs[i] : NULL;
                if (p) memset(p, 0, g_vf_ubo_buf_descs[i].byte_size);
            }
        } else {
            for (i = 0; i < 4u; i++) {
                void *p = g_vk_sites.ssbo_ptrs[i] ? *g_vk_sites.ssbo_ptrs[i] : NULL;
                if (p) memset(p, 0, g_vf_ssbo_buf_descs[i].byte_size);
            }
        }
    }
    return rc;
}

static uint64_t vf_cluster_collect_lights_detour(void *cluster)
{
    uint64_t rc;
    int enabled = (cluster != NULL && sh_vanilla_fixes_enabled());
    if (enabled) {
        int count = *(const int *)((const uint8_t *)cluster + 0x188);
        void **cands = *(void ***)((uint8_t *)cluster + 0x178);
        if (cands && count > 256 && count <= 65536)
            sh_vanilla_vk_partition_probes(cands, count);
    }
    rc = g_cluster_collect_orig(cluster);
    if (enabled) {
        int *vis = (int *)((uint8_t *)cluster + 0x26C);
        if (*vis < 0) *vis = 0;
        else if (*vis > VF_CLUSTER_MAX_LIGHTS) *vis = VF_CLUSTER_MAX_LIGHTS;
    }
    return rc;
}

static uint64_t vf_vk_cluster_upload_detour(void *cluster)
{
    if (cluster && sh_vanilla_fixes_enabled()) {
        int max_shad = (g_vk_sites.ubo_mode_flag && *g_vk_sites.ubo_mode_flag != 0)
                           ? VF_CLUSTER_MAX_SHAD_UBO
                           : VF_CLUSTER_MAX_SHAD_SSB;
        int *shad = (int *)((uint8_t *)cluster + 0x268);
        int *vis  = (int *)((uint8_t *)cluster + 0x26C);
        if (*shad < 0) *shad = 0;
        else if (*shad > max_shad) *shad = max_shad;
        if (*vis < 0) *vis = 0;
        else if (*vis > VF_CLUSTER_MAX_LIGHTS) *vis = VF_CLUSTER_MAX_LIGHTS;
    }
    return g_vk_cluster_upload_orig(cluster);
}

int sh_vanilla_vk_install_early(const uint8_t *module_base)
{
    sig_result r;
    int is_vk;
    int dyn_ubo_ok = 0, staging_ok = 0, cl_init_ok = 0, cl_lights_ok = 0, cl_upload_ok = 0;
    char line[224];

    if (!module_base || !sh_vanilla_fixes_enabled()) return 0;
    is_vk = (sig_resolve_one(module_base, &SH_SIGNATURES[SH_SIG_VfVkPipelineRead], &r) == SIG_OK);
    if (!vf_vk_bind(module_base, is_vk, &g_vk_sites)) {
        backend_log("VANILLA_FIXES: vk/cluster bind check refused");
        return 0;
    }

    /* Clustered light probe-index partition and 1,024 visible-light clamp (both renderers). */
    if (g_vk_sites.cluster_collect_fn) {
        void *tramp = hook_prepare(g_vk_sites.cluster_collect_fn,
                                   (void *)vf_cluster_collect_lights_detour,
                                   SH_SIG_STEAL_VfClusterCollectLights);
        if (tramp) {
            g_cluster_collect_orig = (vf_cluster_collect_fn)tramp;
            if (hook_commit(tramp) == B2_PATCH_OK) cl_lights_ok = 1;
            else g_cluster_collect_orig = NULL;
        }
    }

    if (!is_vk) {
        _snprintf_s(line, sizeof line, _TRUNCATE,
                    "VANILLA_FIXES: cluster armed on gl (cluster_lights=%d)", cl_lights_ok);
        backend_log(line);
        return cl_lights_ok;
    }

    /* Angle 1: Expand global dynamic UBO ring buffer 4 MB -> 32 MB atomically across alloc + bind
     * only before idRenderSystemLocal::Init allocates *dyn_ubo_slot. */
    if (g_vk_sites.ubo_alloc_fn && g_vk_sites.ubo_bind_fn &&
        g_vk_sites.dyn_ubo_slot && *g_vk_sites.dyn_ubo_slot == NULL) {
        static const uint8_t orig4[4] = { 0x00, 0x00, 0x40, 0x00 }; /* 0x00400000 */
        static const uint8_t exp32[4] = { 0x00, 0x00, 0x00, 0x02 }; /* 0x02000000 */
        if (code_patch(g_vk_sites.ubo_alloc_fn + 0x5Bu, orig4, exp32, 4u,
                       &g_vk_ubo_alloc_patch) == B2_PATCH_OK) {
            if (code_patch(g_vk_sites.ubo_bind_fn + 0x1DEu, orig4, exp32, 4u,
                           &g_vk_ubo_bind_patch) == B2_PATCH_OK) {
                dyn_ubo_ok = 1;
            } else {
                (void)code_unpatch(&g_vk_ubo_alloc_patch);
            }
        }
    }

    /* Angle 3: Transfer-to-all-commands VkMemoryBarrier before idVulkanStagingManager::Flush ends cmdBuf. */
    if (g_vk_sites.staging_flush_fn) {
        void *tramp = hook_prepare(g_vk_sites.staging_flush_fn,
                                   (void *)vf_vk_staging_flush_detour,
                                   SH_SIG_STEAL_VfVkStagingFlush);
        if (tramp) {
            g_vk_staging_flush_orig = (vf_vk_staging_flush_fn)tramp;
            if (hook_commit(tramp) == B2_PATCH_OK) staging_ok = 1;
            else g_vk_staging_flush_orig = NULL;
        }
    }

    /* Angle 4a: Zero-initialize clustered-lighting CPU staging buffers upon allocation. */
    if (g_vk_sites.cluster_init_fn) {
        void *tramp = hook_prepare(g_vk_sites.cluster_init_fn,
                                   (void *)vf_vk_cluster_init_detour,
                                   SH_SIG_STEAL_VfVkClusterInit);
        if (tramp) {
            g_vk_cluster_init_orig = (vf_vk_cluster_init_fn)tramp;
            if (hook_commit(tramp) == B2_PATCH_OK) cl_init_ok = 1;
            else g_vk_cluster_init_orig = NULL;
        }
    }

    /* Angle 4b: Clamp shadowSliceCount (0x333 UBO / 0x400 SSBO) and visibleLightCount (0x400) before upload. */
    if (g_vk_sites.cluster_upload_fn) {
        void *tramp = hook_prepare(g_vk_sites.cluster_upload_fn,
                                   (void *)vf_vk_cluster_upload_detour,
                                   SH_SIG_STEAL_VfVkClusterUpload);
        if (tramp) {
            g_vk_cluster_upload_orig = (vf_vk_cluster_upload_fn)tramp;
            if (hook_commit(tramp) == B2_PATCH_OK) cl_upload_ok = 1;
            else g_vk_cluster_upload_orig = NULL;
        }
    }

    _snprintf_s(line, sizeof line, _TRUNCATE,
                "VANILLA_FIXES: vk armed (dyn_ubo_32m=%d, staging_barrier=%d, cluster_init=%d, cluster_lights=%d, cluster_upload=%d)",
                dyn_ubo_ok, staging_ok, cl_init_ok, cl_lights_ok, cl_upload_ok);
    backend_log(line);
    return dyn_ubo_ok && staging_ok && cl_init_ok && cl_lights_ok && cl_upload_ok;
}
#endif
