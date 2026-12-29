/* The few Vulkan functions AMD's backend calls by name: the console has no Vulkan loader, so they are looked up in the driver that is
 * linked into the app. SPDX-License-Identifier: GPL-3.0-or-later */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <stdio.h>
#include <string.h>
extern "C" PFN_vkVoidFunction vk_icdGetInstanceProcAddr(VkInstance, const char*);
static VkInstance g_instance;
extern "C" void ps5_fsr_instance(VkInstance i) { g_instance = i; }
/* whether the game's device has 16-bit numbers in shaders turned on (else AMD's plain shaders are used) */
static int g_f16 = 1;
static void (*g_log)(const char*);
extern "C" void ps5_fsr_log(void (*f)(const char*)) { g_log = f; }
extern "C" int ffx_failed(const char* file, int line, const char* what, int code)
{
    static int n;
    const char* s = strrchr(file, '/');
    char t[300];
    if (g_log && n++ < 30) { snprintf(t, sizeof t, "%s:%d: %.180s -> %#x", s ? s + 1 : file, line, what, (unsigned)code); g_log(t); }
    return code;
}
extern "C" void ps5_fsr_f16(int on) { g_f16 = on; }
#define CALL(name) ((PFN_##name)vk_icdGetInstanceProcAddr(g_instance, #name))
extern "C" {
/* AMD's code uses whatever the GPU could do; the game's device only turned some of it on (a call into the rest is a null pointer).
 * Only the two extensions that change which shaders are picked are passed on. */
VkResult VKAPI_CALL ffxvkEnumerateDeviceExtensionProperties(VkPhysicalDevice d, const char* l, uint32_t* n, VkExtensionProperties* p)
{
    static VkExtensionProperties all[512];
    uint32_t c = 512, k = 0;
    VkResult r = CALL(vkEnumerateDeviceExtensionProperties)(d, l, &c, all);
    if (r < 0) return r;
    for (uint32_t i = 0; i < c; i++)
        if (!strcmp(all[i].extensionName, "VK_EXT_subgroup_size_control") || (g_f16 && !strcmp(all[i].extensionName, "VK_KHR_shader_float16_int8"))) {
            if (p && k < *n) p[k] = all[i];
            k++;
        }
    *n = k;
    return VK_SUCCESS;
}
void VKAPI_CALL ffxvkGetPhysicalDeviceFeatures(VkPhysicalDevice d, VkPhysicalDeviceFeatures* p) { CALL(vkGetPhysicalDeviceFeatures)(d, p); }
void VKAPI_CALL ffxvkGetPhysicalDeviceFeatures2(VkPhysicalDevice d, VkPhysicalDeviceFeatures2* p) { CALL(vkGetPhysicalDeviceFeatures2)(d, p); }
void VKAPI_CALL ffxvkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice d, VkPhysicalDeviceMemoryProperties* p) { CALL(vkGetPhysicalDeviceMemoryProperties)(d, p); }
void VKAPI_CALL ffxvkGetPhysicalDeviceProperties(VkPhysicalDevice d, VkPhysicalDeviceProperties* p) { CALL(vkGetPhysicalDeviceProperties)(d, p); }
void VKAPI_CALL ffxvkGetPhysicalDeviceProperties2(VkPhysicalDevice d, VkPhysicalDeviceProperties2* p) { CALL(vkGetPhysicalDeviceProperties2)(d, p); }
PFN_vkVoidFunction VKAPI_CALL ffxvkGetDeviceProcAddr(VkDevice d, const char* n) { return CALL(vkGetDeviceProcAddr)(d, n); }
VkResult VKAPI_CALL ffxvkCreateBuffer(VkDevice d, const VkBufferCreateInfo* i, const VkAllocationCallbacks* a, VkBuffer* b) { return ((PFN_vkCreateBuffer)ffxvkGetDeviceProcAddr(d, "vkCreateBuffer"))(d, i, a, b); }
}
