// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * AegisPS4-Native Vulkan + SPIR-V GNM Backend & AMD GCN Liverpool PM4 Command Processor.
 *
 * Implements the `ps4_gnm_metal.h` contract on Android ARM64 (Vulkan / Mesa Turnip) and
 * headless Linux ARM64 (for CI shader + PM4 verification):
 *   - Full Liverpool register file (0xD000 dwords) + per-queue compute state + Constant Engine
 *   - PM4 Type-3 packet processor (DCB/CCB graphics + MEC/ASC compute rings, IB chaining,
 *     CP DMA, EOP/EOS/RELEASE_MEM fences & interrupts, WAIT_REG_MEM, draws & dispatches)
 *   - Direct AMD GCN -> SPIR-V compilation via vendored `gcn_recompiler` (no MSL / SPIRV-Cross)
 *   - Persistent on-disk SPIR-V shader cache keyed by `gcn_shader_cache_id()`
 *   - Vulkan render target cache, graphics/compute pipeline cache, descriptor binding,
 *     and direct GPU VkImage blit-to-swapchain presentation
 */

#include "aegis_platform_compat.h"
#include "aegis_vk_device.h"
#include "gcn_recompiler.h"
#include "ps4_gnm_ib.h"
#include "ps4_gnm_metal.h"
#include "ps4_gnmdriver.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <unordered_map>
#include <vector>

#if defined(__ANDROID__)
#define VK_USE_PLATFORM_ANDROID_KHR
#include <vulkan/vulkan.h>
#endif

namespace {

// ---- AMD GCN Liverpool PM4 Type-3 Opcodes ----
constexpr uint32_t kPm4Nop                    = 0x10;
constexpr uint32_t kPm4SetBase                = 0x11;
constexpr uint32_t kPm4ClearState             = 0x12;
constexpr uint32_t kPm4IndexBufferSize        = 0x13;
constexpr uint32_t kPm4DispatchDirect         = 0x15;
constexpr uint32_t kPm4DispatchIndirect       = 0x16;
constexpr uint32_t kPm4CondExec               = 0x22;
constexpr uint32_t kPm4DrawIndirect           = 0x24;
constexpr uint32_t kPm4DrawIndexIndirect      = 0x25;
constexpr uint32_t kPm4IndexBase              = 0x26;
constexpr uint32_t kPm4DrawIndex2             = 0x27;
constexpr uint32_t kPm4ContextControl         = 0x28;
constexpr uint32_t kPm4IndexType              = 0x2A;
constexpr uint32_t kPm4DrawIndirectMulti      = 0x2C;
constexpr uint32_t kPm4DrawIndexAuto          = 0x2D;
constexpr uint32_t kPm4NumInstances           = 0x2F;
constexpr uint32_t kPm4IndirectBufferConst    = 0x33;
constexpr uint32_t kPm4DrawIndexOffset2       = 0x35;
constexpr uint32_t kPm4WriteData              = 0x37;
constexpr uint32_t kPm4DrawIndexIndirectMulti = 0x38;
constexpr uint32_t kPm4WaitRegMem             = 0x3C;
constexpr uint32_t kPm4IndirectBuffer         = 0x3F;
constexpr uint32_t kPm4EventWrite             = 0x46;
constexpr uint32_t kPm4EventWriteEop          = 0x47;
constexpr uint32_t kPm4EventWriteEos          = 0x48;
constexpr uint32_t kPm4ReleaseMem             = 0x49;
constexpr uint32_t kPm4DmaData                = 0x50;
constexpr uint32_t kPm4AcquireMem             = 0x58;
constexpr uint32_t kPm4SetConfigReg           = 0x68;
constexpr uint32_t kPm4SetContextReg          = 0x69;
constexpr uint32_t kPm4SetShReg               = 0x76;
constexpr uint32_t kPm4SetUconfigReg          = 0x79;
constexpr uint32_t kPm4LoadConstRam           = 0x80;
constexpr uint32_t kPm4WriteConstRam          = 0x81;
constexpr uint32_t kPm4DumpConstRam           = 0x83;
constexpr uint32_t kPm4IncrementCeCounter     = 0x84;
constexpr uint32_t kPm4IncrementDeCounter     = 0x85;
constexpr uint32_t kPm4WaitOnCeCounter        = 0x86;
constexpr uint32_t kPm4WaitOnDeCounterDiff    = 0x88;

// Key Liverpool register dword indices
constexpr size_t   kNumLiverpoolRegs = 0xD000;
constexpr uint32_t kCsRegBlockBase   = 0x2E00u;
constexpr uint32_t kCsRegBlockSize   = 0x80u;
constexpr uint32_t kMaxComputeQueues = PS4_GNM_NUM_COMPUTE_PIPES * PS4_GNM_NUM_QUEUES_PER_PIPE;

constexpr uint32_t kRegPaScVportScissor0Tl = 0xA094u;
constexpr uint32_t kRegPaScVportScissor0Br = 0xA095u;
constexpr uint32_t kRegPaClVportXscale0    = 0xA10Fu;
constexpr uint32_t kRegPaClVportXoffset0   = 0xA110u;
constexpr uint32_t kRegPaClVportYscale0    = 0xA111u;
constexpr uint32_t kRegPaClVportYoffset0   = 0xA112u;
constexpr uint32_t kRegPaClVportZscale0    = 0xA113u;
constexpr uint32_t kRegPaClVportZoffset0   = 0xA114u;
constexpr uint32_t kRegPaClVteCntl         = 0xA206u;
constexpr uint32_t kRegPaSuPointSize       = 0xA280u;
constexpr uint32_t kRegPaSuPointMinmax     = 0xA281u;
constexpr uint32_t kRegVgtPrimitiveType    = 0xC242u;
constexpr uint32_t kRegObjectId            = 0xC248u;
constexpr uint32_t kRegCbColor0Base        = 0xA318u;
constexpr uint32_t kRegCbColorStride       = 15u;
constexpr uint32_t kRegDbZInfo             = 0xA010u;
constexpr uint32_t kRegDbZReadBase         = 0xA012u;

enum : uint32_t {
    kDataSelNone        = 0,
    kDataSel32          = 1,
    kDataSel64          = 2,
    kDataSelGpuClock64  = 3,
    kDataSelPerfCounter = 4,
};

struct DrawState {
    uint64_t index_base = 0;
    uint32_t index_type = 0;
    uint32_t index_buffer_size = 0;
    uint32_t num_instances = 1;
    uint64_t indirect_base = 0;
};

struct ShaderEntry {
    gcn_shader *shader = nullptr;
    gcn_shader_info info{};
    uint64_t code_addr = 0;
    uint64_t hash = 0;
#if defined(__ANDROID__)
    VkShaderModule vk_module = VK_NULL_HANDLE;
#endif
};

struct ShaderPool {
    std::vector<ShaderEntry> perms;
    std::vector<const gcn_shader *> raw_ptrs;
};

#if defined(__ANDROID__)
struct VkRenderTarget {
    uint64_t guest_addr = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    bool initialized = false;
};

struct VkBufferAlloc {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void *mapped = nullptr;
    VkDeviceSize size = 0;
    VkDeviceSize offset = 0;
};

struct VkGfxPipelineKey {
    uint64_t vs_ptr = 0;
    uint64_t ps_ptr = 0;
    uint32_t color_format = 0;
    uint32_t topology = 0;
    bool has_depth = false;

