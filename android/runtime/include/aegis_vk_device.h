// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef AEGIS_VK_DEVICE_H
#define AEGIS_VK_DEVICE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(__ANDROID__)
#define VK_USE_PLATFORM_ANDROID_KHR
#include <android/native_window.h>
#include <vulkan/vulkan.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

void aegis_vk_set_custom_driver(const char *path);
uint32_t aegis_vk_get_fps(void);
uint64_t aegis_vk_get_frame_count(void);
const char *aegis_vk_get_driver_name(void);
bool aegis_vk_is_custom_driver_active(void);

#if defined(__ANDROID__)
typedef struct AegisVkContext {
    VkInstance instance;
    VkPhysicalDevice physical_device;
    VkDevice device;
    VkQueue queue;
    uint32_t queue_family;
    VkCommandPool command_pool;
    VkPhysicalDeviceProperties props;
    VkPhysicalDeviceMemoryProperties mem_props;
    uint32_t subgroup_size;
    uint32_t max_push_constants_size;
    bool robust_buffer_access;
    bool custom_driver_loaded;
    PFN_vkGetInstanceProcAddr get_instance_proc_addr;
    PFN_vkGetDeviceProcAddr get_device_proc_addr;
} AegisVkContext;

int aegis_vk_attach_window(ANativeWindow *window);
void aegis_vk_detach_window(void);
int aegis_vk_present_solid_color(float r, float g, float b, float a);

// Ensures VkInstance/VkPhysicalDevice/VkDevice/VkQueue are created (even headless before
// a SurfaceView attaches) and returns a pointer to the shared context, or NULL on failure.
const AegisVkContext *aegis_vk_ensure_device(void);
void aegis_vk_lock(void);
void aegis_vk_unlock(void);
uint32_t aegis_vk_find_memory_type(uint32_t type_filter, VkMemoryPropertyFlags props);

// Blits a GPU-rendered VkImage directly to the active Android VkSwapchainKHR image and presents.
// Caller must NOT hold aegis_vk_lock(); this function synchronizes internally.
int aegis_vk_present_image(
    VkImage src_image,
    VkImageLayout src_layout,
    uint32_t src_width,
    uint32_t src_height
);
#endif

// Live GNM / SPIR-V telemetry exposed to JNI and AYN Thor Dual-Screen Companion HUD.
uint32_t aegis_gnm_get_shaders_compiled(void);
uint32_t aegis_gnm_get_pipelines_cached(void);
uint64_t aegis_gnm_get_draw_calls(void);
uint64_t aegis_gnm_get_compute_dispatches(void);
void aegis_gnm_set_shader_cache_dir(const char *dir);

#ifdef __cplusplus
}
#endif

#endif // AEGIS_VK_DEVICE_H
