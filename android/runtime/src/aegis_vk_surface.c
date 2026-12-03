// SPDX-License-Identifier: GPL-2.0-or-later

#include "aegis_platform_compat.h"
#include "aegis_vk_device.h"
#include "ps4_metal_screen.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct AegisVulkanStats {
    _Atomic uint64_t frame_count;
    _Atomic uint32_t current_fps;
    _Atomic uint32_t width;
    _Atomic uint32_t height;
    _Atomic int custom_driver_active;
    char driver_name[160];
} AegisVulkanStats;

static AegisVulkanStats g_vk_stats = {0};
static pthread_mutex_t g_vk_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_fps_window_start_ns = 0;
static uint32_t g_fps_window_frames = 0;
static char g_custom_driver_path[512] = {0};

#if defined(__ANDROID__)
static ANativeWindow *g_native_window = NULL;
static void *g_vk_custom_lib = NULL;
static AegisVkContext g_vk_ctx = {0};
static VkSurfaceKHR g_vk_surface = VK_NULL_HANDLE;
static VkSwapchainKHR g_vk_swapchain = VK_NULL_HANDLE;
static VkFormat g_vk_format = VK_FORMAT_R8G8B8A8_UNORM;
static VkExtent2D g_vk_extent = {0, 0};
static VkImage g_vk_images[4] = {0};
static uint32_t g_vk_image_count = 0;
static VkCommandBuffer g_vk_cmd_buf = VK_NULL_HANDLE;
static VkSemaphore g_vk_img_avail = VK_NULL_HANDLE;
static VkSemaphore g_vk_render_done = VK_NULL_HANDLE;
static VkFence g_vk_fence = VK_NULL_HANDLE;
static VkBuffer g_staging_buf = VK_NULL_HANDLE;
static VkDeviceMemory g_staging_mem = VK_NULL_HANDLE;
static size_t g_staging_size = 0;
static void *g_staging_mapped = NULL;
static bool g_vk_device_ready = false;
static bool g_vk_swapchain_ready = false;

static uint32_t find_memory_type_locked(uint32_t type_filter, VkMemoryPropertyFlags props) {
    for (uint32_t i = 0; i < g_vk_ctx.mem_props.memoryTypeCount; i++) {
        if ((type_filter & (1u << i)) &&
            (g_vk_ctx.mem_props.memoryTypes[i].propertyFlags & props) == props) {
            return i;
        }
    }
    return 0;
}

uint32_t aegis_vk_find_memory_type(uint32_t type_filter, VkMemoryPropertyFlags props) {
    return find_memory_type_locked(type_filter, props);
}

void aegis_vk_lock(void) {
    pthread_mutex_lock(&g_vk_mu);
}

void aegis_vk_unlock(void) {
    pthread_mutex_unlock(&g_vk_mu);
}

static void probe_custom_turnip_driver_locked(void) {
    if (g_custom_driver_path[0] == '\0' || g_vk_custom_lib != NULL) {
        return;
    }
    g_vk_custom_lib = dlopen(g_custom_driver_path, RTLD_NOW | RTLD_LOCAL);
    if (!g_vk_custom_lib) {
        AEGIS_LOGW("Failed to dlopen custom Turnip driver %s: %s (using system Vulkan)",
                   g_custom_driver_path, dlerror());
        return;
    }
    PFN_vkGetInstanceProcAddr gipa =
        (PFN_vkGetInstanceProcAddr)dlsym(g_vk_custom_lib, "vk_icdGetInstanceProcAddr");
    if (!gipa) {
        gipa = (PFN_vkGetInstanceProcAddr)dlsym(g_vk_custom_lib, "vkGetInstanceProcAddr");
    }
    if (!gipa) {
        AEGIS_LOGW("Custom driver %s missing vk_icdGetInstanceProcAddr; falling back to system Vulkan",
                   g_custom_driver_path);
        dlclose(g_vk_custom_lib);
        g_vk_custom_lib = NULL;
        return;
    }
    g_vk_ctx.get_instance_proc_addr = gipa;
    g_vk_ctx.custom_driver_loaded = true;
    atomic_store(&g_vk_stats.custom_driver_active, 1);
    AEGIS_LOGI("Loaded custom Vulkan ICD library: %s", g_custom_driver_path);
}

