/* Built-in Vulkan and clustered-lighting corruption repairs for dense SnapMap levels:
 *   1. Expands the single global host-mapped Vulkan dynamic uniform ring buffer from 4 MB to 32 MB
 *      before idRenderSystemLocal::Init allocates it, preventing mid-frame ring wrap overwrites while
 *      prior GPU frames are still reading draw uniforms.
 *   2. Repairs pre-1.0 glslang float `!=` compilation in stock .bspirv modules (OpFOrdNotEqual 182 ->
 *      OpFUnordNotEqual 183) so DOOM's own `(luma * downsampletype.w != 0.0) ? 1.0 : luma` NaN/Inf
 *      sanitizers in downsample and autoExposure actually fire on Vulkan as they do on OpenGL, and
 *      places constant operands first in GLSL.std.450 FMin/FMax so max(x, 0.0) scrubs NaN on all GPUs.
 *   3. Emits a TRANSFER_WRITE -> MEMORY_READ|MEMORY_WRITE VkMemoryBarrier at the end of
 *      idVulkanStagingManager::Flush before vkEndCommandBuffer.
 *   4. Zero-initializes clustered-lighting staging arrays, partitions visible EnvProbes into candidate
 *      indices < 256 so (idx << 24) never aliases across 8-bit truncation, and clamps visible light and
 *      shadow-slice counts to the allocated UBO/SSBO capacities. */
#ifndef BACKEND_VANILLA_VK_H
#define BACKEND_VANILLA_VK_H

#include <stdint.h>
#include <stddef.h>

int  sh_vanilla_vk_check_sites(const uint8_t *module_base, int is_vulkan);

int  sh_vanilla_vk_patch_bspirv(const unsigned char *orig, size_t orig_len,
                                unsigned char **out, size_t *out_len);

void sh_vanilla_vk_partition_probes(void **cands, int count);

#ifndef SH_VANILLA_FIXES_PURE
int  sh_vanilla_vk_install_early(const uint8_t *module_base);
#endif

#endif /* BACKEND_VANILLA_VK_H */
