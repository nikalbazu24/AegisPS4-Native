// SPDX-License-Identifier: GPL-2.0-or-later

#include "aegis_platform_compat.h"
#include "ps4_metal_screen.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__ANDROID__)
#define VK_USE_PLATFORM_ANDROID_KHR
#include <android/native_window.h>
#include <vulkan/vulkan.h>
#endif

typedef struct AegisVulkanStats {
    _Atomic uint64_t frame_count;
    _Atomic uint32_t current_fps;
    _Atomic uint32_t width;
    _Atomic uint32_t height;
    char driver_name[128];
} AegisVulkanStats;

static AegisVulkanStats g_vk_stats = {0};
static pthread_mutex_t g_vk_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_fps_window_start_ns = 0;
static uint32_t g_fps_window_frames = 0;
static char g_custom_driver_path[512] = {0};

#if defined(__ANDROID__)
static ANativeWindow *g_native_window = NULL;
static void *g_vk_lib = NULL;
static PFN_vkGetInstanceProcAddr g_vkGetInstanceProcAddr = NULL;
static VkInstance g_vk_instance = VK_NULL_HANDLE;
static VkPhysicalDevice g_vk_phys = VK_NULL_HANDLE;
static VkDevice g_vk_device = VK_NULL_HANDLE;
static VkQueue g_vk_queue = VK_NULL_HANDLE;
static uint32_t g_vk_queue_family = 0;
static VkSurfaceKHR g_vk_surface = VK_NULL_HANDLE;
static VkSwapchainKHR g_vk_swapchain = VK_NULL_HANDLE;
static VkFormat g_vk_format = VK_FORMAT_R8G8B8A8_UNORM;
static VkExtent2D g_vk_extent = {0, 0};
static VkImage g_vk_images[4] = {0};
static uint32_t g_vk_image_count = 0;
static VkCommandPool g_vk_cmd_pool = VK_NULL_HANDLE;
static VkCommandBuffer g_vk_cmd_buf = VK_NULL_HANDLE;
static VkSemaphore g_vk_img_avail = VK_NULL_HANDLE;
static VkSemaphore g_vk_render_done = VK_NULL_HANDLE;
static VkFence g_vk_fence = VK_NULL_HANDLE;
static VkBuffer g_staging_buf = VK_NULL_HANDLE;
static VkDeviceMemory g_staging_mem = VK_NULL_HANDLE;
static size_t g_staging_size = 0;
static void *g_staging_mapped = NULL;
static bool g_vk_ready = false;

static uint32_t find_memory_type(uint32_t type_filter, VkMemoryPropertyFlags props) {
    VkPhysicalDeviceMemoryProperties mem_props;
    vkGetPhysicalDeviceMemoryProperties(g_vk_phys, &mem_props);
    for (uint32_t i = 0; i < mem_props.memoryTypeCount; i++) {
        if ((type_filter & (1u << i)) &&
            (mem_props.memoryTypes[i].propertyFlags & props) == props) {
            return i;
        }
    }
    return 0;
}

static void destroy_swapchain_locked(void) {
    if (g_vk_device != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(g_vk_device);
    }
    if (g_staging_mapped && g_vk_device != VK_NULL_HANDLE) {
        vkUnmapMemory(g_vk_device, g_staging_mem);
        g_staging_mapped = NULL;
    }
    if (g_staging_buf != VK_NULL_HANDLE) {
        vkDestroyBuffer(g_vk_device, g_staging_buf, NULL);
        g_staging_buf = VK_NULL_HANDLE;
    }
    if (g_staging_mem != VK_NULL_HANDLE) {
        vkFreeMemory(g_vk_device, g_staging_mem, NULL);
        g_staging_mem = VK_NULL_HANDLE;
    }
    g_staging_size = 0;
    if (g_vk_swapchain != VK_NULL_HANDLE) {
        vkDestroySwapchainKHR(g_vk_device, g_vk_swapchain, NULL);
        g_vk_swapchain = VK_NULL_HANDLE;
    }
    if (g_vk_surface != VK_NULL_HANDLE) {
        vkDestroySurfaceKHR(g_vk_instance, g_vk_surface, NULL);
        g_vk_surface = VK_NULL_HANDLE;
    }
    g_vk_ready = false;
}