static int ensure_vulkan_device_locked(void) {
    if (g_vk_device_ready && g_vk_ctx.device != VK_NULL_HANDLE) {
        return 0;
    }

    probe_custom_turnip_driver_locked();

    if (g_vk_ctx.instance == VK_NULL_HANDLE) {
        VkApplicationInfo app_info = {
            .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
            .pApplicationName = "AegisPS4-Native",
            .applicationVersion = VK_MAKE_VERSION(0, 2, 0),
            .pEngineName = "AegisPS4-GNM-VK",
            .engineVersion = VK_MAKE_VERSION(0, 2, 0),
            .apiVersion = VK_API_VERSION_1_1,
        };
        const char *exts[] = {
            VK_KHR_SURFACE_EXTENSION_NAME,
            VK_KHR_ANDROID_SURFACE_EXTENSION_NAME,
        };
        VkInstanceCreateInfo inst_ci = {
            .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
            .pApplicationInfo = &app_info,
            .enabledExtensionCount = 2,
            .ppEnabledExtensionNames = exts,
        };
        if (vkCreateInstance(&inst_ci, NULL, &g_vk_ctx.instance) != VK_SUCCESS) {
            AEGIS_LOGE("vkCreateInstance failed");
            return -1;
        }
        if (!g_vk_ctx.get_instance_proc_addr) {
            g_vk_ctx.get_instance_proc_addr = vkGetInstanceProcAddr;
        }
    }

    uint32_t gpu_count = 0;
    vkEnumeratePhysicalDevices(g_vk_ctx.instance, &gpu_count, NULL);
    if (gpu_count == 0) {
        AEGIS_LOGE("No Vulkan physical devices found");
        return -1;
    }
    VkPhysicalDevice gpus[4];
    if (gpu_count > 4) gpu_count = 4;
    vkEnumeratePhysicalDevices(g_vk_ctx.instance, &gpu_count, gpus);
    g_vk_ctx.physical_device = gpus[0];

    vkGetPhysicalDeviceProperties(g_vk_ctx.physical_device, &g_vk_ctx.props);
    vkGetPhysicalDeviceMemoryProperties(g_vk_ctx.physical_device, &g_vk_ctx.mem_props);

    g_vk_ctx.max_push_constants_size = g_vk_ctx.props.limits.maxPushConstantsSize;
    if (g_vk_ctx.max_push_constants_size < 128) {
        g_vk_ctx.max_push_constants_size = 128;
    }

    // Query Vulkan 1.1 subgroup size (Adreno/Turnip is 64 or 32).
    g_vk_ctx.subgroup_size = 64;
    VkPhysicalDeviceSubgroupProperties sg_props = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES,
    };
    VkPhysicalDeviceProperties2 props2 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
        .pNext = &sg_props,
    };
    vkGetPhysicalDeviceProperties2(g_vk_ctx.physical_device, &props2);
    if (sg_props.subgroupSize == 32 || sg_props.subgroupSize == 64) {
        g_vk_ctx.subgroup_size = sg_props.subgroupSize;
    }

    VkPhysicalDeviceFeatures supported_features = {0};
    vkGetPhysicalDeviceFeatures(g_vk_ctx.physical_device, &supported_features);
    VkPhysicalDeviceFeatures enabled_features = {0};
    if (supported_features.robustBufferAccess) {
        enabled_features.robustBufferAccess = VK_TRUE;
        g_vk_ctx.robust_buffer_access = true;
    }
    if (supported_features.independentBlend) {
        enabled_features.independentBlend = VK_TRUE;
    }
    if (supported_features.fragmentStoresAndAtomics) {
        enabled_features.fragmentStoresAndAtomics = VK_TRUE;
    }
    if (supported_features.vertexPipelineStoresAndAtomics) {
        enabled_features.vertexPipelineStoresAndAtomics = VK_TRUE;
    }
    if (supported_features.samplerAnisotropy) {
        enabled_features.samplerAnisotropy = VK_TRUE;
    }

    if (g_vk_ctx.custom_driver_loaded) {
        snprintf(g_vk_stats.driver_name, sizeof(g_vk_stats.driver_name),
                 "%s [Custom ICD]", g_vk_ctx.props.deviceName);
    } else {
        snprintf(g_vk_stats.driver_name, sizeof(g_vk_stats.driver_name),
                 "%s", g_vk_ctx.props.deviceName);
    }
    AEGIS_LOGI("Vulkan GPU: %s (API %u.%u.%u, subgroup=%u, push=%uB, robust=%d)",
               g_vk_stats.driver_name,
               VK_VERSION_MAJOR(g_vk_ctx.props.apiVersion),
               VK_VERSION_MINOR(g_vk_ctx.props.apiVersion),
               VK_VERSION_PATCH(g_vk_ctx.props.apiVersion),
               g_vk_ctx.subgroup_size,
               g_vk_ctx.max_push_constants_size,
               g_vk_ctx.robust_buffer_access ? 1 : 0);

    uint32_t qf_count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(g_vk_ctx.physical_device, &qf_count, NULL);
    VkQueueFamilyProperties qfs[16];
    if (qf_count > 16) qf_count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(g_vk_ctx.physical_device, &qf_count, qfs);
    g_vk_ctx.queue_family = 0;
    for (uint32_t i = 0; i < qf_count; i++) {
        if ((qfs[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) ==
            (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) {
            g_vk_ctx.queue_family = i;
            break;
        }
    }

    float prio = 1.0f;
    VkDeviceQueueCreateInfo q_ci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = g_vk_ctx.queue_family,
        .queueCount = 1,
        .pQueuePriorities = &prio,
    };
    const char *dev_exts[] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };
    VkDeviceCreateInfo dev_ci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1,
        .pQueueCreateInfos = &q_ci,
        .enabledExtensionCount = 1,
        .ppEnabledExtensionNames = dev_exts,
        .pEnabledFeatures = &enabled_features,
    };
    if (vkCreateDevice(g_vk_ctx.physical_device, &dev_ci, NULL, &g_vk_ctx.device) != VK_SUCCESS) {
        AEGIS_LOGE("vkCreateDevice failed");
        return -1;
    }
    g_vk_ctx.get_device_proc_addr = vkGetDeviceProcAddr;
    vkGetDeviceQueue(g_vk_ctx.device, g_vk_ctx.queue_family, 0, &g_vk_ctx.queue);

    VkCommandPoolCreateInfo pool_ci = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
        .queueFamilyIndex = g_vk_ctx.queue_family,
    };
    if (vkCreateCommandPool(g_vk_ctx.device, &pool_ci, NULL, &g_vk_ctx.command_pool) != VK_SUCCESS) {
        AEGIS_LOGE("vkCreateCommandPool failed");
        return -1;
    }

    VkCommandBufferAllocateInfo cb_ai = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = g_vk_ctx.command_pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1,
    };
    vkAllocateCommandBuffers(g_vk_ctx.device, &cb_ai, &g_vk_cmd_buf);

    VkSemaphoreCreateInfo sem_ci = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    vkCreateSemaphore(g_vk_ctx.device, &sem_ci, NULL, &g_vk_img_avail);
    vkCreateSemaphore(g_vk_ctx.device, &sem_ci, NULL, &g_vk_render_done);

    VkFenceCreateInfo fence_ci = {
        .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
        .flags = VK_FENCE_CREATE_SIGNALED_BIT,
    };
    vkCreateFence(g_vk_ctx.device, &fence_ci, NULL, &g_vk_fence);

    g_vk_device_ready = true;
    return 0;
}

