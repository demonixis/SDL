// Included after SDL's multiview pass helper and after the runtime selected the physical device.
#include "sdl_vulkan_density_map.h"
#include "sdl_vulkan_shading_rate.h"

static bool VULKAN_INTERNAL_QueryFoveationShadingRate(
    VulkanRenderer *renderer,
    Uint32 version,
    PFN_vkGetPhysicalDeviceFeatures2 getFeatures,
    PFN_vkGetPhysicalDeviceProperties2 getProperties)
{
    if (!renderer->supports.KHR_fragment_shading_rate ||
        (version < VK_API_VERSION_1_2 && !renderer->supports.KHR_create_renderpass2) ||
        (version < VK_API_VERSION_1_1 && !(renderer->supports.KHR_multiview && renderer->supports.KHR_maintenance2))) {
        return false;
    }
    PFN_vkGetPhysicalDeviceFragmentShadingRatesKHR getRates = (PFN_vkGetPhysicalDeviceFragmentShadingRatesKHR)
        vkGetInstanceProcAddr(renderer->instance, "vkGetPhysicalDeviceFragmentShadingRatesKHR");
    return VULKAN_INTERNAL_QueryShadingRate(
        renderer->physicalDevice,
        getFeatures,
        getProperties,
        renderer->vkGetPhysicalDeviceFormatProperties,
        renderer->vkGetPhysicalDeviceImageFormatProperties,
        getRates,
        &renderer->foveationState);
}

static bool VULKAN_INTERNAL_QueryFoveationDensityMap(
    VulkanRenderer *renderer,
    Uint32 version,
    PFN_vkGetPhysicalDeviceFeatures2 getFeatures,
    PFN_vkGetPhysicalDeviceProperties2 getProperties)
{
    if (!renderer->supports.EXT_fragment_density_map) {
        return false;
    }
    const bool hasRenderPass2 =
        (version >= VK_API_VERSION_1_2) ||
        (renderer->supports.KHR_create_renderpass2 &&
         (version >= VK_API_VERSION_1_1 || (renderer->supports.KHR_multiview && renderer->supports.KHR_maintenance2)));
    return VULKAN_INTERNAL_QueryDensityMap(
        renderer->physicalDevice,
        getFeatures,
        getProperties,
        renderer->vkGetPhysicalDeviceFormatProperties,
        renderer->vkGetPhysicalDeviceImageFormatProperties,
        renderer->supports.EXT_fragment_density_map2 != 0,
        renderer->supports.EXT_fragment_density_map_offset != 0,
        renderer->supports.QCOM_fragment_density_map_offset != 0,
        hasRenderPass2,
        &renderer->foveationState);
}

static void VULKAN_INTERNAL_QueryFoveation(VulkanRenderer *renderer, Uint32 version)
{
    const bool core = version >= VK_API_VERSION_1_1;
    if (!core && !renderer->supportsPhysicalDeviceProperties2) {
        return;
    }
    PFN_vkGetPhysicalDeviceFeatures2 getFeatures = (PFN_vkGetPhysicalDeviceFeatures2)
        vkGetInstanceProcAddr(renderer->instance, core ? "vkGetPhysicalDeviceFeatures2" : "vkGetPhysicalDeviceFeatures2KHR");
    PFN_vkGetPhysicalDeviceProperties2 getProperties = (PFN_vkGetPhysicalDeviceProperties2)
        vkGetInstanceProcAddr(renderer->instance, core ? "vkGetPhysicalDeviceProperties2" : "vkGetPhysicalDeviceProperties2KHR");
    if (!getFeatures || !getProperties) {
        return;
    }
#ifdef SDL_PLATFORM_ANDROID
    if (VULKAN_INTERNAL_QueryFoveationDensityMap(renderer, version, getFeatures, getProperties)) {
        return;
    }
    VULKAN_INTERNAL_QueryFoveationShadingRate(renderer, version, getFeatures, getProperties);
#else
    if (VULKAN_INTERNAL_QueryFoveationShadingRate(renderer, version, getFeatures, getProperties)) {
        return;
    }
    VULKAN_INTERNAL_QueryFoveationDensityMap(renderer, version, getFeatures, getProperties);
#endif
}

// Legacy property bridge routed through SDL_BeginGPURenderPassEx.
static SDL_GPURenderPass *AF_VulkanBeginFoveated(
    SDL_GPUCommandBuffer *commands,
    const SDL_GPUColorTargetInfo *colors,
    Uint32 count,
    const SDL_GPUDepthStencilTargetInfo *depth,
    bool multiview,
    SDL_GPUTexture *map)
{
    if (!commands || !map) {
        SDL_SetError("Invalid Vulkan foveation map or command buffer");
        return NULL;
    }

    SDL_GPURenderPassCreateInfo createInfo;
    SDL_zero(createInfo);
    createInfo.color_target_infos = colors;
    createInfo.num_color_targets = count;
    createInfo.depth_stencil_target_info = depth;
    createInfo.view_mask = multiview ? 0x3u : 0u;
    createInfo.foveation_map = map;
    return SDL_BeginGPURenderPassEx(commands, &createInfo);
}
