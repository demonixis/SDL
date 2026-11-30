// Included after SDL_stdinc.h and the Vulkan declarations with VK_ENABLE_BETA_EXTENSIONS.
typedef struct AF_VulkanStereoSupport
{
    Uint32 maxViews;
    bool multisample;
} AF_VulkanStereoSupport;

static AF_VulkanStereoSupport AF_QueryStereoSupport(
    PFN_vkGetInstanceProcAddr getInstanceProcAddr, VkInstance instance, VkPhysicalDevice physicalDevice,
    bool core, bool khrMultiview, bool khrProperties2, bool portabilitySubset)
{
    AF_VulkanStereoSupport support = { 0, false };
    if (!core && !(khrMultiview && khrProperties2)) {
        return support;
    }
    PFN_vkGetPhysicalDeviceFeatures2 getFeatures = (PFN_vkGetPhysicalDeviceFeatures2)
        getInstanceProcAddr(instance, core ? "vkGetPhysicalDeviceFeatures2" : "vkGetPhysicalDeviceFeatures2KHR");
    PFN_vkGetPhysicalDeviceProperties2 getProperties = (PFN_vkGetPhysicalDeviceProperties2)
        getInstanceProcAddr(instance, core ? "vkGetPhysicalDeviceProperties2" : "vkGetPhysicalDeviceProperties2KHR");
    if (!getFeatures || !getProperties) {
        return support;
    }

    VkPhysicalDeviceMultiviewFeatures multiview;
    SDL_zero(multiview);
    multiview.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES;
    VkPhysicalDevicePortabilitySubsetFeaturesKHR portability;
    SDL_zero(portability);
    if (portabilitySubset) {
        portability.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PORTABILITY_SUBSET_FEATURES_KHR;
        multiview.pNext = &portability;
    }
    VkPhysicalDeviceFeatures2 features;
    SDL_zero(features);
    features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    features.pNext = &multiview;
    getFeatures(physicalDevice, &features);
    if (!multiview.multiview) {
        return support;
    }
    VkPhysicalDeviceMultiviewProperties limits;
    SDL_zero(limits);
    limits.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_PROPERTIES;
    VkPhysicalDeviceProperties2 properties;
    SDL_zero(properties);
    properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    properties.pNext = &limits;
    getProperties(physicalDevice, &properties);
    if (limits.maxMultiviewViewCount >= 2) {
        support.maxViews = SDL_min(limits.maxMultiviewViewCount, 32u);
        support.multisample = (!portabilitySubset || portability.multisampleArrayImage);
    }
    return support;
}