const AegisVkContext *aegis_vk_ensure_device(void) {
    pthread_mutex_lock(&g_vk_mu);
    int rc = ensure_vulkan_device_locked();
    const AegisVkContext *out = (rc == 0) ? &g_vk_ctx : NULL;
    pthread_mutex_unlock(&g_vk_mu);
    return out;
}

static void destroy_swapchain_locked(void) {
    if (g_vk_ctx.device != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(g_vk_ctx.device);
    }
    if (g_staging_mapped && g_vk_ctx.device != VK_NULL_HANDLE) {
        vkUnmapMemory(g_vk_ctx.device, g_staging_mem);
        g_staging_mapped = NULL;
    }
    if (g_staging_buf != VK_NULL_HANDLE) {
        vkDestroyBuffer(g_vk_ctx.device, g_staging_buf, NULL);
        g_staging_buf = VK_NULL_HANDLE;
    }
    if (g_staging_mem != VK_NULL_HANDLE) {
        vkFreeMemory(g_vk_ctx.device, g_staging_mem, NULL);
        g_staging_mem = VK_NULL_HANDLE;
    }
    g_staging_size = 0;
    if (g_vk_swapchain != VK_NULL_HANDLE) {
        vkDestroySwapchainKHR(g_vk_ctx.device, g_vk_swapchain, NULL);
        g_vk_swapchain = VK_NULL_HANDLE;
    }
    if (g_vk_surface != VK_NULL_HANDLE) {
        vkDestroySurfaceKHR(g_vk_ctx.instance, g_vk_surface, NULL);
        g_vk_surface = VK_NULL_HANDLE;
    }
    g_vk_swapchain_ready = false;
}

