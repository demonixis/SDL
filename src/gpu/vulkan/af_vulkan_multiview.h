#include "sdl_vulkan_multiview_query.h"

// Query the adapter chosen by the OpenXR runtime before enabling logical device features.
static void AF_QueryMultiview(VulkanRenderer *renderer, bool core)
{
    AF_VulkanStereoSupport support = AF_QueryStereoSupport(
        vkGetInstanceProcAddr, renderer->instance, renderer->physicalDevice, core,
        renderer->supports.KHR_multiview, renderer->supportsPhysicalDeviceProperties2,
        renderer->supports.KHR_portability_subset);
    renderer->supportsMultiview = support.stereo;
    renderer->supportsMultiviewMSAA = support.multisample;
}

static bool AF_IsStereoAttachment(SDL_GPUTexture *texture, Uint32 layer, Uint32 mip, SDL_GPUTextureUsageFlags usage)
{
    VulkanTextureContainer *container = (VulkanTextureContainer *)texture;
    return container && layer == 0 && mip == 0 && (container->header.info.usage & usage) &&
        container->activeTexture->stereoAttachmentView;
}

static SDL_GPURenderPass *AF_VulkanBeginMultiview(SDL_GPUCommandBuffer *commands,
    const SDL_GPUColorTargetInfo *colors, Uint32 count, const SDL_GPUDepthStencilTargetInfo *depth)
{
    VulkanCommandBuffer *cmd = (VulkanCommandBuffer *)commands;
    if (!cmd || !cmd->renderer->supportsMultiview || cmd->multiview ||
        (!count && !depth) || (count && !colors) || count > MAX_COLOR_TARGET_BINDINGS) {
        SDL_SetError("Invalid Vulkan multiview pass");
        return NULL;
    }
    for (Uint32 i = 0; i < count; ++i) {
        const SDL_GPUColorTargetInfo *color = &colors[i];
        if (!AF_IsStereoAttachment(color->texture, color->layer_or_depth_plane, color->mip_level,
                                   SDL_GPU_TEXTUREUSAGE_COLOR_TARGET) ||
            ((color->store_op == SDL_GPU_STOREOP_RESOLVE || color->store_op == SDL_GPU_STOREOP_RESOLVE_AND_STORE) &&
             !AF_IsStereoAttachment(color->resolve_texture, color->resolve_layer, color->resolve_mip_level,
                                    SDL_GPU_TEXTUREUSAGE_COLOR_TARGET))) {
            SDL_SetError("Multiview color and resolve attachments require matching two-layer array views");
            return NULL;
        }
    }
    if (depth && !AF_IsStereoAttachment(depth->texture, depth->layer, depth->mip_level, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET)) {
        SDL_SetError("Multiview depth requires a two-layer array view");
        return NULL;
    }

    cmd->multiview = true;
    // Enter through SDL's public pass so binding, debug state and resource cycling follow the normal path.
    SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(commands, colors, count, depth);
    if (!pass) {
        cmd->multiview = false;
    } else if (!cmd->multiviewStarted) {
        // Native render-pass/framebuffer creation failed after the attachment transitions.
        SDL_EndGPURenderPass(pass);
        return NULL;
    }
    return pass;
}

static const AF_GpuMultiview AF_multiview = { AF_VulkanBeginMultiview };