    bool operator==(const VkGfxPipelineKey &o) const {
        return vs_ptr == o.vs_ptr && ps_ptr == o.ps_ptr &&
               color_format == o.color_format && topology == o.topology &&
               has_depth == o.has_depth;
    }
};

struct VkGfxPipelineKeyHash {
    size_t operator()(const VkGfxPipelineKey &k) const {
        size_t h = std::hash<uint64_t>{}(k.vs_ptr);
        h ^= std::hash<uint64_t>{}(k.ps_ptr) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        h ^= std::hash<uint32_t>{}(k.color_format ^ (k.topology << 16) ^ (k.has_depth ? 1u << 24 : 0u));
        return h;
    }
};

struct VkGfxPipelineObj {
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkRenderPass render_pass = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    uint32_t push_size = 0;
    std::vector<VkDescriptorSetLayoutBinding> bindings;
};

struct VkComputePipelineObj {
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    uint32_t push_size = 0;
    std::vector<VkDescriptorSetLayoutBinding> bindings;
};
#endif

// ---- Global GNM Vulkan state ----
static std::recursive_mutex g_gnm_mu;
static bool g_initialized = false;
static GuestContext *g_guest_ctx = nullptr;
static std::array<uint32_t, kNumLiverpoolRegs> g_regs{};
static std::array<std::array<uint32_t, kCsRegBlockSize>, kMaxComputeQueues> g_cs_regs{};
static std::array<uint8_t, 0x10000> g_const_ram{};
static std::array<uint8_t, 0x10000> g_gds{};
static std::array<uint32_t, 8> g_cb_extent{};
static uint32_t g_db_extent = 0;
static DrawState g_draw{};
static gcn_profile g_profile{};
static std::string g_shader_cache_dir;

// Key: ((uint64_t)hw_stage << 60) | ((uint64_t)sw_stage << 56) | (code_addr & 0x00FFFFFFFFFFFFFFULL)
static std::unordered_map<uint64_t, ShaderPool> g_shader_pools;

static std::atomic<uint32_t> g_stat_shaders_compiled{0};
static std::atomic<uint32_t> g_stat_pipelines_cached{0};
static std::atomic<uint64_t> g_stat_draw_calls{0};
static std::atomic<uint64_t> g_stat_compute_dispatches{0};
static std::atomic<uint64_t> g_flip_wakes{0};
static std::atomic<bool> g_logged_first_draw{false};
static std::atomic<bool> g_logged_first_dispatch{false};
static std::atomic<bool> g_logged_first_shader{false};

#if defined(__ANDROID__)
static const AegisVkContext *g_vk = nullptr;
static VkCommandBuffer g_gnm_cmd = VK_NULL_HANDLE;
static VkFence g_gnm_fence = VK_NULL_HANDLE;
static VkDescriptorPool g_desc_pool = VK_NULL_HANDLE;
static VkBufferAlloc g_upload_ring{};
static VkBuffer g_dummy_buf = VK_NULL_HANDLE;
static VkDeviceMemory g_dummy_mem = VK_NULL_HANDLE;
static VkSampler g_default_sampler = VK_NULL_HANDLE;
static std::unordered_map<uint64_t, VkRenderTarget> g_rt_cache;
static std::unordered_map<VkGfxPipelineKey, VkGfxPipelineObj, VkGfxPipelineKeyHash> g_gfx_pipelines;
static std::unordered_map<uint64_t, VkComputePipelineObj> g_cs_pipelines;
static std::vector<VkFramebuffer> g_transient_fbs;
#endif

// ---- Helpers ----

static inline bool LogOnce(std::atomic<bool> &flag) {
    bool expected = false;
    return flag.compare_exchange_strong(expected, true);
}

static inline void *GuestMemPtr(GuestContext *ctx, uint64_t addr, size_t len) {
    if (!ctx || !ctx->mem_base || addr == 0) return nullptr;
    if (addr >= ctx->mem_size || len > ctx->mem_size - addr) return nullptr;
    return ctx->mem_base + addr;
}

static bool ReadGuestMem(void *raw_ctx, uint64_t guest_addr, void *dst, uint64_t size) {
    GuestContext *ctx = static_cast<GuestContext *>(raw_ctx);
    if (!ctx || !ctx->mem_base || !dst) return false;
    if (guest_addr >= ctx->mem_size || size > ctx->mem_size - guest_addr) return false;
    memcpy(dst, ctx->mem_base + guest_addr, static_cast<size_t>(size));
    return true;
}

static void EnsureDirExists(const std::string &path) {
    if (path.empty()) return;
    std::string cur;
    for (size_t i = 0; i < path.size(); ++i) {
        cur.push_back(path[i]);
        if (path[i] == '/' && cur.size() > 1) {
            mkdir(cur.c_str(), 0755);
        }
    }
    mkdir(path.c_str(), 0755);
}

static void SetRegDefaults(std::array<uint32_t, kNumLiverpoolRegs> &regs) {
    regs.fill(0);
    // Sensible Liverpool defaults (viewport 1920x1080, color write mask enabled)
    regs[kRegPaScVportScissor0Br] = (1080u << 16) | 1920u;
    float sx = 960.0f, ox = 960.0f, sy = -540.0f, oy = 540.0f, sz = 1.0f, oz = 0.0f;
    memcpy(&regs[kRegPaClVportXscale0], &sx, 4);
    memcpy(&regs[kRegPaClVportXoffset0], &ox, 4);
    memcpy(&regs[kRegPaClVportYscale0], &sy, 4);
    memcpy(&regs[kRegPaClVportYoffset0], &oy, 4);
    memcpy(&regs[kRegPaClVportZscale0], &sz, 4);
    memcpy(&regs[kRegPaClVportZoffset0], &oz, 4);
    regs[kRegPaClVteCntl] = 0x43Fu;
    regs[kRegVgtPrimitiveType] = 4u; // TriangleList
    regs[0xA08Fu] = 0xFFFFFFFFu;     // CB_TARGET_MASK: all channels enabled
    regs[0xA203u] = 0x00CC0010u;     // CB_COLOR_CONTROL: normal mode
}

static void InitVulkanGcnProfile(gcn_profile &p) {
    gcn_profile_default_metal(&p);
    // Tune profile for Android Vulkan 1.1+ / Adreno / Mesa Turnip
    p.supported_spirv = 0x00010300u; // SPIR-V 1.3 (guaranteed in Vulkan 1.1)
    p.subgroup_size = 64;
    p.max_viewport_width = 16384;
    p.max_viewport_height = 16384;
    p.max_shared_memory_size = 32768;
    p.support_int8 = false;
    p.support_int16 = false;
    p.support_int64 = false;
    p.support_float16 = false;
    p.support_float64 = false;
    p.supports_shader_stencil_export = false;
    p.supports_depth_clip_control = false;
    p.needs_lds_barriers = true;
    p.needs_buffer_offsets = false;
    p.needs_buffer_bounds_checks = false; // Vulkan robustBufferAccess handles OOB safely
    p.needs_unorm_fixup = false;
    p.needs_sampler_lod_bias = false;
    p.supports_expanded_vertex_params = false;
#if defined(__ANDROID__)
    if (g_vk) {
        p.subgroup_size = g_vk->subgroup_size ? g_vk->subgroup_size : 64;
        if (g_vk->props.apiVersion >= VK_API_VERSION_1_2) {
            p.supported_spirv = 0x00010500u;
        }
        p.needs_buffer_bounds_checks =
            (!g_vk->robust_buffer_access) && (g_vk->max_push_constants_size >= sizeof(gcn_push_data));
    }
#endif
}

static uint64_t ShaderPoolKey(gcn_hw_stage hw, gcn_sw_stage sw, uint64_t code_addr) {
    return (static_cast<uint64_t>(hw & 0xFu) << 60) |
           (static_cast<uint64_t>(sw & 0xFu) << 56) |
           (code_addr & 0x00FFFFFFFFFFFFFFULL);
}

static std::string ShaderCacheFilePath(gcn_hw_stage hw, gcn_sw_stage sw, uint64_t hash, size_t perm_idx) {
    if (g_shader_cache_dir.empty()) return {};
    const char *cid = gcn_shader_cache_id();
    std::string dir = g_shader_cache_dir + "/" + (cid && cid[0] ? cid : "v1");
    EnsureDirExists(dir);
    char name[128];
    snprintf(name, sizeof(name), "/s_%u_%u_%016llx_%zu.gcnspv",
             static_cast<unsigned>(hw), static_cast<unsigned>(sw),
             static_cast<unsigned long long>(hash), perm_idx);
    return dir + name;
}

#if defined(__ANDROID__)
static bool InitVulkanGnmResources() {
    g_vk = aegis_vk_ensure_device();
    if (!g_vk || g_vk->device == VK_NULL_HANDLE) {
        return false;
    }
    if (g_gnm_cmd != VK_NULL_HANDLE) {
        return true;
    }

    aegis_vk_lock();

    VkCommandBufferAllocateInfo cb_ai{};
    cb_ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cb_ai.commandPool = g_vk->command_pool;
    cb_ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cb_ai.commandBufferCount = 1;
    if (vkAllocateCommandBuffers(g_vk->device, &cb_ai, &g_gnm_cmd) != VK_SUCCESS) {
        aegis_vk_unlock();
        return false;
    }

    VkFenceCreateInfo fence_ci{};
    fence_ci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fence_ci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    vkCreateFence(g_vk->device, &fence_ci, nullptr, &g_gnm_fence);

    VkDescriptorPoolSize pool_sizes[4] = {
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2048},
        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1024},
        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 512},
        {VK_DESCRIPTOR_TYPE_SAMPLER, 512},
    };
    VkDescriptorPoolCreateInfo dp_ci{};
    dp_ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dp_ci.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    dp_ci.maxSets = 512;
    dp_ci.poolSizeCount = 4;
    dp_ci.pPoolSizes = pool_sizes;
    vkCreateDescriptorPool(g_vk->device, &dp_ci, nullptr, &g_desc_pool);

    // 16 MB host-visible coherent ring buffer for flatbufs, guest V# buffers, vertices & indices.
    constexpr VkDeviceSize kUploadSize = 16u * 1024u * 1024u;
    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = kUploadSize;
    bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(g_vk->device, &bci, nullptr, &g_upload_ring.buffer) == VK_SUCCESS) {
        VkMemoryRequirements mr{};
        vkGetBufferMemoryRequirements(g_vk->device, g_upload_ring.buffer, &mr);
        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex = aegis_vk_find_memory_type(
            mr.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (vkAllocateMemory(g_vk->device, &mai, nullptr, &g_upload_ring.memory) == VK_SUCCESS) {
            vkBindBufferMemory(g_vk->device, g_upload_ring.buffer, g_upload_ring.memory, 0);
            vkMapMemory(g_vk->device, g_upload_ring.memory, 0, kUploadSize, 0, &g_upload_ring.mapped);
            g_upload_ring.size = kUploadSize;
            g_upload_ring.offset = 0;
        }
    }

    // 4 KB zeroed dummy SSBO for unbound/null V# slots.
    VkBufferCreateInfo dci{};
    dci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    dci.size = 4096;
    dci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    dci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(g_vk->device, &dci, nullptr, &g_dummy_buf) == VK_SUCCESS) {
        VkMemoryRequirements mr{};
        vkGetBufferMemoryRequirements(g_vk->device, g_dummy_buf, &mr);
        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex = aegis_vk_find_memory_type(
            mr.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (vkAllocateMemory(g_vk->device, &mai, nullptr, &g_dummy_mem) == VK_SUCCESS) {
            vkBindBufferMemory(g_vk->device, g_dummy_buf, g_dummy_mem, 0);
            void *p = nullptr;
            if (vkMapMemory(g_vk->device, g_dummy_mem, 0, 4096, 0, &p) == VK_SUCCESS && p) {
                memset(p, 0, 4096);
                vkUnmapMemory(g_vk->device, g_dummy_mem);
            }
        }
    }

    VkSamplerCreateInfo sci{};
    sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sci.magFilter = VK_FILTER_LINEAR;
    sci.minFilter = VK_FILTER_LINEAR;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.maxLod = VK_LOD_CLAMP_NONE;
    vkCreateSampler(g_vk->device, &sci, nullptr, &g_default_sampler);

    aegis_vk_unlock();
    return true;
}

static VkDeviceSize UploadToRing(const void *data, VkDeviceSize bytes, VkDeviceSize align = 256) {
    if (!g_upload_ring.mapped || bytes == 0 || bytes > g_upload_ring.size) {
        return UINT64_MAX;
    }
    VkDeviceSize aligned = (g_upload_ring.offset + align - 1) & ~(align - 1);
    if (aligned + bytes > g_upload_ring.size) {
        aligned = 0;
    }
    memcpy(static_cast<uint8_t *>(g_upload_ring.mapped) + aligned, data, static_cast<size_t>(bytes));
    g_upload_ring.offset = aligned + bytes;
    return aligned;
}

static VkShaderModule CreateVkShaderModuleFromGcn(const gcn_shader *sh) {
    if (!g_vk || g_vk->device == VK_NULL_HANDLE || !sh) return VK_NULL_HANDLE;
    size_t num_words = 0;
    const uint32_t *words = gcn_shader_spirv(sh, &num_words);
    if (!words || num_words < 5 || words[0] != 0x07230203u) {
        return VK_NULL_HANDLE;
    }
    VkShaderModuleCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    ci.codeSize = num_words * sizeof(uint32_t);
    ci.pCode = words;
    VkShaderModule mod = VK_NULL_HANDLE;
    if (vkCreateShaderModule(g_vk->device, &ci, nullptr, &mod) != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    return mod;
}

static VkFormat DecodeCbFormat(uint32_t info_reg) {
    // CB_COLORn_INFO: FORMAT[6:2], NUMBER_TYPE[10:8]
    const uint32_t fmt = (info_reg >> 2) & 0x1Fu;
    const uint32_t num_type = (info_reg >> 8) & 0x7u;
    const bool srgb = (num_type == 6);
    switch (fmt) {
    case 10: // COLOR_8_8_8_8
        return srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
    case 8:  // COLOR_2_10_10_10
        return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case 11: // COLOR_10_11_11
        return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    case 12: // COLOR_16_16_16_16
        return VK_FORMAT_R16G16B16A16_SFLOAT;
    case 14: // COLOR_32_32_32_32
        return VK_FORMAT_R32G32B32A32_SFLOAT;
    case 4:  // COLOR_32
        return VK_FORMAT_R32_SFLOAT;
    case 1:  // COLOR_8
        return VK_FORMAT_R8_UNORM;
    case 3:  // COLOR_8_8
        return VK_FORMAT_R8G8_UNORM;
    default:
        return VK_FORMAT_R8G8B8A8_UNORM;
    }
}

static VkPrimitiveTopology DecodeTopology(uint32_t vgt_prim) {
    switch (vgt_prim & 0x3Fu) {
    case 1:  return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    case 2:  return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case 3:  return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    case 4:  return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    case 5:  return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
    case 6:  return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    default: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    }
}

static VkRenderTarget *GetOrCreateColorTarget(uint32_t slot) {
    if (!g_vk || g_vk->device == VK_NULL_HANDLE || slot >= 8) return nullptr;
    const uint32_t base_reg = kRegCbColor0Base + slot * kRegCbColorStride;
    const uint64_t addr = static_cast<uint64_t>(g_regs[base_reg]) << 8;
    const uint32_t info = g_regs[base_reg + 4];
    const uint32_t fmt_code = (info >> 2) & 0x1Fu;
    if (addr == 0 || fmt_code == 0) return nullptr;

    uint32_t width = 0, height = 0;
    if (g_cb_extent[slot] != 0) {
        width = g_cb_extent[slot] & 0xFFFFu;
        height = (g_cb_extent[slot] >> 16) & 0xFFFFu;
    }
    if (width == 0 || height == 0) {
        const uint32_t pitch_reg = g_regs[base_reg + 1];
        const uint32_t slice_reg = g_regs[base_reg + 2];
        const uint32_t pitch = ((pitch_reg & 0x7FFu) + 1u) * 8u;
        const uint32_t slice = ((slice_reg & 0x3FFFFFu) + 1u) * 64u;
        width = pitch ? pitch : 1280u;
        height = (pitch && slice >= pitch) ? (slice / pitch) : 720u;
    }
    width = std::clamp(width, 16u, 3840u);
    height = std::clamp(height, 16u, 2160u);
    const VkFormat vk_fmt = DecodeCbFormat(info);

    auto it = g_rt_cache.find(addr);
    if (it != g_rt_cache.end() &&
        it->second.width == width && it->second.height == height && it->second.format == vk_fmt) {
        return &it->second;
    }

    if (it != g_rt_cache.end()) {
        vkDeviceWaitIdle(g_vk->device);
        if (it->second.view) vkDestroyImageView(g_vk->device, it->second.view, nullptr);
        if (it->second.image) vkDestroyImage(g_vk->device, it->second.image, nullptr);
        if (it->second.memory) vkFreeMemory(g_vk->device, it->second.memory, nullptr);
        g_rt_cache.erase(it);
    }

    VkRenderTarget rt{};
    rt.guest_addr = addr;
    rt.width = width;
    rt.height = height;
    rt.format = vk_fmt;

    VkImageCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = vk_fmt;
    ici.extent = {width, height, 1};
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(g_vk->device, &ici, nullptr, &rt.image) != VK_SUCCESS) {
        return nullptr;
    }

    VkMemoryRequirements mr{};
    vkGetImageMemoryRequirements(g_vk->device, rt.image, &mr);
    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = aegis_vk_find_memory_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (vkAllocateMemory(g_vk->device, &mai, nullptr, &rt.memory) != VK_SUCCESS) {
        vkDestroyImage(g_vk->device, rt.image, nullptr);
        return nullptr;
    }
    vkBindImageMemory(g_vk->device, rt.image, rt.memory, 0);

    VkImageViewCreateInfo ivci{};
    ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image = rt.image;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format = vk_fmt;
    ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (vkCreateImageView(g_vk->device, &ivci, nullptr, &rt.view) != VK_SUCCESS) {
        vkFreeMemory(g_vk->device, rt.memory, nullptr);
        vkDestroyImage(g_vk->device, rt.image, nullptr);
        return nullptr;
    }

    rt.layout = VK_IMAGE_LAYOUT_UNDEFINED;
    rt.initialized = true;
    auto res = g_rt_cache.emplace(addr, rt);
    return &res.first->second;
}