static int ensure_swapchain_locked(void) {
    if (!g_native_window) {
        return -1;
    }
    if (g_vk_swapchain_ready) {
        return 0;
    }
    if (ensure_vulkan_device_locked() != 0) {
        return -1;
    }

    VkAndroidSurfaceCreateInfoKHR surf_ci = {
        .sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR,
        .window = g_native_window,
    };
    if (vkCreateAndroidSurfaceKHR(g_vk_ctx.instance, &surf_ci, NULL, &g_vk_surface) != VK_SUCCESS) {
        AEGIS_LOGE("vkCreateAndroidSurfaceKHR failed");
        return -1;
    }

    VkSurfaceCapabilitiesKHR caps;
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_vk_ctx.physical_device, g_vk_surface, &caps);
    g_vk_extent = caps.currentExtent;
    if (g_vk_extent.width == 0xFFFFFFFFu) {
        g_vk_extent.width = (uint32_t)ANativeWindow_getWidth(g_native_window);
        g_vk_extent.height = (uint32_t)ANativeWindow_getHeight(g_native_window);
    }
    atomic_store(&g_vk_stats.width, g_vk_extent.width);
    atomic_store(&g_vk_stats.height, g_vk_extent.height);

    uint32_t img_count = caps.minImageCount + 1;
    if (caps.maxImageCount > 0 && img_count > caps.maxImageCount) {
        img_count = caps.maxImageCount;
    }
    if (img_count > 4) img_count = 4;

    VkSwapchainCreateInfoKHR sc_ci = {
        .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
        .surface = g_vk_surface,
        .minImageCount = img_count,
        .imageFormat = g_vk_format,
        .imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
        .imageExtent = g_vk_extent,
        .imageArrayLayers = 1,
        .imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
        .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .preTransform = caps.currentTransform,
        .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
        .presentMode = VK_PRESENT_MODE_FIFO_KHR,
        .clipped = VK_TRUE,
    };
    if (vkCreateSwapchainKHR(g_vk_ctx.device, &sc_ci, NULL, &g_vk_swapchain) != VK_SUCCESS) {
        AEGIS_LOGE("vkCreateSwapchainKHR failed");
        return -1;
    }
    g_vk_image_count = 4;
    vkGetSwapchainImagesKHR(g_vk_ctx.device, g_vk_swapchain, &g_vk_image_count, g_vk_images);
    g_vk_swapchain_ready = true;
    AEGIS_LOGI("Vulkan swapchain ready: %ux%u (%u images)",
               g_vk_extent.width, g_vk_extent.height, g_vk_image_count);
    return 0;
}
#endif

