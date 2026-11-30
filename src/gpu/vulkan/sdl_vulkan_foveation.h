// Included after SDL's multiview pass helper and after the runtime selected the physical device.
#include "sdl_vulkan_density_map.h"
#include "sdl_vulkan_shading_rate.h"

static bool AF_QueryShadingRates(VulkanRenderer *renderer, Uint32 version,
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
    return AF_QueryRateAttachment(renderer->physicalDevice, getFeatures, getProperties,
                                  renderer->vkGetPhysicalDeviceFormatProperties,
                                  renderer->vkGetPhysicalDeviceImageFormatProperties, getRates, &renderer->foveation);
}

static void AF_QueryFoveation(VulkanRenderer *renderer, Uint32 version)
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
    if (renderer->supports.EXT_fragment_density_map &&
        AF_QueryDensityMap(renderer->physicalDevice, getFeatures, getProperties, renderer->vkGetPhysicalDeviceImageFormatProperties, &renderer->foveation)) {
        return;
    }
    AF_QueryShadingRates(renderer, version, getFeatures, getProperties);
#else
    if (AF_QueryShadingRates(renderer, version, getFeatures, getProperties)) {
        return;
    }
    if (renderer->supports.EXT_fragment_density_map) {
        AF_QueryDensityMap(renderer->physicalDevice, getFeatures, getProperties, renderer->vkGetPhysicalDeviceImageFormatProperties, &renderer->foveation);
    }
#endif
}

// An OpenXR runtime or a caller can have requested a promoted dependency already.
static void AF_AppendDeviceExtension(const char **extensions, Uint32 *count, const char *name)
{
    for (Uint32 i = 0; i < *count; ++i) {
        if (SDL_strcmp(extensions[i], name) == 0) {
            return;
        }
    }
    extensions[(*count)++] = name;
}

static SDL_GPURenderPass *AF_VulkanBeginFoveated(SDL_GPUCommandBuffer *commands,
    const SDL_GPUColorTargetInfo *colors, Uint32 count, const SDL_GPUDepthStencilTargetInfo *depth,
    bool multiview, SDL_GPUTexture *map)
{
    VulkanCommandBuffer *cmd = (VulkanCommandBuffer *)commands;
    VulkanTextureContainer *container = (VulkanTextureContainer *)map;
    if (!cmd || !container || !colors || !count || !colors[0].texture || count > MAX_COLOR_TARGET_BINDINGS ||
        cmd->foveationMap || !container->activeTexture->foveationMap) {
        SDL_SetError("Invalid Vulkan foveation map or scene attachments");
        return NULL;
    }
    const AF_GpuFoveation *caps = &cmd->renderer->foveation;
    const SDL_GPUTextureCreateInfo *output = &((VulkanTextureContainer *)colors[0].texture)->header.info;
    const SDL_GPUTextureCreateInfo *info = &container->header.info;
    if (!AF_FoveationSupportsSamples(caps, output->sample_count) ||
        colors[0].mip_level != 0 || info->width != (output->width - 1) / caps->texelWidth + 1 ||
        info->height != (output->height - 1) / caps->texelHeight + 1 ||
        (info->layer_count_or_depth != 1 && !(multiview && caps->layered && info->layer_count_or_depth == 2))) {
        SDL_SetError("Incompatible Vulkan foveation map size, sample count or layers");
        return NULL;
    }
    cmd->foveationMap = container->activeTexture;
    SDL_GPURenderPass *pass = multiview ? AF_VulkanBeginMultiview(commands, colors, count, depth) :
                                         SDL_BeginGPURenderPass(commands, colors, count, depth);
    if (!pass) {
        cmd->foveationMap = NULL;
    } else if (!cmd->renderPassStarted) {
        SDL_EndGPURenderPass(pass);
        return NULL;
    }
    return pass;
}
