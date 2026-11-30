#include "sdl_vulkan_multiview_query.h"

// Query the adapter before enabling logical device features.
static void AF_QueryMultiview(VulkanRenderer *renderer, bool core)
{
    AF_VulkanStereoSupport support = AF_QueryStereoSupport(
        vkGetInstanceProcAddr, renderer->instance, renderer->physicalDevice, core,
        renderer->supports.KHR_multiview, renderer->supportsPhysicalDeviceProperties2,
        renderer->supports.KHR_portability_subset);
    renderer->maxMultiviewViews = support.maxViews;
    renderer->supportsMultiview = support.maxViews >= 2;
    renderer->supportsMultiviewMSAA = support.multisample;
}

static SDL_GPURenderPass *AF_VulkanBeginMultiview(SDL_GPUCommandBuffer *commands,
    const SDL_GPUColorTargetInfo *colors, Uint32 count, const SDL_GPUDepthStencilTargetInfo *depth)
{
    SDL_GPURenderPassCreateInfo createInfo;
    SDL_zero(createInfo);
    createInfo.color_target_infos = colors;
    createInfo.num_color_targets = count;
    createInfo.depth_stencil_target_info = depth;
    createInfo.view_mask = 0x3u;
    return SDL_BeginGPURenderPassEx(commands, &createInfo);
}

static const AF_GpuMultiview AF_multiview = { AF_VulkanBeginMultiview };