static int ensure_vulkan_initialized_locked(void) {
    if (!g_native_window) {
        return -1;
    }
    if (g_vk_ready) {
        return 0;
    }

    if (g_vk_instance == VK_NULL_HANDLE) {
        if (g_custom_driver_path[0] != '\0') {
            g_vk_lib = dlopen(g_custom_driver_path, RTLD_NOW | RTLD_LOCAL);
            if (g_vk_lib) {
                g_vkGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)dlsym(g_vk_lib, "vk_icdGetInstanceProcAddr");
                if (!g_vkGetInstanceProcAddr) {
                    g_vkGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)dlsym(g_vk_lib, "vkGetInstanceProcAddr");
                }
                AEGIS_LOGI("Loaded custom Vulkan driver (Turnip): %s", g_custom_driver_path);
            } else {
                AEGIS_LOGW("Failed to load custom Vulkan driver %s: %s (falling back to system Vulkan)",
                           g_custom_driver_path, dlerror());
            }
        }

        VkApplicationInfo app_info = {
            .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
            .pApplicationName = "AegisPS4-Native",
            .applicationVersion = VK_MAKE_VERSION(0, 1, 0),
            .pEngineName = "AegisPS4-GNM-VK",
            .engineVersion = VK_MAKE_VERSION(0, 1, 0),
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
        if (vkCreateInstance(&inst_ci, NULL, &g_vk_instance) != VK_SUCCESS) {
            AEGIS_LOGE("vkCreateInstance failed");
            return -1;
        }
    }

    VkAndroidSurfaceCreateInfoKHR surf_ci = {
        .sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR,
        .window = g_native_window,
    };
    if (vkCreateAndroidSurfaceKHR(g_vk_instance, &surf_ci, NULL, &g_vk_surface) != VK_SUCCESS) {
        AEGIS_LOGE("vkCreateAndroidSurfaceKHR failed");
        return -1;
    }

    if (g_vk_device == VK_NULL_HANDLE) {
        uint32_t gpu_count = 0;
        vkEnumeratePhysicalDevices(g_vk_instance, &gpu_count, NULL);
        if (gpu_count == 0) {
            AEGIS_LOGE("No Vulkan physical devices found");
            return -1;
        }
        VkPhysicalDevice gpus[4];
        if (gpu_count > 4) gpu_count = 4;
        vkEnumeratePhysicalDevices(g_vk_instance, &gpu_count, gpus);
        g_vk_phys = gpus[0];

        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(g_vk_phys, &props);
        snprintf(g_vk_stats.driver_name, sizeof(g_vk_stats.driver_name), "%s", props.deviceName);
        AEGIS_LOGI("Vulkan GPU: %s (API %u.%u.%u)",
                   props.deviceName,
                   VK_VERSION_MAJOR(props.apiVersion),
                   VK_VERSION_MINOR(props.apiVersion),
                   VK_VERSION_PATCH(props.apiVersion));

        uint32_t qf_count = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(g_vk_phys, &qf_count, NULL);
        VkQueueFamilyProperties qfs[16];
        if (qf_count > 16) qf_count = 16;
        vkGetPhysicalDeviceQueueFamilyProperties(g_vk_phys, &qf_count, qfs);
        g_vk_queue_family = 0;
        for (uint32_t i = 0; i < qf_count; i++) {
            VkBool32 present = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(g_vk_phys, i, g_vk_surface, &present);
            if ((qfs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && present) {
                g_vk_queue_family = i;
                break;
            }
        }

        float prio = 1.0f;
        VkDeviceQueueCreateInfo q_ci = {
            .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
            .queueFamilyIndex = g_vk_queue_family,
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
        };
        if (vkCreateDevice(g_vk_phys, &dev_ci, NULL, &g_vk_device) != VK_SUCCESS) {
            AEGIS_LOGE("vkCreateDevice failed");
            return -1;
        }
        vkGetDeviceQueue(g_vk_device, g_vk_queue_family, 0, &g_vk_queue);

        VkCommandPoolCreateInfo pool_ci = {
            .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
            .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
            .queueFamilyIndex = g_vk_queue_family,
        };
        vkCreateCommandPool(g_vk_device, &pool_ci, NULL, &g_vk_cmd_pool);

        VkCommandBufferAllocateInfo cb_ai = {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool = g_vk_cmd_pool,
            .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
            .commandBufferCount = 1,
        };
        vkAllocateCommandBuffers(g_vk_device, &cb_ai, &g_vk_cmd_buf);

        VkSemaphoreCreateInfo sem_ci = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
        vkCreateSemaphore(g_vk_device, &sem_ci, NULL, &g_vk_img_avail);
        vkCreateSemaphore(g_vk_device, &sem_ci, NULL, &g_vk_render_done);

        VkFenceCreateInfo fence_ci = {
            .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
            .flags = VK_FENCE_CREATE_SIGNALED_BIT,
        };
        vkCreateFence(g_vk_device, &fence_ci, NULL, &g_vk_fence);
    }

    VkSurfaceCapabilitiesKHR caps;
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_vk_phys, g_vk_surface, &caps);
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
    if (vkCreateSwapchainKHR(g_vk_device, &sc_ci, NULL, &g_vk_swapchain) != VK_SUCCESS) {
        AEGIS_LOGE("vkCreateSwapchainKHR failed");
        return -1;
    }
    g_vk_image_count = 4;
    vkGetSwapchainImagesKHR(g_vk_device, g_vk_swapchain, &g_vk_image_count, g_vk_images);
    g_vk_ready = true;
    AEGIS_LOGI("Vulkan swapchain ready: %ux%u (%u images)", g_vk_extent.width, g_vk_extent.height, g_vk_image_count);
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
    if (g_native_window == window && g_vk_ready) {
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
        ensure_vulkan_initialized_locked();
    }
    pthread_mutex_unlock(&g_vk_mu);
    return 0;
}

