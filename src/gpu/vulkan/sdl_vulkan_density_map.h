// Included by SDL's Vulkan backend and its headless device-query tests.
static bool AF_QueryDensityMap(VkPhysicalDevice device, PFN_vkGetPhysicalDeviceFeatures2 getFeatures,
                               PFN_vkGetPhysicalDeviceProperties2 getProperties,
                               PFN_vkGetPhysicalDeviceImageFormatProperties getImageProperties, AF_GpuFoveation *caps)
{
    if (!getFeatures || !getProperties || !getImageProperties) {
        return false;
    }

    VkPhysicalDeviceFragmentDensityMapFeaturesEXT density;
    SDL_zero(density);
    density.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_DENSITY_MAP_FEATURES_EXT;
    VkPhysicalDeviceFeatures2 features;
    SDL_zero(features);
    features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    features.pNext = &density;
    getFeatures(device, &features);
    // The HDR scene and depth are regular attachments, sampled by independent post and UI passes.
    if (!density.fragmentDensityMap || !density.fragmentDensityMapNonSubsampledImages) {
        return false;
    }

    VkPhysicalDeviceFragmentDensityMapPropertiesEXT limits;
    SDL_zero(limits);
    limits.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_DENSITY_MAP_PROPERTIES_EXT;
    VkPhysicalDeviceProperties2 properties;
    SDL_zero(properties);
    properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    properties.pNext = &limits;
    getProperties(device, &properties);
    const VkExtent2D tile = limits.minFragmentDensityTexelSize;
    if (!tile.width || !tile.height || limits.maxFragmentDensityTexelSize.width < tile.width ||
        limits.maxFragmentDensityTexelSize.height < tile.height) {
        return false;
    }

    VkImageFormatProperties map;
    if (getImageProperties(device, VK_FORMAT_R8G8_UNORM, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                           VK_IMAGE_USAGE_FRAGMENT_DENSITY_MAP_BIT_EXT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                           0, &map) != VK_SUCCESS || !(map.sampleCounts & VK_SAMPLE_COUNT_1_BIT) || !map.maxArrayLayers) {
        return false;
    }
    caps->method = AF_FOVEATION_DENSITY;
    caps->texelWidth = tile.width;
    caps->texelHeight = tile.height;
    caps->layered = map.maxArrayLayers >= 2;
    // Density maps express a requested area. Vulkan permits implementations to choose a finer
    // supported area. The map itself is always single-sample, independently of the scene MSAA.
    const Uint16 areas = (1u << 0) | (1u << 1) | (1u << 4) | (1u << 5) |
                         (1u << 6) | (1u << 9) | (1u << 10);
    for (size_t i = 0; i < SDL_arraysize(caps->rateMask); ++i) {
        caps->rateMask[i] = areas;
    }
    return true;
}