static void note_frame_presented(void) {
    atomic_fetch_add(&g_vk_stats.frame_count, 1);
    uint64_t now = mach_absolute_time();
    if (g_fps_window_start_ns == 0) {
        g_fps_window_start_ns = now;
    }
    g_fps_window_frames++;
    uint64_t elapsed = now - g_fps_window_start_ns;
    if (elapsed >= 500000000ULL) {
        uint32_t fps = (uint32_t)((uint64_t)g_fps_window_frames * 1000000000ULL / elapsed);
        atomic_store(&g_vk_stats.current_fps, fps);
        g_fps_window_start_ns = now;
        g_fps_window_frames = 0;
    }
}

void aegis_vk_set_custom_driver(const char *path) {
    pthread_mutex_lock(&g_vk_mu);
    if (path && path[0]) {
        snprintf(g_custom_driver_path, sizeof(g_custom_driver_path), "%s", path);
    } else {
        g_custom_driver_path[0] = '\0';
    }
    pthread_mutex_unlock(&g_vk_mu);
}

#if defined(__ANDROID__)
int aegis_vk_attach_window(ANativeWindow *window) {
    pthread_mutex_lock(&g_vk_mu);
    if (g_native_window == window && g_vk_swapchain_ready) {
        pthread_mutex_unlock(&g_vk_mu);
        return 0;
    }
    destroy_swapchain_locked();
    if (g_native_window) {
        ANativeWindow_release(g_native_window);
        g_native_window = NULL;
    }
    if (window) {
        ANativeWindow_acquire(window);
        g_native_window = window;
        ensure_swapchain_locked();
    }
    pthread_mutex_unlock(&g_vk_mu);
    return 0;
}

void aegis_vk_detach_window(void) {
    aegis_vk_attach_window(NULL);
}

int aegis_vk_present_solid_color(float r, float g, float b, float a) {
    pthread_mutex_lock(&g_vk_mu);
    if (ensure_swapchain_locked() != 0) {
        pthread_mutex_unlock(&g_vk_mu);
        return -1;
    }
    vkWaitForFences(g_vk_ctx.device, 1, &g_vk_fence, VK_TRUE, UINT64_MAX);
    vkResetFences(g_vk_ctx.device, 1, &g_vk_fence);

    uint32_t img_idx = 0;
    VkResult res = vkAcquireNextImageKHR(g_vk_ctx.device, g_vk_swapchain, UINT64_MAX,
                                         g_vk_img_avail, VK_NULL_HANDLE, &img_idx);
    if (res != VK_SUCCESS && res != VK_SUBOPTIMAL_KHR) {
        pthread_mutex_unlock(&g_vk_mu);
        return -1;
    }

    vkResetCommandBuffer(g_vk_cmd_buf, 0);
    VkCommandBufferBeginInfo bi = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    vkBeginCommandBuffer(g_vk_cmd_buf, &bi);

    VkImageSubresourceRange range = {
        .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
        .baseMipLevel = 0, .levelCount = 1,
        .baseArrayLayer = 0, .layerCount = 1,
    };
    VkImageMemoryBarrier to_clear = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = 0,
        .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .image = g_vk_images[img_idx],
        .subresourceRange = range,
    };
    vkCmdPipelineBarrier(g_vk_cmd_buf,
                         VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, NULL, 0, NULL, 1, &to_clear);

    VkClearColorValue cv = { .float32 = { r, g, b, a } };
    vkCmdClearColorImage(g_vk_cmd_buf, g_vk_images[img_idx],
                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cv, 1, &range);

    VkImageMemoryBarrier to_present = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = 0,
        .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
        .image = g_vk_images[img_idx],
        .subresourceRange = range,
    };
    vkCmdPipelineBarrier(g_vk_cmd_buf,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                         0, 0, NULL, 0, NULL, 1, &to_present);
    vkEndCommandBuffer(g_vk_cmd_buf);

    VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo si = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .waitSemaphoreCount = 1,
        .pWaitSemaphores = &g_vk_img_avail,
        .pWaitDstStageMask = &wait_stage,
        .commandBufferCount = 1,
        .pCommandBuffers = &g_vk_cmd_buf,
        .signalSemaphoreCount = 1,
        .pSignalSemaphores = &g_vk_render_done,
    };
    vkQueueSubmit(g_vk_ctx.queue, 1, &si, g_vk_fence);

    VkPresentInfoKHR pi = {
        .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
        .waitSemaphoreCount = 1,
        .pWaitSemaphores = &g_vk_render_done,
        .swapchainCount = 1,
        .pSwapchains = &g_vk_swapchain,
        .pImageIndices = &img_idx,
    };
    vkQueuePresentKHR(g_vk_ctx.queue, &pi);
    note_frame_presented();
    pthread_mutex_unlock(&g_vk_mu);
    return 0;
}

