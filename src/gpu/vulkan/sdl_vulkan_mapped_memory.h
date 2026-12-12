// Shared by the Vulkan backend and its headless mapped memory tests.
static Uint8 *VULKAN_INTERNAL_GetMappedPointer(const VulkanMemoryUsedRegion *usedRegion)
{
    // The allocation region can include padding before the bound resource.
    return usedRegion->allocation->mapPointer + usedRegion->resourceOffset;
}

static VkMappedMemoryRange VULKAN_INTERNAL_GetMappedRange(
    const VulkanMemoryUsedRegion *usedRegion,
    VkDeviceSize offset,
    VkDeviceSize size,
    VkDeviceSize atomSize)
{
    const VulkanMemoryAllocation *allocation = usedRegion->allocation;
    if (atomSize == 0) {
        atomSize = 1;
    }

    VkDeviceSize absStart = usedRegion->resourceOffset + offset;
    VkDeviceSize absEnd = absStart + size;
    VkDeviceSize alignedStart = (absStart / atomSize) * atomSize;
    VkDeviceSize alignedEnd = ((absEnd + atomSize - 1) / atomSize) * atomSize;
    if (alignedEnd > allocation->size) {
        alignedEnd = allocation->size;
    }

    VkMappedMemoryRange range;
    range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
    range.pNext = NULL;
    range.memory = allocation->memory;
    range.offset = alignedStart;
    range.size = alignedEnd - alignedStart;
    return range;
}