static void CollectStageBindings(
    const gcn_shader *sh,
    VkShaderStageFlags stage_flag,
    std::unordered_map<uint32_t, VkDescriptorSetLayoutBinding> &map
) {
    if (!sh) return;
    gcn_shader_info info{};
    gcn_shader_get_info(sh, &info);

    for (uint32_t i = 0; i < info.num_buffers; ++i) {
        gcn_buffer_binding bb{};
        if (!gcn_shader_get_buffer(sh, i, &bb)) continue;
        auto &b = map[bb.spirv_binding];
        b.binding = bb.spirv_binding;
        b.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        b.descriptorCount = 1;
        b.stageFlags |= stage_flag;
    }
    for (uint32_t i = 0; i < info.num_images; ++i) {
        gcn_image_binding ib{};
        if (!gcn_shader_get_image(sh, i, &ib)) continue;
        const uint32_t count = ib.num_bindings ? ib.num_bindings : 1u;
        auto &b = map[ib.spirv_binding];
        b.binding = ib.spirv_binding;
        b.descriptorType = ib.is_storage ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        b.descriptorCount = std::max(b.descriptorCount, count);
        b.stageFlags |= stage_flag;
    }
    for (uint32_t i = 0; i < info.num_samplers; ++i) {
        gcn_sampler_binding sb{};
        if (!gcn_shader_get_sampler(sh, i, &sb)) continue;
        auto &b = map[sb.spirv_binding];
        b.binding = sb.spirv_binding;
        b.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
        b.descriptorCount = 1;
        b.stageFlags |= stage_flag;
    }
}