int aegis_vk_present_image(
    VkImage src_image,
    VkImageLayout src_layout,
    uint32_t src_width,
    uint32_t src_height
) {
    pthread_mutex_lock(&g_vk_mu);
    if (ensure_swapchain_locked() != 0 || src_image == VK_NULL_HANDLE || src_width == 0 || src_height == 0) {
        pthread_mutex_unlock(&g_vk_mu);
        return -1;
    }

    vkWaitForFences(g_vk_ctx.device, 1, &g_vk_fence, VK_TRUE, UINT64_MAX);
    vkResetFences(g_vk_ctx.device, 1, &g_vk_fence);

    uint32_t img_idx = 0;
    VkResult res = vkAcquireNextImageKHR(g_vk_ctx.device, g_vk_swapchain, UINT64_MAX,
                                         g_vk_img_avail, VK_NULL_HANDLE, &img_idx);
    if (res != VK_SUCCESS && res != VK_SUBOPTIMAL_KHR) {
        pthread_mutex_unlock(&g_vk_mu);
        return -1;
    }

    vkResetCommandBuffer(g_vk_cmd_buf, 0);
    VkCommandBufferBeginInfo bi = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    vkBeginCommandBuffer(g_vk_cmd_buf, &bi);

    VkImageSubresourceRange range = {
        .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
        .baseMipLevel = 0, .levelCount = 1,
        .baseArrayLayer = 0, .layerCount = 1,
    };

    VkImageMemoryBarrier pre_barriers[2] = {
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
            .oldLayout = src_layout,
            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            .image = src_image,
            .subresourceRange = range,
        },
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = 0,
            .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .image = g_vk_images[img_idx],
            .subresourceRange = range,
        },
    };
    vkCmdPipelineBarrier(g_vk_cmd_buf,
                         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, NULL, 0, NULL, 2, pre_barriers);

    VkImageBlit blit = {
        .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
        .srcOffsets = { { 0, 0, 0 }, { (int32_t)src_width, (int32_t)src_height, 1 } },
        .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
        .dstOffsets = { { 0, 0, 0 }, { (int32_t)g_vk_extent.width, (int32_t)g_vk_extent.height, 1 } },
    };
    vkCmdBlitImage(g_vk_cmd_buf,
                   src_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   g_vk_images[img_idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   1, &blit, VK_FILTER_LINEAR);

    VkImageMemoryBarrier post_barriers[2] = {
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
            .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            .newLayout = src_layout,
            .image = src_image,
            .subresourceRange = range,
        },
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .dstAccessMask = 0,
            .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            .image = g_vk_images[img_idx],
            .subresourceRange = range,
        },
    };
    vkCmdPipelineBarrier(g_vk_cmd_buf,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         0, 0, NULL, 0, NULL, 2, post_barriers);
    vkEndCommandBuffer(g_vk_cmd_buf);

    VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo si = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .waitSemaphoreCount = 1,
        .pWaitSemaphores = &g_vk_img_avail,
        .pWaitDstStageMask = &wait_stage,
        .commandBufferCount = 1,
        .pCommandBuffers = &g_vk_cmd_buf,
        .signalSemaphoreCount = 1,
        .pSignalSemaphores = &g_vk_render_done,
    };
    vkQueueSubmit(g_vk_ctx.queue, 1, &si, g_vk_fence);

    VkPresentInfoKHR pi = {
        .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
        .waitSemaphoreCount = 1,
        .pWaitSemaphores = &g_vk_render_done,
        .swapchainCount = 1,
        .pSwapchains = &g_vk_swapchain,
        .pImageIndices = &img_idx,
    };
    vkQueuePresentKHR(g_vk_ctx.queue, &pi);
    note_frame_presented();
    pthread_mutex_unlock(&g_vk_mu);
    return 0;
}
#endif

