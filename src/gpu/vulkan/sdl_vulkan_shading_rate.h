// Dispatch is supplied by SDL after OpenXR has selected the adapter.
static bool AF_QueryRateAttachment(VkPhysicalDevice device, PFN_vkGetPhysicalDeviceFeatures2 getFeatures,
                                   PFN_vkGetPhysicalDeviceProperties2 getProperties,
                                   PFN_vkGetPhysicalDeviceFormatProperties getFormat,
                                   PFN_vkGetPhysicalDeviceImageFormatProperties getImageProperties,
                                   PFN_vkGetPhysicalDeviceFragmentShadingRatesKHR getRates,
                                   AF_GpuFoveation *out)
{
    VkPhysicalDeviceFragmentShadingRateFeaturesKHR support;
    SDL_zero(support);
    support.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADING_RATE_FEATURES_KHR;
    VkPhysicalDeviceFeatures2 features;
    SDL_zero(features);
    features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    features.pNext = &support;
    getFeatures(device, &features);
    if (!support.attachmentFragmentShadingRate) {
        return false;
    }
    VkFormatProperties format;
    getFormat(device, VK_FORMAT_R8_UINT, &format);
    VkImageFormatProperties image;
    if (!(format.optimalTilingFeatures & VK_FORMAT_FEATURE_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR) ||
        getImageProperties(device, VK_FORMAT_R8_UINT, VK_IMAGE_TYPE_2D,
            VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR,
            0, &image) != VK_SUCCESS || !(image.sampleCounts & VK_SAMPLE_COUNT_1_BIT)) {
        return false;
    }
    Uint32 count = 0;
    if (!getRates || getRates(device, &count, NULL) != VK_SUCCESS || !count) {
        return false;
    }
    VkPhysicalDeviceFragmentShadingRateKHR *rates = (VkPhysicalDeviceFragmentShadingRateKHR *)SDL_calloc(count, sizeof(*rates));
    if (!rates) {
        return false;
    }
    for (Uint32 i = 0; i < count; ++i) {
        rates[i].sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADING_RATE_KHR;
    }
    Uint16 masks[4] = { 0 };
    if (getRates(device, &count, rates) == VK_SUCCESS) {
        for (Uint32 i = 0; i < count; ++i) {
            const Uint32 w = rates[i].fragmentSize.width, h = rates[i].fragmentSize.height;
            if ((w != 1 && w != 2 && w != 4) || (h != 1 && h != 2 && h != 4)) {
                continue;
            }
            const Uint32 code = (w == 4 ? 8 : w == 2 ? 4 : 0) | (h == 4 ? 2 : h == 2 ? 1 : 0);
            for (Uint32 s = 0; s < SDL_arraysize(masks); ++s) {
                if (rates[i].sampleCounts & (1u << s)) {
                    masks[s] |= (Uint16)(1u << code);
                }
            }
        }
    }
    SDL_free(rates);
    if (!(masks[0] & 1) || masks[0] == 1) {
        return false;
    }

    VkPhysicalDeviceFragmentShadingRatePropertiesKHR limits;
    SDL_zero(limits);
    limits.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADING_RATE_PROPERTIES_KHR;
    VkPhysicalDeviceProperties2 properties;
    SDL_zero(properties);
    properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    properties.pNext = &limits;
    getProperties(device, &properties);
    // Select the smallest legal tile. The limits on the two axes and their aspect ratio apply together.
    VkExtent2D texel = limits.minFragmentShadingRateAttachmentTexelSize;
    const Uint32 aspect = limits.maxFragmentShadingRateAttachmentTexelSizeAspectRatio;
    if (!texel.width || !texel.height || !aspect) {
        return false;
    }
    texel.width = SDL_max(texel.width, (texel.height - 1) / aspect + 1);
    texel.height = SDL_max(texel.height, (texel.width - 1) / aspect + 1);
    if (texel.width > limits.maxFragmentShadingRateAttachmentTexelSize.width ||
        texel.height > limits.maxFragmentShadingRateAttachmentTexelSize.height) {
        return false;
    }
    out->method = AF_FOVEATION_RATE;
    out->texelWidth = texel.width;
    out->texelHeight = texel.height;
    out->layered = limits.layeredShadingRateAttachments && image.maxArrayLayers >= 2;
    SDL_memcpy(out->rateMask, masks, sizeof(masks));
    return true;
}