static VkGfxPipelineObj *GetOrCreateGfxPipeline(
    const ShaderEntry *vs,
    const ShaderEntry *ps,
    VkFormat color_fmt,
    VkPrimitiveTopology topo
) {
    if (!g_vk || !vs || vs->vk_module == VK_NULL_HANDLE) return nullptr;
    VkGfxPipelineKey key{};
    key.vs_ptr = reinterpret_cast<uint64_t>(vs->shader);
    key.ps_ptr = ps ? reinterpret_cast<uint64_t>(ps->shader) : 0;
    key.color_format = static_cast<uint32_t>(color_fmt);
    key.topology = static_cast<uint32_t>(topo);
    key.has_depth = false;

    auto it = g_gfx_pipelines.find(key);
    if (it != g_gfx_pipelines.end()) {
        return &it->second;
    }

    VkGfxPipelineObj obj{};
    std::unordered_map<uint32_t, VkDescriptorSetLayoutBinding> bmap;
    CollectStageBindings(vs->shader, VK_SHADER_STAGE_VERTEX_BIT, bmap);
    if (ps && ps->vk_module != VK_NULL_HANDLE) {
        CollectStageBindings(ps->shader, VK_SHADER_STAGE_FRAGMENT_BIT, bmap);
    }
    for (const auto &kv : bmap) {
        obj.bindings.push_back(kv.second);
    }

    VkDescriptorSetLayoutCreateInfo dsl_ci{};
    dsl_ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dsl_ci.bindingCount = static_cast<uint32_t>(obj.bindings.size());
    dsl_ci.pBindings = obj.bindings.data();
    if (vkCreateDescriptorSetLayout(g_vk->device, &dsl_ci, nullptr, &obj.dsl) != VK_SUCCESS) {
        return nullptr;
    }

    obj.push_size = std::min<uint32_t>(static_cast<uint32_t>(sizeof(gcn_push_data)),
                                       g_vk->max_push_constants_size) & ~3u;
    VkPushConstantRange pcr{};
    pcr.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    pcr.offset = 0;
    pcr.size = obj.push_size;

    VkPipelineLayoutCreateInfo pl_ci{};
    pl_ci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pl_ci.setLayoutCount = 1;
    pl_ci.pSetLayouts = &obj.dsl;
    pl_ci.pushConstantRangeCount = obj.push_size ? 1u : 0u;
    pl_ci.pPushConstantRanges = obj.push_size ? &pcr : nullptr;
    if (vkCreatePipelineLayout(g_vk->device, &pl_ci, nullptr, &obj.layout) != VK_SUCCESS) {
        vkDestroyDescriptorSetLayout(g_vk->device, obj.dsl, nullptr);
        return nullptr;
    }

    VkAttachmentDescription color_att{};
    color_att.format = color_fmt;
    color_att.samples = VK_SAMPLE_COUNT_1_BIT;
    color_att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    color_att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color_att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color_att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    color_att.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color_att.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    VkAttachmentReference color_ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color_ref;

    VkRenderPassCreateInfo rp_ci{};
    rp_ci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rp_ci.attachmentCount = 1;
    rp_ci.pAttachments = &color_att;
    rp_ci.subpassCount = 1;
    rp_ci.pSubpasses = &subpass;
    if (vkCreateRenderPass(g_vk->device, &rp_ci, nullptr, &obj.render_pass) != VK_SUCCESS) {
        vkDestroyPipelineLayout(g_vk->device, obj.layout, nullptr);
        vkDestroyDescriptorSetLayout(g_vk->device, obj.dsl, nullptr);
        return nullptr;
    }

    VkPipelineShaderStageCreateInfo stages[2]{};
    uint32_t stage_count = 0;
    stages[stage_count].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[stage_count].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[stage_count].module = vs->vk_module;
    stages[stage_count].pName = "main";
    stage_count++;
    if (ps && ps->vk_module != VK_NULL_HANDLE) {
        stages[stage_count].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[stage_count].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[stage_count].module = ps->vk_module;
        stages[stage_count].pName = "main";
        stage_count++;
    }

    VkPipelineVertexInputStateCreateInfo vi{};
    vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

    VkPipelineInputAssemblyStateCreateInfo ia{};
    ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = topo;

    VkPipelineViewportStateCreateInfo vp{};
    vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vp.viewportCount = 1;
    vp.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo rs{};
    rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
    rs.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms{};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineColorBlendAttachmentState cba{};
    cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                         VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cb{};
    cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.attachmentCount = 1;
    cb.pAttachments = &cba;

    VkDynamicState dyn_states[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dyn{};
    dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dyn.dynamicStateCount = 2;
    dyn.pDynamicStates = dyn_states;

    VkGraphicsPipelineCreateInfo gp_ci{};
    gp_ci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    gp_ci.stageCount = stage_count;
    gp_ci.pStages = stages;
    gp_ci.pVertexInputState = &vi;
    gp_ci.pInputAssemblyState = &ia;
    gp_ci.pViewportState = &vp;
    gp_ci.pRasterizationState = &rs;
    gp_ci.pMultisampleState = &ms;
    gp_ci.pColorBlendState = &cb;
    gp_ci.pDynamicState = &dyn;
    gp_ci.layout = obj.layout;
    gp_ci.renderPass = obj.render_pass;
    gp_ci.subpass = 0;

    if (vkCreateGraphicsPipelines(g_vk->device, VK_NULL_HANDLE, 1, &gp_ci, nullptr, &obj.pipeline) != VK_SUCCESS) {
        vkDestroyRenderPass(g_vk->device, obj.render_pass, nullptr);
        vkDestroyPipelineLayout(g_vk->device, obj.layout, nullptr);
        vkDestroyDescriptorSetLayout(g_vk->device, obj.dsl, nullptr);
        return nullptr;
    }

    g_stat_pipelines_cached.fetch_add(1, std::memory_order_relaxed);
    auto res = g_gfx_pipelines.emplace(key, std::move(obj));
    return &res.first->second;
}

static VkComputePipelineObj *GetOrCreateComputePipeline(const ShaderEntry *cs) {
    if (!g_vk || !cs || cs->vk_module == VK_NULL_HANDLE) return nullptr;
    const uint64_t key = reinterpret_cast<uint64_t>(cs->shader);
    auto it = g_cs_pipelines.find(key);
    if (it != g_cs_pipelines.end()) {
        return &it->second;
    }

    VkComputePipelineObj obj{};
    std::unordered_map<uint32_t, VkDescriptorSetLayoutBinding> bmap;
    CollectStageBindings(cs->shader, VK_SHADER_STAGE_COMPUTE_BIT, bmap);
    for (const auto &kv : bmap) {
        obj.bindings.push_back(kv.second);
    }

    VkDescriptorSetLayoutCreateInfo dsl_ci{};
    dsl_ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dsl_ci.bindingCount = static_cast<uint32_t>(obj.bindings.size());
    dsl_ci.pBindings = obj.bindings.data();
    if (vkCreateDescriptorSetLayout(g_vk->device, &dsl_ci, nullptr, &obj.dsl) != VK_SUCCESS) {
        return nullptr;
    }

    obj.push_size = std::min<uint32_t>(static_cast<uint32_t>(sizeof(gcn_push_data)),
                                       g_vk->max_push_constants_size) & ~3u;
    VkPushConstantRange pcr{};
    pcr.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    pcr.offset = 0;
    pcr.size = obj.push_size;

    VkPipelineLayoutCreateInfo pl_ci{};
    pl_ci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pl_ci.setLayoutCount = 1;
    pl_ci.pSetLayouts = &obj.dsl;
    pl_ci.pushConstantRangeCount = obj.push_size ? 1u : 0u;
    pl_ci.pPushConstantRanges = obj.push_size ? &pcr : nullptr;
    if (vkCreatePipelineLayout(g_vk->device, &pl_ci, nullptr, &obj.layout) != VK_SUCCESS) {
        vkDestroyDescriptorSetLayout(g_vk->device, obj.dsl, nullptr);
        return nullptr;
    }

    VkComputePipelineCreateInfo cp_ci{};
    cp_ci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    cp_ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cp_ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cp_ci.stage.module = cs->vk_module;
    cp_ci.stage.pName = "main";
    cp_ci.layout = obj.layout;
    if (vkCreateComputePipelines(g_vk->device, VK_NULL_HANDLE, 1, &cp_ci, nullptr, &obj.pipeline) != VK_SUCCESS) {
        vkDestroyPipelineLayout(g_vk->device, obj.layout, nullptr);
        vkDestroyDescriptorSetLayout(g_vk->device, obj.dsl, nullptr);
        return nullptr;
    }

    g_stat_pipelines_cached.fetch_add(1, std::memory_order_relaxed);
    auto res = g_cs_pipelines.emplace(key, std::move(obj));
    return &res.first->second;
}

static VkDescriptorSet BuildDescriptorSetForStages(
    GuestContext *ctx,
    VkDescriptorSetLayout dsl,
    const ShaderEntry *stage0,
    const uint32_t ud0[16],
    const ShaderEntry *stage1,
    const uint32_t ud1[16],
    gcn_push_data &push_out
) {
    if (!g_vk || g_desc_pool == VK_NULL_HANDLE || dsl == VK_NULL_HANDLE) return VK_NULL_HANDLE;

    VkDescriptorSet dset = VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo ds_ai{};
    ds_ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ds_ai.descriptorPool = g_desc_pool;
    ds_ai.descriptorSetCount = 1;
    ds_ai.pSetLayouts = &dsl;
    if (vkAllocateDescriptorSets(g_vk->device, &ds_ai, &dset) != VK_SUCCESS) {
        vkResetDescriptorPool(g_vk->device, g_desc_pool, 0);
        if (vkAllocateDescriptorSets(g_vk->device, &ds_ai, &dset) != VK_SUCCESS) {
            return VK_NULL_HANDLE;
        }
    }

    std::vector<VkDescriptorBufferInfo> buf_infos;
    std::vector<VkDescriptorImageInfo> img_infos;
    std::vector<VkWriteDescriptorSet> writes;
    buf_infos.reserve(64);
    img_infos.reserve(32);
    writes.reserve(64);

    auto bind_stage = [&](const ShaderEntry *se, const uint32_t ud[16]) {
        if (!se || !se->shader) return;
        std::vector<uint32_t> flatbuf(std::max<uint32_t>(se->info.flatbuf_size_dw, 16u), 0u);
        gcn_shader_build_flatbuf(se->shader, ud, ReadGuestMem, ctx, flatbuf.data(), flatbuf.size());

        for (uint32_t i = 0; i < se->info.num_buffers; ++i) {
            gcn_buffer_binding bb{};
            if (!gcn_shader_get_buffer(se->shader, i, &bb)) continue;

            VkBuffer vk_buf = g_dummy_buf;
            VkDeviceSize vk_off = 0;
            VkDeviceSize vk_rng = 4096;

            if (bb.type == GCN_BUFFER_FLATBUF) {
                const VkDeviceSize sz = flatbuf.size() * sizeof(uint32_t);
                const VkDeviceSize off = UploadToRing(flatbuf.data(), sz);
                if (off != UINT64_MAX) {
                    vk_buf = g_upload_ring.buffer;
                    vk_off = off;
                    vk_rng = sz;
                }
            } else if (bb.type == GCN_BUFFER_GDS) {
                const VkDeviceSize off = UploadToRing(g_gds.data(), g_gds.size());
                if (off != UINT64_MAX) {
                    vk_buf = g_upload_ring.buffer;
                    vk_off = off;
                    vk_rng = g_gds.size();
                }
            } else if (bb.type == GCN_BUFFER_GUEST) {
                uint32_t vsharp[4] = {};
                if (gcn_shader_fetch_buffer_sharp(se->shader, i, flatbuf.data(), se->code_addr, vsharp)) {
                    gcn_buffer_desc desc{};
                    gcn_decode_buffer(vsharp, &desc);
                    const uint64_t byte_len = desc.size_bytes ? desc.size_bytes : 4096u;
                    const uint64_t clamped = std::min<uint64_t>(byte_len, 4u * 1024u * 1024u);
                    if (bb.buffer_slot < GCN_MAX_BUFFERS) {
                        push_out.buf_sizes[bb.buffer_slot] = static_cast<uint32_t>(clamped);
                    }
                    const void *src = GuestMemPtr(ctx, desc.base_address & ~3ULL, static_cast<size_t>(clamped));
                    if (src) {
                        const VkDeviceSize off = UploadToRing(src, clamped);
                        if (off != UINT64_MAX) {
                            vk_buf = g_upload_ring.buffer;
                            vk_off = off;
                            vk_rng = clamped;
                        }
                    }
                }
            }

            buf_infos.push_back({vk_buf, vk_off, vk_rng});
            VkWriteDescriptorSet w{};
            w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w.dstSet = dset;
            w.dstBinding = bb.spirv_binding;
            w.descriptorCount = 1;
            w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            w.pBufferInfo = &buf_infos.back();
            writes.push_back(w);
        }

        for (uint32_t i = 0; i < se->info.num_samplers; ++i) {
            gcn_sampler_binding sb{};
            if (!gcn_shader_get_sampler(se->shader, i, &sb)) continue;
            img_infos.push_back({g_default_sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED});
            VkWriteDescriptorSet w{};
            w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w.dstSet = dset;
            w.dstBinding = sb.spirv_binding;
            w.descriptorCount = 1;
            w.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
            w.pImageInfo = &img_infos.back();
            writes.push_back(w);
        }
    };

    bind_stage(stage0, ud0);
    bind_stage(stage1, ud1);

    if (!writes.empty()) {
        vkUpdateDescriptorSets(g_vk->device, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
    }
    return dset;
}
#endif

// ---- GCN -> SPIR-V Shader Compilation & Caching ----

static const ShaderEntry *CompileOrGetStageShader(
    GuestContext *ctx,
    gcn_hw_stage hw,
    gcn_sw_stage sw,
    uint32_t out_user_data[16]
) {
    uint64_t code_addr = 0;
    if (!gcn_stage_from_regs(g_regs.data(), g_regs.size(), hw, &code_addr, out_user_data)) {
        return nullptr;
    }
    if (code_addr == 0) {
        return nullptr;
    }

    gcn_runtime_info rt{};
    if (!gcn_runtime_info_from_regs(g_regs.data(), g_regs.size(), hw, sw, &g_profile, &rt)) {
        return nullptr;
    }

    const uint64_t key = ShaderPoolKey(hw, sw, code_addr);
    ShaderPool &pool = g_shader_pools[key];

    if (!pool.raw_ptrs.empty()) {
        const int idx = gcn_shader_find_compatible(
            pool.raw_ptrs.data(),
            static_cast<uint32_t>(pool.raw_ptrs.size()),
            out_user_data, &rt, ReadGuestMem, ctx);
        if (idx >= 0 && static_cast<size_t>(idx) < pool.perms.size()) {
            return &pool.perms[static_cast<size_t>(idx)];
        }
    }

    // Attempt to load serialized permutation from persistent disk cache first.
    uint32_t code_size = 0;
    uint64_t pgm_hash = 0;
    gcn_find_binary_info(ReadGuestMem, ctx, code_addr, &code_size, &pgm_hash);
    if (pgm_hash != 0 && !g_shader_cache_dir.empty()) {
        const std::string path = ShaderCacheFilePath(hw, sw, pgm_hash, pool.perms.size());
        std::ifstream ifs(path, std::ios::binary | std::ios::ate);
        if (ifs.is_open()) {
            const std::streamsize sz = ifs.tellg();
            if (sz > 16) {
                ifs.seekg(0, std::ios::beg);
                std::vector<uint8_t> blob(static_cast<size_t>(sz));
                if (ifs.read(reinterpret_cast<char *>(blob.data()), sz)) {
                    gcn_shader *cached = nullptr;
                    char err[256] = {};
                    if (gcn_shader_deserialize(blob.data(), blob.size(), code_addr, &cached, err, sizeof(err)) == GCN_OK &&
                        cached &&
                        gcn_shader_is_compatible(cached, out_user_data, &rt, ReadGuestMem, ctx)) {
                        ShaderEntry entry{};
                        entry.shader = cached;
                        gcn_shader_get_info(cached, &entry.info);
                        entry.code_addr = code_addr;
                        entry.hash = entry.info.pgm_hash;
#if defined(__ANDROID__)
                        entry.vk_module = CreateVkShaderModuleFromGcn(cached);
#endif
                        pool.perms.push_back(entry);
                        pool.raw_ptrs.push_back(cached);
                        g_stat_shaders_compiled.fetch_add(1, std::memory_order_relaxed);
                        return &pool.perms.back();
                    }
                    if (cached) gcn_shader_destroy(cached);
                }
            }
        }
    }

    gcn_compile_desc desc{};
    desc.hw_stage = hw;
    desc.sw_stage = sw;
    desc.code_addr = code_addr;
    desc.code = nullptr;
    desc.code_size = code_size;
    desc.hash = pgm_hash;
    memcpy(desc.user_data, out_user_data, sizeof(desc.user_data));
    desc.runtime = &rt;
    desc.profile = &g_profile;
    desc.read_guest = ReadGuestMem;
    desc.read_ctx = ctx;
    desc.flags = 0; // Pure SPIR-V (no MSL / SPIRV-Cross)
    desc.pool = pool.raw_ptrs.empty() ? nullptr : pool.raw_ptrs.data();
    desc.pool_count = static_cast<uint32_t>(pool.raw_ptrs.size());

    gcn_shader *compiled = nullptr;
    char err[512] = {};
    const gcn_status st = gcn_compile(&desc, &compiled, err, sizeof(err));
    if (st != GCN_OK || !compiled) {
        AEGIS_LOGW("gcn_compile failed (hw=%u addr=0x%llx): %s",
                   static_cast<unsigned>(hw), (unsigned long long)code_addr, err);
        return nullptr;
    }

    size_t spv_words = 0;
    const uint32_t *spv = gcn_shader_spirv(compiled, &spv_words);
    ShaderEntry entry{};
    entry.shader = compiled;
    gcn_shader_get_info(compiled, &entry.info);
    entry.code_addr = code_addr;
    entry.hash = entry.info.pgm_hash;

    if (LogOnce(g_logged_first_shader)) {
        AEGIS_LOGI("First AMD GCN -> SPIR-V shader compiled natively on ARM64! "
                   "(hw=%u addr=0x%llx hash=0x%llx spirv_words=%zu magic=0x%08x)",
                   static_cast<unsigned>(hw),
                   (unsigned long long)code_addr,
                   (unsigned long long)entry.hash,
                   spv_words,
                   (spv && spv_words > 0) ? spv[0] : 0u);
    }

    // Persist to disk cache for instant subsequent boots.
    if (!g_shader_cache_dir.empty() && entry.hash != 0) {
        void *blob = nullptr;
        size_t blob_sz = 0;
        if (gcn_shader_serialize(compiled, &blob, &blob_sz) == GCN_OK && blob && blob_sz > 0) {
            const std::string path = ShaderCacheFilePath(hw, sw, entry.hash, pool.perms.size());
            std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
            if (ofs.is_open()) {
                ofs.write(reinterpret_cast<const char *>(blob), static_cast<std::streamsize>(blob_sz));
            }
            gcn_free(blob);
        }
    }

#if defined(__ANDROID__)
    entry.vk_module = CreateVkShaderModuleFromGcn(compiled);
#endif

    pool.perms.push_back(entry);
    pool.raw_ptrs.push_back(compiled);
    g_stat_shaders_compiled.fetch_add(1, std::memory_order_relaxed);
    return &pool.perms.back();
}

static void FillPushDataFromRegs(gcn_push_data &push) {
    memset(&push, 0, sizeof(push));
    auto reg_f = [](uint32_t idx) -> float {
        float f = 0.0f;
        memcpy(&f, &g_regs[idx], 4);
        return f;
    };
    const uint32_t vte = g_regs[kRegPaClVteCntl];
    push.xscale  = (vte & (1u << 0)) ? reg_f(kRegPaClVportXscale0) : 1.0f;
    push.xoffset = (vte & (1u << 1)) ? reg_f(kRegPaClVportXoffset0) : 0.0f;
    push.yscale  = (vte & (1u << 2)) ? reg_f(kRegPaClVportYscale0) : 1.0f;
    push.yoffset = (vte & (1u << 3)) ? reg_f(kRegPaClVportYoffset0) : 0.0f;
    const uint32_t ps_raw = g_regs[kRegPaSuPointSize] & 0xFFFFu;
    push.point_size = static_cast<float>(ps_raw) / 8.0f;
    if (push.point_size <= 0.0f) push.point_size = 1.0f;
    push.object_id = g_regs[kRegObjectId];
}

// ---- Draw & Dispatch Execution ----

static void ExecuteDraw(
    GuestContext *ctx,
    bool indexed,
    uint32_t index_offset,
    uint32_t count,
    uint32_t max_index
) {
    (void)max_index;
    g_stat_draw_calls.fetch_add(1, std::memory_order_relaxed);

    uint32_t vs_ud[16] = {};
    uint32_t ps_ud[16] = {};
    const ShaderEntry *vs = CompileOrGetStageShader(ctx, GCN_HW_VS, GCN_SW_VERTEX, vs_ud);
    const ShaderEntry *ps = CompileOrGetStageShader(ctx, GCN_HW_PS, GCN_SW_FRAGMENT, ps_ud);

    if (LogOnce(g_logged_first_draw)) {
        AEGIS_LOGI("First GNM Draw processed (indexed=%d count=%u instances=%u vs=%s ps=%s)",
                   indexed ? 1 : 0, count, g_draw.num_instances ? g_draw.num_instances : 1u,
                   vs ? "SPIR-V" : "none", ps ? "SPIR-V" : "none");
    }

#if defined(__ANDROID__)
    if (!vs || vs->vk_module == VK_NULL_HANDLE || count == 0) return;
    if (!InitVulkanGnmResources()) return;

    aegis_vk_lock();
    VkRenderTarget *rt = GetOrCreateColorTarget(0);
    if (!rt) {
        aegis_vk_unlock();
        return;
    }

    const VkPrimitiveTopology topo = DecodeTopology(g_regs[kRegVgtPrimitiveType]);
    VkGfxPipelineObj *pipe = GetOrCreateGfxPipeline(vs, ps, rt->format, topo);
    if (!pipe) {
        aegis_vk_unlock();
        return;
    }

    gcn_push_data push{};
    FillPushDataFromRegs(push);
    VkDescriptorSet dset = BuildDescriptorSetForStages(ctx, pipe->dsl, vs, vs_ud, ps, ps_ud, push);

    vkWaitForFences(g_vk->device, 1, &g_gnm_fence, VK_TRUE, UINT64_MAX);
    vkResetFences(g_vk->device, 1, &g_gnm_fence);
    for (VkFramebuffer fb : g_transient_fbs) {
        vkDestroyFramebuffer(g_vk->device, fb, nullptr);
    }
    g_transient_fbs.clear();

    VkFramebufferCreateInfo fb_ci{};
    fb_ci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fb_ci.renderPass = pipe->render_pass;
    fb_ci.attachmentCount = 1;
    fb_ci.pAttachments = &rt->view;
    fb_ci.width = rt->width;
    fb_ci.height = rt->height;
    fb_ci.layers = 1;
    VkFramebuffer fb = VK_NULL_HANDLE;
    if (vkCreateFramebuffer(g_vk->device, &fb_ci, nullptr, &fb) != VK_SUCCESS) {
        aegis_vk_unlock();
        return;
    }
    g_transient_fbs.push_back(fb);

    vkResetCommandBuffer(g_gnm_cmd, 0);
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(g_gnm_cmd, &bi);

    if (rt->layout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) {
        VkImageMemoryBarrier barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barrier.srcAccessMask = 0;
        barrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT;
        barrier.oldLayout = rt->layout;
        barrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        barrier.image = rt->image;
        barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(g_gnm_cmd,
                             VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &barrier);
        rt->layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    }

    VkRenderPassBeginInfo rp_bi{};
    rp_bi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rp_bi.renderPass = pipe->render_pass;
    rp_bi.framebuffer = fb;
    rp_bi.renderArea = {{0, 0}, {rt->width, rt->height}};
    vkCmdBeginRenderPass(g_gnm_cmd, &rp_bi, VK_SUBPASS_CONTENTS_INLINE);

    vkCmdBindPipeline(g_gnm_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe->pipeline);
    if (dset != VK_NULL_HANDLE && !pipe->bindings.empty()) {
        vkCmdBindDescriptorSets(g_gnm_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                pipe->layout, 0, 1, &dset, 0, nullptr);
    }
    if (pipe->push_size > 0) {
        vkCmdPushConstants(g_gnm_cmd, pipe->layout,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, pipe->push_size, &push);
    }

    VkViewport vp{};
    vp.x = 0.0f;
    vp.y = 0.0f;
    vp.width = static_cast<float>(rt->width);
    vp.height = static_cast<float>(rt->height);
    vp.minDepth = 0.0f;
    vp.maxDepth = 1.0f;
    vkCmdSetViewport(g_gnm_cmd, 0, 1, &vp);

    VkRect2D scissor{{0, 0}, {rt->width, rt->height}};
    vkCmdSetScissor(g_gnm_cmd, 0, 1, &scissor);

    const uint32_t instances = g_draw.num_instances ? g_draw.num_instances : 1u;
    if (indexed && g_draw.index_base != 0) {
        const bool is32 = (g_draw.index_type == 1);
        const VkDeviceSize elem_sz = is32 ? 4u : 2u;
        const VkDeviceSize idx_bytes = static_cast<VkDeviceSize>(index_offset + count) * elem_sz;
        const void *src = GuestMemPtr(ctx, g_draw.index_base, static_cast<size_t>(idx_bytes));
        const VkDeviceSize ring_off = src ? UploadToRing(src, idx_bytes, 4) : UINT64_MAX;
        if (ring_off != UINT64_MAX) {
            vkCmdBindIndexBuffer(g_gnm_cmd, g_upload_ring.buffer, ring_off,
                                 is32 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
            vkCmdDrawIndexed(g_gnm_cmd, count, instances, index_offset, 0, 0);
        }
    } else {
        vkCmdDraw(g_gnm_cmd, count, instances, 0, 0);
    }

    vkCmdEndRenderPass(g_gnm_cmd);
    vkEndCommandBuffer(g_gnm_cmd);

    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &g_gnm_cmd;
    vkQueueSubmit(g_vk->queue, 1, &si, g_gnm_fence);
    aegis_vk_unlock();
#endif
}

static void ExecuteDispatch(GuestContext *ctx, uint32_t gx, uint32_t gy, uint32_t gz) {
    if (gx == 0 || gy == 0 || gz == 0) return;
    g_stat_compute_dispatches.fetch_add(1, std::memory_order_relaxed);

    uint32_t cs_ud[16] = {};
    const ShaderEntry *cs = CompileOrGetStageShader(ctx, GCN_HW_CS, GCN_SW_COMPUTE, cs_ud);

    if (LogOnce(g_logged_first_dispatch)) {
        AEGIS_LOGI("First GNM Compute Dispatch processed (%ux%ux%u cs=%s)",
                   gx, gy, gz, cs ? "SPIR-V" : "none");
    }

#if defined(__ANDROID__)
    if (!cs || cs->vk_module == VK_NULL_HANDLE) return;
    if (!InitVulkanGnmResources()) return;

    aegis_vk_lock();
    VkComputePipelineObj *pipe = GetOrCreateComputePipeline(cs);
    if (!pipe) {
        aegis_vk_unlock();
        return;
    }

    gcn_push_data push{};
    FillPushDataFromRegs(push);
    VkDescriptorSet dset = BuildDescriptorSetForStages(ctx, pipe->dsl, cs, cs_ud, nullptr, nullptr, push);

    vkWaitForFences(g_vk->device, 1, &g_gnm_fence, VK_TRUE, UINT64_MAX);
    vkResetFences(g_vk->device, 1, &g_gnm_fence);

    vkResetCommandBuffer(g_gnm_cmd, 0);
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(g_gnm_cmd, &bi);

    vkCmdBindPipeline(g_gnm_cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe->pipeline);
    if (dset != VK_NULL_HANDLE && !pipe->bindings.empty()) {
        vkCmdBindDescriptorSets(g_gnm_cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
                                pipe->layout, 0, 1, &dset, 0, nullptr);
    }
    if (pipe->push_size > 0) {
        vkCmdPushConstants(g_gnm_cmd, pipe->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, pipe->push_size, &push);
    }
    vkCmdDispatch(g_gnm_cmd, gx, gy, gz);
    vkEndCommandBuffer(g_gnm_cmd);

    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &g_gnm_cmd;
    vkQueueSubmit(g_vk->queue, 1, &si, g_gnm_fence);
    aegis_vk_unlock();
#endif
}

// ---- PM4 Packet Helpers ----

static void ApplySetReg(uint32_t base, const uint32_t *payload, uint32_t payload_dw) {
    if (payload_dw < 2) return;
    const uint32_t offset = payload[0] & 0xFFFFu;
    for (uint32_t i = 1; i < payload_dw; ++i) {
        const uint32_t reg = base + offset + (i - 1u);
        if (reg < kNumLiverpoolRegs) {
            g_regs[reg] = payload[i];
        }
    }
}

static bool WriteFenceData(GuestContext *ctx, uint64_t addr, uint32_t data_sel,
                           uint32_t data_lo, uint32_t data_hi) {
    switch (data_sel) {
    case kDataSelNone:
        return false;
    case kDataSel32: {
        uint32_t *dst = static_cast<uint32_t *>(GuestMemPtr(ctx, addr & ~3ULL, 4));
        if (!dst) return false;
        __atomic_store_n(dst, data_lo, __ATOMIC_RELEASE);
        return true;
    }
    case kDataSel64:
    case kDataSelGpuClock64:
    case kDataSelPerfCounter: {
        const uint64_t val = (data_sel == kDataSel64)
            ? (static_cast<uint64_t>(data_lo) | (static_cast<uint64_t>(data_hi) << 32))
            : clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        uint64_t *dst = static_cast<uint64_t *>(GuestMemPtr(ctx, addr & ~7ULL, 8));
        if (!dst) return false;
        __atomic_store_n(dst, val, __ATOMIC_RELEASE);
        return true;
    }
    default:
        return false;
    }
}

static void HandleWriteData(GuestContext *ctx, const uint32_t *p, uint32_t payload_dw) {
    if (payload_dw < 4) return;
    const uint32_t dst_sel = (p[0] >> 8) & 0xFu;
    const bool wr_one_addr = ((p[0] >> 16) & 1u) != 0;
    if (dst_sel != 1 && dst_sel != 2 && dst_sel != 5) return;
    const uint64_t dst_addr = static_cast<uint64_t>(p[1]) | (static_cast<uint64_t>(p[2]) << 32);
    const uint32_t ndw = payload_dw - 3;
    uint32_t *dst = static_cast<uint32_t *>(
        GuestMemPtr(ctx, dst_addr & ~3ULL, wr_one_addr ? 4u : static_cast<size_t>(ndw) * 4u));
    if (!dst) return;
    if (wr_one_addr) {
        for (uint32_t i = 0; i < ndw; ++i) {
            __atomic_store_n(dst, p[3 + i], __ATOMIC_RELEASE);
        }
    } else {
        for (uint32_t i = 0; i < ndw; ++i) {
            __atomic_store_n(dst + i, p[3 + i], __ATOMIC_RELEASE);
        }
    }
}

static void HandleDmaData(GuestContext *ctx, const uint32_t *p, uint32_t payload_dw) {
    if (payload_dw < 6 || !ctx || !ctx->mem_base) return;
    const uint32_t ctl = p[0];
    const uint32_t dst_sel = (ctl >> 20) & 3u;
    const uint32_t src_sel = (ctl >> 29) & 3u;
    const uint64_t src_addr = static_cast<uint64_t>(p[1]) | (static_cast<uint64_t>(p[2]) << 32);
    const uint64_t dst_addr = static_cast<uint64_t>(p[3]) | (static_cast<uint64_t>(p[4]) << 32);
    const uint32_t cmd = p[5];
    const uint32_t n = cmd & 0x1FFFFFu;
    if (n == 0 || p[3] == 0x3022Cu) return;

    uint8_t *dst = nullptr;
    if (dst_sel == 1) {
        if (static_cast<uint64_t>(p[3]) + n <= g_gds.size()) dst = g_gds.data() + p[3];
    } else {
        dst = static_cast<uint8_t *>(GuestMemPtr(ctx, dst_addr, n));
    }
    if (!dst) return;

    if (src_sel == 2) {
        // Fill with 32-bit immediate pattern in p[1]
        const uint32_t pattern = p[1];
        uint32_t *d32 = reinterpret_cast<uint32_t *>(dst);
        const uint32_t count32 = n / 4u;
        for (uint32_t i = 0; i < count32; ++i) d32[i] = pattern;
        if (n & 3u) memcpy(dst + count32 * 4u, &pattern, n & 3u);
    } else if (src_sel == 1) {
        if (static_cast<uint64_t>(p[1]) + n <= g_gds.size()) {
            memcpy(dst, g_gds.data() + p[1], n);
        }
    } else {
        const void *src = GuestMemPtr(ctx, src_addr, n);
        if (src) memmove(dst, src, n);
    }
}

static bool DecodeIndirectBuffer(GuestContext *ctx, const uint32_t *p, uint32_t payload_dw,
                                 const uint32_t **out_words, uint32_t *out_dw) {
    if (payload_dw < 3) return false;
    const uint64_t ib_addr = (static_cast<uint64_t>(p[0]) & ~3ULL) |
                             (static_cast<uint64_t>(p[1] & 0xFFFFu) << 32);
    const uint32_t ib_dw = p[2] & 0xFFFFFu;
    if (ib_dw == 0) return false;
    const uint32_t *w = static_cast<const uint32_t *>(GuestMemPtr(ctx, ib_addr, static_cast<size_t>(ib_dw) * 4u));
    if (!w) return false;
    *out_words = w;
    *out_dw = ib_dw;
    return true;
}

static void WaitGpuIdleInternal() {
#if defined(__ANDROID__)
    if (g_vk && g_vk->device != VK_NULL_HANDLE) {
        aegis_vk_lock();
        vkDeviceWaitIdle(g_vk->device);
        aegis_vk_unlock();
    }
#endif
}

struct CeState {
    std::vector<ps4gnm_ib::Frame> stack;
    uint32_t ce_count = 0;
    uint32_t de_count = 0;
};

static void RunCe(GuestContext *ctx, CeState &ce, bool force) {
    while (!ce.stack.empty()) {
        ps4gnm_ib::Frame &f = ce.stack.back();
        if (f.pc >= f.dw) {
            ce.stack.pop_back();
            continue;
        }
        const uint32_t hdr = f.words[f.pc];
        if ((hdr >> 30) != 3u) {
            f.pc++;
            continue;
        }
        const uint32_t op = (hdr >> 8) & 0xFFu;
        const uint32_t pdw = ((hdr >> 16) & 0x3FFFu) + 1u;
        if (f.pc + 1u + pdw > f.dw) {
            ce.stack.pop_back();
            continue;
        }
        const uint32_t *p = &f.words[f.pc + 1u];
        switch (op) {
        case kPm4WriteConstRam: {
            const uint32_t off = p[0] & 0xFFFFu;
            const uint32_t n = (pdw - 1u) * 4u;
            if (static_cast<uint64_t>(off) + n <= g_const_ram.size()) {
                memcpy(g_const_ram.data() + off, p + 1, n);
            }
            break;
        }
        case kPm4DumpConstRam: {
            if (pdw >= 4) {
                const uint32_t off = p[0] & 0xFFFFu;
                const uint32_t n = (p[1] & 0x7FFFu) * 4u;
                const uint64_t addr = static_cast<uint64_t>(p[2]) | (static_cast<uint64_t>(p[3]) << 32);
                void *dst = GuestMemPtr(ctx, addr, n);
                if (dst && static_cast<uint64_t>(off) + n <= g_const_ram.size()) {
                    memcpy(dst, g_const_ram.data() + off, n);
                }
            }
            break;
        }
        case kPm4LoadConstRam: {
            if (pdw >= 4) {
                const uint64_t addr = static_cast<uint64_t>(p[0]) | (static_cast<uint64_t>(p[1]) << 32);
                const uint32_t n = (p[2] & 0x7FFFu) * 4u;
                const uint32_t off = p[3] & 0xFFFFu;
                const void *src = GuestMemPtr(ctx, addr, n);
                if (src && static_cast<uint64_t>(off) + n <= g_const_ram.size()) {
                    memcpy(g_const_ram.data() + off, src, n);
                }
            }
            break;
        }
        case kPm4IncrementCeCounter:
            ce.ce_count++;
            break;
        case kPm4WaitOnDeCounterDiff:
            if (!force && (ce.de_count - ce.ce_count) >= p[0]) return;
            break;
        case kPm4IndirectBufferConst:
        case kPm4IndirectBuffer: {
            const uint32_t *ib = nullptr;
            uint32_t ib_dw = 0;
            f.pc += 1u + pdw;
            if (DecodeIndirectBuffer(ctx, p, pdw, &ib, &ib_dw)) {
                ps4gnm_ib::Enter(ce.stack, ib, ib_dw, ps4gnm_ib::IsChained(p, pdw));
            }
            continue;
        }
        case kPm4WriteData:
            HandleWriteData(ctx, p, pdw);
            break;
        default:
            break;
        }
        f.pc += 1u + pdw;
    }
}

static void ProcessGfxStream(GuestContext *ctx, const uint32_t *dcb, uint32_t dcb_dw,
                             const uint32_t *ccb, uint32_t ccb_dw) {
    std::vector<ps4gnm_ib::Frame> frames;
    frames.push_back({dcb, dcb_dw, 0});
    CeState ce;
    if (ccb && ccb_dw > 0) {
        ce.stack.push_back({ccb, ccb_dw, 0});
    }

    while (!frames.empty()) {
        ps4gnm_ib::Frame &f = frames.back();
        if (f.pc >= f.dw) {
            frames.pop_back();
            continue;
        }
        const uint32_t header = f.words[f.pc];

        // Magic flip / prepareFlip packets emitted by libSceGnmDriver
        if (header >= 0xabcdef10u && header <= 0xabcdef13u) {
            const bool is_eop = (header == 0xabcdef12u || header == 0xabcdef13u);
            const uint32_t step = is_eop ? 0x14u : 0x0fu;
            if (f.pc + 4u <= f.dw) {
                const uint64_t addr = static_cast<uint64_t>(f.words[f.pc + 1u]) |
                                      (static_cast<uint64_t>(f.words[f.pc + 2u]) << 32);
                const uint32_t val = f.words[f.pc + 3u];
                WaitGpuIdleInternal();
                WriteFenceData(ctx, addr, kDataSel32, val, 0);
            }
            if (is_eop) {
                ps4_gnm_signal_interrupt(PS4_GNM_EVENT_GFX_EOP);
            }
            f.pc += (f.pc + step <= f.dw) ? step : (f.dw - f.pc);
            continue;
        }

        const uint32_t type = (header >> 30) & 0x3u;
        if (type == 3u) {
            const uint32_t op = (header >> 8) & 0xFFu;
            const uint32_t pdw = ((header >> 16) & 0x3FFFu) + 1u;
            if (f.pc + 1u + pdw > f.dw) {
                frames.pop_back();
                continue;
            }
            const uint32_t *p = &f.words[f.pc + 1u];
            const uint32_t *push_ib = nullptr;
            uint32_t push_ib_dw = 0;
            bool push_chain = false;

            switch (op) {
            case kPm4SetConfigReg:  ApplySetReg(0x2000u, p, pdw); break;
            case kPm4SetShReg:      ApplySetReg(0x2C00u, p, pdw); break;
            case kPm4SetUconfigReg: ApplySetReg(0xC000u, p, pdw); break;
            case kPm4SetContextReg: {
                ApplySetReg(0xA000u, p, pdw);
                const uint32_t reg = p[0] & 0xFFFFu;
                const uint32_t count = pdw - 1u;
                const uint32_t *vals = p + 1;
                const uint32_t avail = f.dw - (f.pc + 2u);
                auto hint = [&](uint32_t idx, uint32_t *out) {
                    if (idx + 1u < avail && vals[idx] == 0xc0001000u) *out = vals[idx + 1u];
                    else *out = 0;
                };
                for (uint32_t n = 0; n < 8; ++n) {
                    if (reg == 0x318u + 15u * n) {
                        if (count == 0x0eu || count == 0x0du || count == 0x0bu) hint(count, &g_cb_extent[n]);
                        else g_cb_extent[n] = 0;
                    } else if (reg == 0x318u + 15u * n + 7u && count == 4u) {
                        hint(4u, &g_cb_extent[n]);
                    }
                }
                if (reg == 0x10u) {
                    if (count == 8u) hint(20u, &g_db_extent);
                    else g_db_extent = 0;
                }
                break;
            }
            case kPm4ClearState: {
                std::array<uint32_t, kCsRegBlockSize> saved_cs{};
                memcpy(saved_cs.data(), &g_regs[kCsRegBlockBase], sizeof(saved_cs));
                SetRegDefaults(g_regs);
                memcpy(&g_regs[kCsRegBlockBase], saved_cs.data(), sizeof(saved_cs));
                break;
            }
            case kPm4EventWriteEop: {
                if (pdw >= 4) {
                    WaitGpuIdleInternal();
                    const uint64_t addr = static_cast<uint64_t>(p[1]) | (static_cast<uint64_t>(p[2] & 0xFFFFu) << 32);
                    const uint32_t int_sel = (p[2] >> 24) & 0x3u;
                    const uint32_t data_sel = (p[2] >> 29) & 0x7u;
                    const uint32_t data_lo = p[3];
                    const uint32_t data_hi = (pdw >= 5) ? p[4] : 0u;
                    WriteFenceData(ctx, addr, data_sel, data_lo, data_hi);
                    if (int_sel != 0) ps4_gnm_signal_interrupt(PS4_GNM_EVENT_GFX_EOP);
                }
                break;
            }
            case kPm4ReleaseMem: {
                if (pdw >= 5) {
                    WaitGpuIdleInternal();
                    const uint32_t int_sel = (p[1] >> 24) & 0x7u;
                    const uint32_t data_sel = (p[1] >> 29) & 0x7u;
                    const uint64_t addr = static_cast<uint64_t>(p[2]) | (static_cast<uint64_t>(p[3]) << 32);
                    const uint32_t data_lo = p[4];
                    const uint32_t data_hi = (pdw >= 6) ? p[5] : 0u;
                    WriteFenceData(ctx, addr, data_sel, data_lo, data_hi);
                    if (int_sel != 0) ps4_gnm_signal_interrupt(PS4_GNM_EVENT_GFX_EOP);
                }
                break;
            }
            case kPm4EventWriteEos: {
                if (pdw >= 4) {
                    const uint64_t addr = static_cast<uint64_t>(p[1]) | (static_cast<uint64_t>(p[2] & 0xFFFFu) << 32);
                    const uint32_t cmd = (p[2] >> 29) & 0x7u;
                    if (cmd == 2u) {
                        WaitGpuIdleInternal();
                        const uint32_t lo = p[3];
                        const uint32_t hi = (pdw >= 5) ? p[4] : 0u;
                        WriteFenceData(ctx, addr, (pdw >= 5) ? kDataSel64 : kDataSel32, lo, hi);
                    }
                }
                break;
            }
            case kPm4WriteData:
                HandleWriteData(ctx, p, pdw);
                break;
            case kPm4DmaData:
                HandleDmaData(ctx, p, pdw);
                break;
            case kPm4IndirectBuffer: {
                push_chain = ps4gnm_ib::IsChained(p, pdw);
                DecodeIndirectBuffer(ctx, p, pdw, &push_ib, &push_ib_dw);
                break;
            }
            case kPm4IncrementDeCounter:
                ce.de_count++;
                break;
            case kPm4WaitOnCeCounter:
                while (ce.ce_count <= ce.de_count && !ce.stack.empty()) {
                    RunCe(ctx, ce, false);
                }
                break;
            case kPm4CondExec: {
                if (pdw >= 3) {
                    const uint64_t baddr = (static_cast<uint64_t>(p[0]) & ~3ULL) |
                                           (static_cast<uint64_t>(p[1] & 0xFFFFu) << 32);
                    const uint32_t skip_dw = p[2] & 0x3FFFu;
                    const uint8_t *bp = static_cast<const uint8_t *>(GuestMemPtr(ctx, baddr, 1));
                    if (!bp || *bp == 0) {
                        f.pc += 1u + pdw + skip_dw;
                        continue;
                    }
                }
                break;
            }
            case kPm4IndexBase:
                if (pdw >= 2) {
                    g_draw.index_base = (static_cast<uint64_t>(p[0]) & ~1ULL) |
                                        (static_cast<uint64_t>(p[1] & 0xFFFFu) << 32);
                }
                break;
            case kPm4IndexBufferSize:
                g_draw.index_buffer_size = p[0];
                break;
            case kPm4IndexType:
                g_draw.index_type = p[0] & 3u;
                break;
            case kPm4NumInstances:
                g_draw.num_instances = p[0];
                break;
            case kPm4SetBase:
                if (pdw >= 3 && (p[0] & 0xFu) == 1u) {
                    g_draw.indirect_base = static_cast<uint64_t>(p[1]) |
                                           (static_cast<uint64_t>(p[2] & 0xFFFFu) << 32);
                }
                break;
            case kPm4DrawIndex2:
                if (pdw >= 4) {
                    g_draw.index_base = static_cast<uint64_t>(p[1]) |
                                        (static_cast<uint64_t>(p[2] & 0xFFFFu) << 32);
                    ExecuteDraw(ctx, true, 0, p[3], p[0]);
                }
                break;
            case kPm4DrawIndexOffset2:
                if (pdw >= 3) {
                    ExecuteDraw(ctx, true, p[1], p[2], p[0]);
                }
                break;
            case kPm4DrawIndexAuto:
                if (pdw >= 1) {
                    ExecuteDraw(ctx, false, 0, p[0], 0);
                }
                break;
            case kPm4DrawIndirect:
            case kPm4DrawIndexIndirect: {
                if (pdw >= 3 && g_draw.indirect_base != 0) {
                    const bool indexed = (op == kPm4DrawIndexIndirect);
                    const uint32_t *ia = static_cast<const uint32_t *>(
                        GuestMemPtr(ctx, g_draw.indirect_base + p[0], 20));
                    if (ia && ia[0] && ia[1]) {
                        const uint32_t saved_inst = g_draw.num_instances;
                        g_draw.num_instances = ia[1];
                        ExecuteDraw(ctx, indexed, indexed ? ia[2] : 0u, ia[0], g_draw.index_buffer_size);
                        g_draw.num_instances = saved_inst;
                    }
                }
                break;
            }
            case kPm4DrawIndirectMulti:
            case kPm4DrawIndexIndirectMulti: {
                if (pdw >= 5 && g_draw.indirect_base != 0) {
                    const bool indexed = (op == kPm4DrawIndexIndirectMulti);
                    const uint32_t count = std::min<uint32_t>(p[3], 4096u);
                    const uint32_t stride = p[4] ? p[4] : (indexed ? 20u : 16u);
                    for (uint32_t i = 0; i < count; ++i) {
                        const uint32_t *ia = static_cast<const uint32_t *>(
                            GuestMemPtr(ctx, g_draw.indirect_base + p[0] + static_cast<uint64_t>(i) * stride, 20));
                        if (ia && ia[0] && ia[1]) {
                            const uint32_t saved_inst = g_draw.num_instances;
                            g_draw.num_instances = ia[1];
                            ExecuteDraw(ctx, indexed, indexed ? ia[2] : 0u, ia[0], g_draw.index_buffer_size);
                            g_draw.num_instances = saved_inst;
                        }
                    }
                }
                break;
            }
            case kPm4DispatchDirect:
                if (pdw >= 4 && (p[3] & 1u)) {
                    ExecuteDispatch(ctx, p[0], p[1], p[2]);
                }
                break;
            case kPm4DispatchIndirect: {
                if (pdw >= 2 && (p[1] & 1u) && g_draw.indirect_base != 0) {
                    const uint32_t *da = static_cast<const uint32_t *>(
                        GuestMemPtr(ctx, g_draw.indirect_base + p[0], 12));
                    if (da) ExecuteDispatch(ctx, da[0], da[1], da[2]);
                }
                break;
            }
            default:
                break;
            }

            f.pc += 1u + pdw;
            if (push_ib) {
                ps4gnm_ib::Enter(frames, push_ib, push_ib_dw, push_chain);
            }
        } else if (type == 0u && header != 0u) {
            const uint32_t cnt = (header >> 16) & 0x3FFFu;
            f.pc += 2u + cnt;
        } else {
            f.pc += 1u;
        }
    }

    if (!ce.stack.empty()) {
        RunCe(ctx, ce, true);
    }
}

} // namespace

// ---- Public ps4_gnm_metal.h & aegis_vk_device.h API ----

extern "C" {

void ps4_gnm_capture_save_for_quit(double timeout_s) {
    (void)timeout_s;
}

int ps4_gnm_metal_init(GuestContext *ctx) {
    std::lock_guard<std::recursive_mutex> lk(g_gnm_mu);
    if (g_initialized && g_guest_ctx == ctx) {
        return 0;
    }
    g_guest_ctx = ctx;
    SetRegDefaults(g_regs);
    for (auto &cs : g_cs_regs) cs.fill(0);
    g_const_ram.fill(0);
    g_gds.fill(0);
    g_cb_extent.fill(0);
    g_db_extent = 0;
    g_draw = DrawState{};

#if defined(__ANDROID__)
    InitVulkanGnmResources();
#endif
    InitVulkanGcnProfile(g_profile);
    gcn_set_log_level(3); // warnings + errors
    if (ctx && ctx->mem_base && ctx->mem_size > 0) {
        gcn_set_direct_guest_memory(ReadGuestMem, ctx, ctx->mem_base, ctx->mem_size);
    }

    g_initialized = true;
    AEGIS_LOGI("AegisPS4 GNM Vulkan+SPIR-V backend initialized (gcn=%s cache_id=%s)",
               gcn_version(), gcn_shader_cache_id());
    return 0;
}

int32_t ps4_gnm_metal_process_command_buffers(
    GuestContext *ctx,
    uint32_t count,
    const uint64_t *dcb_gpu_addrs,
    const uint32_t *dcb_sizes_in_bytes,
    const uint64_t *ccb_gpu_addrs,
    const uint32_t *ccb_sizes_in_bytes
) {
    std::lock_guard<std::recursive_mutex> lk(g_gnm_mu);
    if (!g_initialized) {
        ps4_gnm_metal_init(ctx);
    }
    if (!ctx || !dcb_gpu_addrs || !dcb_sizes_in_bytes) {
        return ORBIS_GNM_ERROR_INVALID_ARGS;
    }

    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t dcb_bytes = dcb_sizes_in_bytes[i];
        if (dcb_bytes < 4) continue;
        const uint32_t *dcb = static_cast<const uint32_t *>(GuestMemPtr(ctx, dcb_gpu_addrs[i], dcb_bytes));
        if (!dcb) continue;

        const uint32_t *ccb = nullptr;
        uint32_t ccb_dw = 0;
        if (ccb_gpu_addrs && ccb_sizes_in_bytes && ccb_gpu_addrs[i] != 0 && ccb_sizes_in_bytes[i] >= 4) {
            ccb = static_cast<const uint32_t *>(GuestMemPtr(ctx, ccb_gpu_addrs[i], ccb_sizes_in_bytes[i]));
            if (ccb) ccb_dw = ccb_sizes_in_bytes[i] / 4u;
        }
        ProcessGfxStream(ctx, dcb, dcb_bytes / 4u, ccb, ccb_dw);
    }
    return ORBIS_GNM_OK;
}

int32_t ps4_gnm_metal_process_compute_packets(
    GuestContext *ctx,
    const uint32_t *words,
    uint32_t size_dw,
    uint32_t pipe_id,
    uint32_t queue_slot,
    uint32_t *read_ptr,
    uint32_t ring_size_dw,
    uint32_t read_base_dw
) {
    std::lock_guard<std::recursive_mutex> lk(g_gnm_mu);
    if (!g_initialized) {
        ps4_gnm_metal_init(ctx);
    }
    if (!ctx || !words || size_dw == 0) return ORBIS_GNM_OK;
    const uint32_t slot = queue_slot < kMaxComputeQueues ? queue_slot : 0u;

    std::vector<ps4gnm_ib::Frame> frames;
    frames.push_back({words, size_dw, 0});

    auto exec = [&](const ps4gnm_ib::Frame &f, int depth, ps4gnm_ib::Packet &pk) {
        (void)depth;
        const uint32_t hdr = f.words[f.pc];
        const uint32_t type = (hdr >> 30) & 0x3u;
        if (type == 0u) {
            pk.step = hdr ? (((hdr >> 16) & 0x3FFFu) + 2u) : 1u;
            return;
        }
        if (type != 3u) {
            pk.step = 1u;
            return;
        }
        const uint32_t op = (hdr >> 8) & 0xFFu;
        const uint32_t pdw = ((hdr >> 16) & 0x3FFFu) + 1u;
        if (f.pc + 1u + pdw > f.dw) return;
        const uint32_t *p = &f.words[f.pc + 1u];
        pk.step = 1u + pdw;

        switch (op) {
        case kPm4ReleaseMem:
            if (pdw >= 5) {
                WaitGpuIdleInternal();
                const uint32_t int_sel = (p[1] >> 24) & 0x7u;
                const uint32_t data_sel = (p[1] >> 29) & 0x7u;
                const uint64_t addr = static_cast<uint64_t>(p[2]) | (static_cast<uint64_t>(p[3]) << 32);
                const uint32_t hi = (pdw >= 6) ? p[5] : 0u;
                WriteFenceData(ctx, addr, data_sel, p[4], hi);
                if (int_sel != 0) ps4_gnm_signal_interrupt(pipe_id);
            }
            break;
        case kPm4EventWriteEop:
            if (pdw >= 4) {
                WaitGpuIdleInternal();
                const uint64_t addr = static_cast<uint64_t>(p[1]) | (static_cast<uint64_t>(p[2] & 0xFFFFu) << 32);
                const uint32_t int_sel = (p[2] >> 24) & 0x3u;
                const uint32_t data_sel = (p[2] >> 29) & 0x7u;
                const uint32_t hi = (pdw >= 5) ? p[4] : 0u;
                WriteFenceData(ctx, addr, data_sel, p[3], hi);
                if (int_sel != 0) ps4_gnm_signal_interrupt(pipe_id);
            }
            break;
        case kPm4EventWriteEos:
            if (pdw >= 4 && (((p[2] >> 29) & 0x7u) == 2u)) {
                WaitGpuIdleInternal();
                const uint64_t addr = static_cast<uint64_t>(p[1]) | (static_cast<uint64_t>(p[2] & 0xFFFFu) << 32);
                WriteFenceData(ctx, addr, (pdw >= 5) ? kDataSel64 : kDataSel32, p[3], (pdw >= 5) ? p[4] : 0u);
            }
            break;
        case kPm4WriteData:
            HandleWriteData(ctx, p, pdw);
            break;
        case kPm4DmaData:
            HandleDmaData(ctx, p, pdw);
            break;
        case kPm4SetShReg: {
            const uint32_t off = p[0] & 0xFFFFu;
            for (uint32_t r = 1; r < pdw; ++r) {
                const uint32_t reg = 0x2C00u + off + (r - 1u);
                if (reg >= kCsRegBlockBase && reg < kCsRegBlockBase + kCsRegBlockSize) {
                    g_cs_regs[slot][reg - kCsRegBlockBase] = p[r];
                } else if (reg < kNumLiverpoolRegs) {
                    g_regs[reg] = p[r];
                }
            }
            break;
        }
        case kPm4DispatchDirect:
            if (pdw >= 4 && (p[3] & 1u)) {
                std::array<uint32_t, kCsRegBlockSize> saved{};
                memcpy(saved.data(), &g_regs[kCsRegBlockBase], sizeof(saved));
                memcpy(&g_regs[kCsRegBlockBase], g_cs_regs[slot].data(), sizeof(saved));
                ExecuteDispatch(ctx, p[0], p[1], p[2]);
                memcpy(&g_regs[kCsRegBlockBase], saved.data(), sizeof(saved));
            }
            break;
        case kPm4DispatchIndirect:
            if (pdw >= 3 && (p[2] & 1u)) {
                const uint64_t addr = static_cast<uint64_t>(p[0]) | (static_cast<uint64_t>(p[1] & 0xFFFFu) << 32);
                const uint32_t *da = static_cast<const uint32_t *>(GuestMemPtr(ctx, addr, 12));
                if (da) {
                    std::array<uint32_t, kCsRegBlockSize> saved{};
                    memcpy(saved.data(), &g_regs[kCsRegBlockBase], sizeof(saved));
                    memcpy(&g_regs[kCsRegBlockBase], g_cs_regs[slot].data(), sizeof(saved));
                    ExecuteDispatch(ctx, da[0], da[1], da[2]);
                    memcpy(&g_regs[kCsRegBlockBase], saved.data(), sizeof(saved));
                }
            }
            break;
        case kPm4IndirectBuffer:
            pk.chain = ps4gnm_ib::IsChained(p, pdw);
            if (!DecodeIndirectBuffer(ctx, p, pdw, &pk.ib, &pk.ib_dw)) {
                pk.ib = nullptr;
            }
            break;
        default:
            break;
        }
    };

    auto progress = [&](uint32_t pc) {
        if (read_ptr && ring_size_dw) {
            __atomic_store_n(read_ptr, (read_base_dw + pc) % ring_size_dw, __ATOMIC_SEQ_CST);
        }
    };

    ps4gnm_ib::Walk(frames, true, exec, progress);
    return ORBIS_GNM_OK;
}

void ps4_gnm_metal_reset_compute_queue(uint32_t queue_slot) {
    std::lock_guard<std::recursive_mutex> lk(g_gnm_mu);
    if (queue_slot < kMaxComputeQueues) {
        g_cs_regs[queue_slot].fill(0);
    }
}

int ps4_gnm_metal_present(
    GuestContext *ctx,
    uint64_t addr,
    uint32_t width,
    uint32_t height,
    uint32_t pitch,
    uint32_t tiling_mode,
    uint32_t pixel_format,
    void (*on_reached)(void *),
    void (*on_done)(void *),
    void *arg
) {
    (void)ctx;
    (void)width;
    (void)height;
    (void)pitch;
    (void)tiling_mode;
    (void)pixel_format;

    if (on_reached) on_reached(arg);

#if defined(__ANDROID__)
    std::lock_guard<std::recursive_mutex> lk(g_gnm_mu);
    auto it = g_rt_cache.find(addr);
    if (it != g_rt_cache.end() && it->second.initialized && it->second.image != VK_NULL_HANDLE) {
        WaitGpuIdleInternal();
        if (aegis_vk_present_image(it->second.image, it->second.layout,
                                   it->second.width, it->second.height) == 0) {
            if (on_done) on_done(arg);
            return 1;
        }
    }
#else
    (void)addr;
    (void)on_done;
#endif
    return 0;
}

void ps4_gnm_metal_flip_label_released(void) {
    g_flip_wakes.fetch_add(1, std::memory_order_relaxed);
}

void ps4_gnm_metal_flip_wait_stats(uint64_t *suspends, uint64_t *timeouts, uint64_t *wakes) {
    if (suspends) *suspends = 0;
    if (timeouts) *timeouts = 0;
    if (wakes) *wakes = g_flip_wakes.load(std::memory_order_relaxed);
}

void ps4_gnm_metal_wait_gpu_idle(void) {
    WaitGpuIdleInternal();
}

int ps4_gnm_metal_debug_stall_gpu(void) { return -1; }
int ps4_gnm_metal_debug_release_gpu(void) { return -1; }

void ps4_gnm_metal_destroy(void) {
    std::lock_guard<std::recursive_mutex> lk(g_gnm_mu);
    WaitGpuIdleInternal();
#if defined(__ANDROID__)
    if (g_vk && g_vk->device != VK_NULL_HANDLE) {
        aegis_vk_lock();
        for (VkFramebuffer fb : g_transient_fbs) {
            vkDestroyFramebuffer(g_vk->device, fb, nullptr);
        }
        g_transient_fbs.clear();
        for (auto &kv : g_gfx_pipelines) {
            if (kv.second.pipeline) vkDestroyPipeline(g_vk->device, kv.second.pipeline, nullptr);
            if (kv.second.render_pass) vkDestroyRenderPass(g_vk->device, kv.second.render_pass, nullptr);
            if (kv.second.layout) vkDestroyPipelineLayout(g_vk->device, kv.second.layout, nullptr);
            if (kv.second.dsl) vkDestroyDescriptorSetLayout(g_vk->device, kv.second.dsl, nullptr);
        }
        g_gfx_pipelines.clear();
        for (auto &kv : g_cs_pipelines) {
            if (kv.second.pipeline) vkDestroyPipeline(g_vk->device, kv.second.pipeline, nullptr);
            if (kv.second.layout) vkDestroyPipelineLayout(g_vk->device, kv.second.layout, nullptr);
            if (kv.second.dsl) vkDestroyDescriptorSetLayout(g_vk->device, kv.second.dsl, nullptr);
        }
        g_cs_pipelines.clear();
        for (auto &kv : g_rt_cache) {
            if (kv.second.view) vkDestroyImageView(g_vk->device, kv.second.view, nullptr);
            if (kv.second.image) vkDestroyImage(g_vk->device, kv.second.image, nullptr);
            if (kv.second.memory) vkFreeMemory(g_vk->device, kv.second.memory, nullptr);
        }
        g_rt_cache.clear();
        for (auto &kv : g_shader_pools) {
            for (auto &e : kv.second.perms) {
                if (e.vk_module) vkDestroyShaderModule(g_vk->device, e.vk_module, nullptr);
            }
        }
        if (g_default_sampler) { vkDestroySampler(g_vk->device, g_default_sampler, nullptr); g_default_sampler = VK_NULL_HANDLE; }
        if (g_dummy_buf) { vkDestroyBuffer(g_vk->device, g_dummy_buf, nullptr); g_dummy_buf = VK_NULL_HANDLE; }
        if (g_dummy_mem) { vkFreeMemory(g_vk->device, g_dummy_mem, nullptr); g_dummy_mem = VK_NULL_HANDLE; }
        if (g_upload_ring.mapped) { vkUnmapMemory(g_vk->device, g_upload_ring.memory); g_upload_ring.mapped = nullptr; }
        if (g_upload_ring.buffer) { vkDestroyBuffer(g_vk->device, g_upload_ring.buffer, nullptr); g_upload_ring.buffer = VK_NULL_HANDLE; }
        if (g_upload_ring.memory) { vkFreeMemory(g_vk->device, g_upload_ring.memory, nullptr); g_upload_ring.memory = VK_NULL_HANDLE; }
        if (g_desc_pool) { vkDestroyDescriptorPool(g_vk->device, g_desc_pool, nullptr); g_desc_pool = VK_NULL_HANDLE; }
        if (g_gnm_fence) { vkDestroyFence(g_vk->device, g_gnm_fence, nullptr); g_gnm_fence = VK_NULL_HANDLE; }
        g_gnm_cmd = VK_NULL_HANDLE;
        aegis_vk_unlock();
    }
#endif
    for (auto &kv : g_shader_pools) {
        for (auto &e : kv.second.perms) {
            if (e.shader) gcn_shader_destroy(e.shader);
        }
    }
    g_shader_pools.clear();
    gcn_set_direct_guest_memory(nullptr, nullptr, nullptr, 0);
    g_initialized = false;
    g_guest_ctx = nullptr;
}

uint32_t aegis_gnm_get_shaders_compiled(void) { return g_stat_shaders_compiled.load(std::memory_order_relaxed); }
uint32_t aegis_gnm_get_pipelines_cached(void) { return g_stat_pipelines_cached.load(std::memory_order_relaxed); }
uint64_t aegis_gnm_get_draw_calls(void) { return g_stat_draw_calls.load(std::memory_order_relaxed); }
uint64_t aegis_gnm_get_compute_dispatches(void) { return g_stat_compute_dispatches.load(std::memory_order_relaxed); }

void aegis_gnm_set_shader_cache_dir(const char *dir) {
    std::lock_guard<std::recursive_mutex> lk(g_gnm_mu);
    if (dir && dir[0]) {
        g_shader_cache_dir = dir;
        EnsureDirExists(g_shader_cache_dir);
    } else {
        g_shader_cache_dir.clear();
    }
}

} // extern "C"