uint32_t aegis_vk_get_fps(void) { return atomic_load(&g_vk_stats.current_fps); }
uint64_t aegis_vk_get_frame_count(void) { return atomic_load(&g_vk_stats.frame_count); }
bool aegis_vk_is_custom_driver_active(void) { return atomic_load(&g_vk_stats.custom_driver_active) != 0; }
const char *aegis_vk_get_driver_name(void) {
    return g_vk_stats.driver_name[0] ? g_vk_stats.driver_name : "Vulkan Headless";
}

// ---- ps4_metal_screen.h surface contract backed by Android Vulkan ----

int ps4_metal_screen_init(int width, int height, const char *title) {
    (void)title;
    atomic_store(&g_vk_stats.width, (uint32_t)width);
    atomic_store(&g_vk_stats.height, (uint32_t)height);
    AEGIS_LOGI("Vulkan VideoOut screen initialized: %dx%d", width, height);
    return 0;
}

int ps4_metal_screen_present_frame(const void *pixels, size_t pitch, int width, int height) {
    (void)pixels;
    (void)pitch;
    (void)width;
    (void)height;
#if defined(__ANDROID__)
    pthread_mutex_lock(&g_vk_mu);
    if (ensure_swapchain_locked() != 0 || !pixels || width <= 0 || height <= 0) {
        pthread_mutex_unlock(&g_vk_mu);
        note_frame_presented();
        return 0;
    }

    uint32_t copy_w = (uint32_t)width < g_vk_extent.width ? (uint32_t)width : g_vk_extent.width;
    uint32_t copy_h = (uint32_t)height < g_vk_extent.height ? (uint32_t)height : g_vk_extent.height;
    size_t needed = (size_t)copy_w * (size_t)copy_h * 4;
    if (needed > g_staging_size) {
        if (g_staging_mapped) {
            vkUnmapMemory(g_vk_ctx.device, g_staging_mem);
            g_staging_mapped = NULL;
        }
        if (g_staging_buf != VK_NULL_HANDLE) vkDestroyBuffer(g_vk_ctx.device, g_staging_buf, NULL);
        if (g_staging_mem != VK_NULL_HANDLE) vkFreeMemory(g_vk_ctx.device, g_staging_mem, NULL);
        VkBufferCreateInfo bci = {
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = needed,
            .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        };
        if (vkCreateBuffer(g_vk_ctx.device, &bci, NULL, &g_staging_buf) != VK_SUCCESS) {
            pthread_mutex_unlock(&g_vk_mu);
            return -1;
        }
        VkMemoryRequirements mr;
        vkGetBufferMemoryRequirements(g_vk_ctx.device, g_staging_buf, &mr);
        VkMemoryAllocateInfo mai = {
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .allocationSize = mr.size,
            .memoryTypeIndex = find_memory_type_locked(
                mr.memoryTypeBits,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT),
        };
        vkAllocateMemory(g_vk_ctx.device, &mai, NULL, &g_staging_mem);
        vkBindBufferMemory(g_vk_ctx.device, g_staging_buf, g_staging_mem, 0);
        vkMapMemory(g_vk_ctx.device, g_staging_mem, 0, needed, 0, &g_staging_mapped);
        g_staging_size = needed;
    }

    vkWaitForFences(g_vk_ctx.device, 1, &g_vk_fence, VK_TRUE, UINT64_MAX);
    vkResetFences(g_vk_ctx.device, 1, &g_vk_fence);

    const uint8_t *src = (const uint8_t *)pixels;
    uint8_t *dst = (uint8_t *)g_staging_mapped;
    size_t row_bytes = (size_t)copy_w * 4;
    for (uint32_t y = 0; y < copy_h; y++) {
        memcpy(dst + y * row_bytes, src + y * pitch, row_bytes);
    }

    uint32_t img_idx = 0;
    VkResult res = vkAcquireNextImageKHR(g_vk_ctx.device, g_vk_swapchain, UINT64_MAX,
                                         g_vk_img_avail, VK_NULL_HANDLE, &img_idx);
    if (res != VK_SUCCESS && res != VK_SUBOPTIMAL_KHR) {
        pthread_mutex_unlock(&g_vk_mu);
        return -1;
    }

    vkResetCommandBuffer(g_vk_cmd_buf, 0);
    VkCommandBufferBeginInfo bi = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    vkBeginCommandBuffer(g_vk_cmd_buf, &bi);

    VkImageSubresourceRange range = {
        .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
        .baseMipLevel = 0, .levelCount = 1,
        .baseArrayLayer = 0, .layerCount = 1,
    };
    VkImageMemoryBarrier to_dst = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .image = g_vk_images[img_idx],
        .subresourceRange = range,
    };
    vkCmdPipelineBarrier(g_vk_cmd_buf, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, NULL, 0, NULL, 1, &to_dst);

    VkBufferImageCopy region = {
        .bufferOffset = 0,
        .bufferRowLength = copy_w,
        .bufferImageHeight = copy_h,
        .imageSubresource = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .mipLevel = 0, .baseArrayLayer = 0, .layerCount = 1 },
        .imageOffset = { 0, 0, 0 },
        .imageExtent = { copy_w, copy_h, 1 },
    };
    vkCmdCopyBufferToImage(g_vk_cmd_buf, g_staging_buf, g_vk_images[img_idx],
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

    VkImageMemoryBarrier to_present = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
        .image = g_vk_images[img_idx],
        .subresourceRange = range,
    };
    vkCmdPipelineBarrier(g_vk_cmd_buf, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                         0, 0, NULL, 0, NULL, 1, &to_present);
    vkEndCommandBuffer(g_vk_cmd_buf);

    VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo si = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .waitSemaphoreCount = 1,
        .pWaitSemaphores = &g_vk_img_avail,
        .pWaitDstStageMask = &wait_stage,
        .commandBufferCount = 1,
        .pCommandBuffers = &g_vk_cmd_buf,
        .signalSemaphoreCount = 1,
        .pSignalSemaphores = &g_vk_render_done,
    };
    vkQueueSubmit(g_vk_ctx.queue, 1, &si, g_vk_fence);

    VkPresentInfoKHR pi = {
        .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
        .waitSemaphoreCount = 1,
        .pWaitSemaphores = &g_vk_render_done,
        .swapchainCount = 1,
        .pSwapchains = &g_vk_swapchain,
        .pImageIndices = &img_idx,
    };
    vkQueuePresentKHR(g_vk_ctx.queue, &pi);
    pthread_mutex_unlock(&g_vk_mu);
#endif
    note_frame_presented();
    return 0;
}

void ps4_metal_screen_destroy(void) {
#if defined(__ANDROID__)
    pthread_mutex_lock(&g_vk_mu);
    destroy_swapchain_locked();
    pthread_mutex_unlock(&g_vk_mu);
#endif
}
