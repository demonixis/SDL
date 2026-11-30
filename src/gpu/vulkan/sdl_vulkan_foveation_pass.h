// SDL builds one graphics subpass with color, resolve and depth attachments. Keep its ordinary
// render pass unchanged and append the read-only map to foveated scene and pipeline passes.
static VkAttachmentReference2 VULKAN_INTERNAL_Reference2(const VkAttachmentReference *ref)
{
    VkAttachmentReference2 out;
    SDL_zero(out);
    out.sType = VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2;
    out.attachment = ref->attachment;
    out.layout = ref->layout;
    return out;
}

static VkResult VULKAN_INTERNAL_CreateFoveatedScenePass(
    VulkanRenderer *renderer,
    const VkRenderPassCreateInfo *source,
    bool foveated,
    Uint32 viewMask,
    VkRenderPass *out)
{
    if (!foveated) {
        return renderer->vkCreateRenderPass(renderer->logicalDevice, source, NULL, out);
    }
    const bool density = (renderer->foveationState.caps.method == SDL_GPU_FOVEATIONMETHOD_FRAGMENT_DENSITY_MAP);
    const VkImageLayout layout = density
        ? VK_IMAGE_LAYOUT_FRAGMENT_DENSITY_MAP_OPTIMAL_EXT
        : VK_IMAGE_LAYOUT_FRAGMENT_SHADING_RATE_ATTACHMENT_OPTIMAL_KHR;
    VkAttachmentDescription attachments[2 * MAX_COLOR_TARGET_BINDINGS + 2];
    SDL_zero(attachments);
    const Uint32 mapIndex = source->attachmentCount;
    SDL_memcpy(attachments, source->pAttachments, mapIndex * sizeof(*attachments));
    VkAttachmentDescription *map = &attachments[mapIndex];
    map->format = density ? VK_FORMAT_R8G8_UNORM : VK_FORMAT_R8_UINT;
    map->samples = VK_SAMPLE_COUNT_1_BIT;
    map->loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    map->storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    map->stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    map->stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    map->initialLayout = map->finalLayout = layout;
    if (density) {
        VkRenderPassFragmentDensityMapCreateInfoEXT fdm;
        SDL_zero(fdm);
        fdm.sType = VK_STRUCTURE_TYPE_RENDER_PASS_FRAGMENT_DENSITY_MAP_CREATE_INFO_EXT;
        fdm.pNext = source->pNext;
        fdm.fragmentDensityMapAttachment.attachment = mapIndex;
        fdm.fragmentDensityMapAttachment.layout = layout;
        VkRenderPassCreateInfo info = *source;
        info.pNext = &fdm;
        info.attachmentCount = mapIndex + 1;
        info.pAttachments = attachments;
        return renderer->vkCreateRenderPass(renderer->logicalDevice, &info, NULL, out);
    }

    // VK_KHR_fragment_shading_rate attaches the map to the subpass using renderpass2.
    VkAttachmentDescription2 descriptions[SDL_arraysize(attachments)];
    SDL_zero(descriptions);
    for (Uint32 i = 0; i <= mapIndex; ++i) {
        VkAttachmentDescription2 *dst = &descriptions[i];
        const VkAttachmentDescription *src = &attachments[i];
        dst->sType = VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2;
        dst->flags = src->flags;
        dst->format = src->format;
        dst->samples = src->samples;
        dst->loadOp = src->loadOp;
        dst->storeOp = src->storeOp;
        dst->stencilLoadOp = src->stencilLoadOp;
        dst->stencilStoreOp = src->stencilStoreOp;
        dst->initialLayout = src->initialLayout;
        dst->finalLayout = src->finalLayout;
    }
    VkAttachmentReference2 colors[MAX_COLOR_TARGET_BINDINGS];
    VkAttachmentReference2 resolves[MAX_COLOR_TARGET_BINDINGS];
    VkAttachmentReference2 depth;
    const VkSubpassDescription *original = source->pSubpasses;
    for (Uint32 i = 0; i < original->colorAttachmentCount; ++i) {
        colors[i] = VULKAN_INTERNAL_Reference2(&original->pColorAttachments[i]);
        if (original->pResolveAttachments) {
            resolves[i] = VULKAN_INTERNAL_Reference2(&original->pResolveAttachments[i]);
        }
    }
    if (original->pDepthStencilAttachment) {
        depth = VULKAN_INTERNAL_Reference2(original->pDepthStencilAttachment);
    }
    const VkAttachmentReference rateRef = { mapIndex, layout };
    VkAttachmentReference2 rate = VULKAN_INTERNAL_Reference2(&rateRef);
    VkFragmentShadingRateAttachmentInfoKHR vrs;
    SDL_zero(vrs);
    vrs.sType = VK_STRUCTURE_TYPE_FRAGMENT_SHADING_RATE_ATTACHMENT_INFO_KHR;
    vrs.pFragmentShadingRateAttachment = &rate;
    vrs.shadingRateAttachmentTexelSize.width = renderer->foveationState.caps.tile_width;
    vrs.shadingRateAttachmentTexelSize.height = renderer->foveationState.caps.tile_height;

    VkSubpassDescription2 subpass;
    SDL_zero(subpass);
    subpass.sType = VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_2;
    subpass.pNext = &vrs;
    subpass.pipelineBindPoint = original->pipelineBindPoint;
    subpass.viewMask = viewMask;
    subpass.colorAttachmentCount = original->colorAttachmentCount;
    subpass.pColorAttachments = colors;
    subpass.pResolveAttachments = original->pResolveAttachments ? resolves : NULL;
    subpass.pDepthStencilAttachment = original->pDepthStencilAttachment ? &depth : NULL;

    const bool hasCorrelatedViews = SDL_GPU_ViewMaskViewCount(viewMask) > 1;
    VkRenderPassCreateInfo2 info;
    SDL_zero(info);
    info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2;
    info.attachmentCount = mapIndex + 1;
    info.pAttachments = descriptions;
    info.subpassCount = 1;
    info.pSubpasses = &subpass;
    info.correlatedViewMaskCount = hasCorrelatedViews ? 1 : 0;
    info.pCorrelatedViewMasks = hasCorrelatedViews ? &viewMask : NULL;
    return renderer->createFoveatedRenderPass2(renderer->logicalDevice, &info, NULL, out);
}
