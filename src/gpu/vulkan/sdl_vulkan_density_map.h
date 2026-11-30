// Included by SDL's Vulkan backend and its headless device-query tests.
#ifndef SDL_VULKAN_FOVEATION_STATE_DEFINED
#define SDL_VULKAN_FOVEATION_STATE_DEFINED
typedef struct VulkanFoveationState
{
    SDL_GPUFoveationCapabilities caps;
    bool supportsDynamic;
    bool supportsDeferred;
    bool supportsNonSubsampledImages;
    bool usesExtOffsetExtension;
    Uint32 maxTileWidth;
    Uint32 maxTileHeight;
    Uint32 maxSubsampledArrayLayers;
    Uint32 maxSubsampledSamplers;
} VulkanFoveationState;
#endif

static bool VULKAN_INTERNAL_QueryDensityMap(
    VkPhysicalDevice device,
    PFN_vkGetPhysicalDeviceFeatures2 getFeatures,
    PFN_vkGetPhysicalDeviceProperties2 getProperties,
    PFN_vkGetPhysicalDeviceFormatProperties getFormat,
    PFN_vkGetPhysicalDeviceImageFormatProperties getImageProperties,
    bool hasDensityMap2,
    bool hasExtOffset,
    bool hasQcomOffset,
    bool hasRenderPass2,
    VulkanFoveationState *out)
{
    if (!getFeatures || !getProperties || !getFormat || !getImageProperties || !out) {
        return false;
    }

    const bool canQueryOffset = hasRenderPass2 && (hasExtOffset || hasQcomOffset);

    VkPhysicalDeviceFragmentDensityMapFeaturesEXT density;
    SDL_zero(density);
    density.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_DENSITY_MAP_FEATURES_EXT;

    VkPhysicalDeviceFragmentDensityMap2FeaturesEXT density2;
    SDL_zero(density2);
    density2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_DENSITY_MAP_2_FEATURES_EXT;

    VkPhysicalDeviceFragmentDensityMapOffsetFeaturesEXT offsetFeatures;
    SDL_zero(offsetFeatures);
    offsetFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_DENSITY_MAP_OFFSET_FEATURES_EXT;

    VkPhysicalDeviceFeatures2 features;
    SDL_zero(features);
    features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    void **featureNext = &features.pNext;
    *featureNext = &density;
    featureNext = &density.pNext;
    if (hasDensityMap2) {
        *featureNext = &density2;
        featureNext = &density2.pNext;
    }
    if (canQueryOffset) {
        *featureNext = &offsetFeatures;
        featureNext = &offsetFeatures.pNext;
    }
    getFeatures(device, &features);

    if (!density.fragmentDensityMap) {
        return false;
    }

    VkPhysicalDeviceFragmentDensityMapPropertiesEXT limits;
    SDL_zero(limits);
    limits.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_DENSITY_MAP_PROPERTIES_EXT;

    VkPhysicalDeviceFragmentDensityMap2PropertiesEXT density2Props;
    SDL_zero(density2Props);
    density2Props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_DENSITY_MAP_2_PROPERTIES_EXT;

    VkPhysicalDeviceFragmentDensityMapOffsetPropertiesEXT offsetProps;
    SDL_zero(offsetProps);
    offsetProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_DENSITY_MAP_OFFSET_PROPERTIES_EXT;

    VkPhysicalDeviceProperties2 properties;
    SDL_zero(properties);
    properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    void **propNext = &properties.pNext;
    *propNext = &limits;
    propNext = &limits.pNext;
    if (hasDensityMap2) {
        *propNext = &density2Props;
        propNext = &density2Props.pNext;
    }
    if (canQueryOffset && offsetFeatures.fragmentDensityMapOffset) {
        *propNext = &offsetProps;
        propNext = &offsetProps.pNext;
    }
    getProperties(device, &properties);

    const VkExtent2D tile = limits.minFragmentDensityTexelSize;
    if (!tile.width || !tile.height ||
        limits.maxFragmentDensityTexelSize.width < tile.width ||
        limits.maxFragmentDensityTexelSize.height < tile.height) {
        return false;
    }

    VkImageFormatProperties map;
    if (getImageProperties(
            device,
            VK_FORMAT_R8G8_UNORM,
            VK_IMAGE_TYPE_2D,
            VK_IMAGE_TILING_OPTIMAL,
            VK_IMAGE_USAGE_FRAGMENT_DENSITY_MAP_BIT_EXT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            0,
            &map) != VK_SUCCESS ||
        !(map.sampleCounts & VK_SAMPLE_COUNT_1_BIT) ||
        !map.maxArrayLayers) {
        return false;
    }

    // Compute writes to a fragment density map require both storage image support and GPU-side dynamic reads.
    bool computeWritable = false;
    if (density.fragmentDensityMapDynamic) {
        VkFormatProperties fmtProps;
        SDL_zero(fmtProps);
        getFormat(device, VK_FORMAT_R8G8_UNORM, &fmtProps);
        VkImageFormatProperties storageMap;
        if ((fmtProps.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) &&
            getImageProperties(
                device,
                VK_FORMAT_R8G8_UNORM,
                VK_IMAGE_TYPE_2D,
                VK_IMAGE_TILING_OPTIMAL,
                VK_IMAGE_USAGE_FRAGMENT_DENSITY_MAP_BIT_EXT |
                    VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                    VK_IMAGE_USAGE_STORAGE_BIT,
                0,
                &storageMap) == VK_SUCCESS &&
            (storageMap.sampleCounts & VK_SAMPLE_COUNT_1_BIT)) {
            computeWritable = true;
        }
    }

    const bool offsetSupported =
        canQueryOffset &&
        offsetFeatures.fragmentDensityMapOffset != VK_FALSE &&
        offsetProps.fragmentDensityOffsetGranularity.width > 0 &&
        offsetProps.fragmentDensityOffsetGranularity.height > 0;

    SDL_zerop(out);
    out->caps.method = SDL_GPU_FOVEATIONMETHOD_FRAGMENT_DENSITY_MAP;
    out->caps.map_format = SDL_GPU_TEXTUREFORMAT_R8G8_UNORM;
    out->caps.tile_width = tile.width;
    out->caps.tile_height = tile.height;
    out->caps.supports_layered_map = map.maxArrayLayers >= 2;
    out->caps.max_layers = out->caps.supports_layered_map ? (Uint8)SDL_min(map.maxArrayLayers, 32u) : 1u;
    out->supportsDynamic = density.fragmentDensityMapDynamic != VK_FALSE;
    out->supportsDeferred = hasDensityMap2 && density2.fragmentDensityMapDeferred != VK_FALSE;
    out->supportsNonSubsampledImages = density.fragmentDensityMapNonSubsampledImages != VK_FALSE;
    out->maxTileWidth = limits.maxFragmentDensityTexelSize.width;
    out->maxTileHeight = limits.maxFragmentDensityTexelSize.height;
    out->maxSubsampledArrayLayers = hasDensityMap2 ? density2Props.maxSubsampledArrayLayers : 0;
    out->maxSubsampledSamplers = (hasDensityMap2 && density2Props.maxDescriptorSetSubsampledSamplers > 0)
        ? density2Props.maxDescriptorSetSubsampledSamplers
        : 1u;
    out->caps.supports_dynamic_update = out->supportsDynamic || out->supportsDeferred;
    out->caps.supports_compute_write = computeWritable;
    out->caps.supports_offset = offsetSupported;
    if (offsetSupported) {
        out->caps.offset_granularity_x = offsetProps.fragmentDensityOffsetGranularity.width;
        out->caps.offset_granularity_y = offsetProps.fragmentDensityOffsetGranularity.height;
        out->usesExtOffsetExtension = hasExtOffset;
    }
    out->caps.supports_subsampled_attachments = true;

    // Density maps express a requested area. Vulkan permits implementations to choose a finer
    // supported area. The map itself is always single-sample, independently of the scene MSAA.
    const Uint16 areas = (1u << SDL_GPU_SHADINGRATE_1X1) |
                         (1u << SDL_GPU_SHADINGRATE_1X2) |
                         (1u << SDL_GPU_SHADINGRATE_2X1) |
                         (1u << SDL_GPU_SHADINGRATE_2X2) |
                         (1u << SDL_GPU_SHADINGRATE_2X4) |
                         (1u << SDL_GPU_SHADINGRATE_4X2) |
                         (1u << SDL_GPU_SHADINGRATE_4X4);
    for (size_t i = 0; i < SDL_arraysize(out->caps.rate_mask); ++i) {
        out->caps.rate_mask[i] = areas;
    }
    return true;
}