void aegis_vk_detach_window(void) {
    aegis_vk_attach_window(NULL);
}

int aegis_vk_present_solid_color(float r, float g, float b, float a) {
    pthread_mutex_lock(&g_vk_mu);
    if (ensure_vulkan_initialized_locked() != 0) {
        pthread_mutex_unlock(&g_vk_mu);
        return -1;
    }
    vkWaitForFences(g_vk_device, 1, &g_vk_fence, VK_TRUE, UINT64_MAX);
    vkResetFences(g_vk_device, 1, &g_vk_fence);

    uint32_t img_idx = 0;
    VkResult res = vkAcquireNextImageKHR(g_vk_device, g_vk_swapchain, UINT64_MAX,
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
    vkQueueSubmit(g_vk_queue, 1, &si, g_vk_fence);

    VkPresentInfoKHR pi = {
        .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
        .waitSemaphoreCount = 1,
        .pWaitSemaphores = &g_vk_render_done,
        .swapchainCount = 1,
        .pSwapchains = &g_vk_swapchain,
        .pImageIndices = &img_idx,
    };
    vkQueuePresentKHR(g_vk_queue, &pi);
    note_frame_presented();
    pthread_mutex_unlock(&g_vk_mu);
    return 0;
}
#endif

uint32_t aegis_vk_get_fps(void) { return atomic_load(&g_vk_stats.current_fps); }
uint64_t aegis_vk_get_frame_count(void) { return atomic_load(&g_vk_stats.frame_count); }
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
    if (ensure_vulkan_initialized_locked() != 0 || !pixels || width <= 0 || height <= 0) {
        pthread_mutex_unlock(&g_vk_mu);
        note_frame_presented();
        return 0;
    }

    uint32_t copy_w = (uint32_t)width < g_vk_extent.width ? (uint32_t)width : g_vk_extent.width;
    uint32_t copy_h = (uint32_t)height < g_vk_extent.height ? (uint32_t)height : g_vk_extent.height;
    size_t needed = (size_t)copy_w * (size_t)copy_h * 4;
    if (needed > g_staging_size) {
        if (g_staging_mapped) {
            vkUnmapMemory(g_vk_device, g_staging_mem);
            g_staging_mapped = NULL;
        }
        if (g_staging_buf != VK_NULL_HANDLE) vkDestroyBuffer(g_vk_device, g_staging_buf, NULL);
        if (g_staging_mem != VK_NULL_HANDLE) vkFreeMemory(g_vk_device, g_staging_mem, NULL);
        VkBufferCreateInfo bci = {
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = needed,
            .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        };
        if (vkCreateBuffer(g_vk_device, &bci, NULL, &g_staging_buf) != VK_SUCCESS) {
            pthread_mutex_unlock(&g_vk_mu);
            return -1;
        }
        VkMemoryRequirements mr;
        vkGetBufferMemoryRequirements(g_vk_device, g_staging_buf, &mr);
        VkMemoryAllocateInfo mai = {
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .allocationSize = mr.size,
            .memoryTypeIndex = find_memory_type(mr.memoryTypeBits,
                                                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT),
        };
        vkAllocateMemory(g_vk_device, &mai, NULL, &g_staging_mem);
        vkBindBufferMemory(g_vk_device, g_staging_buf, g_staging_mem, 0);
        vkMapMemory(g_vk_device, g_staging_mem, 0, needed, 0, &g_staging_mapped);
        g_staging_size = needed;
    }

    vkWaitForFences(g_vk_device, 1, &g_vk_fence, VK_TRUE, UINT64_MAX);
    vkResetFences(g_vk_device, 1, &g_vk_fence);

    const uint8_t *src = (const uint8_t *)pixels;
    uint8_t *dst = (uint8_t *)g_staging_mapped;
    size_t row_bytes = (size_t)copy_w * 4;
    for (uint32_t y = 0; y < copy_h; y++) {
        memcpy(dst + y * row_bytes, src + y * pitch, row_bytes);
    }

    uint32_t img_idx = 0;
    VkResult res = vkAcquireNextImageKHR(g_vk_device, g_vk_swapchain, UINT64_MAX,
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
    vkQueueSubmit(g_vk_queue, 1, &si, g_vk_fence);

    VkPresentInfoKHR pi = {
        .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
        .waitSemaphoreCount = 1,
        .pWaitSemaphores = &g_vk_render_done,
        .swapchainCount = 1,
        .pSwapchains = &g_vk_swapchain,
        .pImageIndices = &img_idx,
    };
    vkQueuePresentKHR(g_vk_queue, &pi);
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
