// Included in SDL_gpu_vulkan.c to use SDL's selected queue family and Vulkan dispatch table.
#include "../af_sdl_frame_timing.h"

#define AF_TIMESTAMP_BITS_PROPERTY "airfield.gpu.timestamp_bits"

typedef struct AF_VulkanFrameTimer
{
    VulkanRenderer* renderer;
    VkQueryPool pool;
    Uint64 mask;
} AF_VulkanFrameTimer;

static void* AF_VulkanCreateFrameTimer(SDL_GPUDevice* device, Uint32 slots)
{
    VulkanRenderer* renderer = (VulkanRenderer*)device->driverData;
    Uint32 bits = (Uint32)SDL_GetNumberProperty(renderer->props, AF_TIMESTAMP_BITS_PROPERTY, 0);
    AF_VulkanFrameTimer* timer = (AF_VulkanFrameTimer*)SDL_calloc(1, sizeof(AF_VulkanFrameTimer));
    if (!timer) {
        return NULL;
    }
    VkQueryPoolCreateInfo info = {0};
    info.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    info.queryType = VK_QUERY_TYPE_TIMESTAMP;
    info.queryCount = slots * 2;
    VkResult status = renderer->vkCreateQueryPool(renderer->logicalDevice, &info, NULL, &timer->pool);
    if (status != VK_SUCCESS) {
        SDL_SetError("vkCreateQueryPool for frame timing failed (%d)", (int)status);
        SDL_free(timer);
        return NULL;
    }
    timer->renderer = renderer;
    timer->mask = SDL_MAX_UINT64 >> (64 - bits);
    return timer;
}

static void AF_VulkanDestroyFrameTimer(void* state)
{
    AF_VulkanFrameTimer* timer = (AF_VulkanFrameTimer*)state;
    timer->renderer->vkDestroyQueryPool(timer->renderer->logicalDevice, timer->pool, NULL);
    SDL_free(timer);
}

static void AF_VulkanBeginFrameTimer(void* state, SDL_GPUCommandBuffer* commands, Uint32 slot)
{
    AF_VulkanFrameTimer* timer = (AF_VulkanFrameTimer*)state;
    VkCommandBuffer buffer = ((VulkanCommandBuffer*)commands)->commandBuffer;
    timer->renderer->vkCmdResetQueryPool(buffer, timer->pool, slot * 2, 2);
    timer->renderer->vkCmdWriteTimestamp(buffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, timer->pool, slot * 2);
}

static void AF_VulkanEndFrameTimer(void* state, SDL_GPUCommandBuffer* commands, Uint32 slot)
{
    AF_VulkanFrameTimer* timer = (AF_VulkanFrameTimer*)state;
    VkCommandBuffer buffer = ((VulkanCommandBuffer*)commands)->commandBuffer;
    timer->renderer->vkCmdWriteTimestamp(buffer, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, timer->pool, slot * 2 + 1);
}

static double AF_VulkanReadFrameMs(void* state, SDL_GPUFence* completedFence, Uint32 slot)
{
    AF_VulkanFrameTimer* timer = (AF_VulkanFrameTimer*)state;
    VulkanRenderer* renderer = timer->renderer;
    Uint64 ticks[2];
    if (renderer->vkGetQueryPoolResults(renderer->logicalDevice, timer->pool, slot * 2, 2,
                                       sizeof(ticks), ticks, sizeof(Uint64), VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) {
        return 0.0;
    }
    Uint64 elapsed = (ticks[1] - ticks[0]) & timer->mask;
    return (double)elapsed * renderer->physicalDeviceProperties.properties.limits.timestampPeriod / 1.0e6;
}

static void AF_VulkanRegisterFrameTiming(VulkanRenderer* renderer)
{
    static AF_GpuFrameTiming api = {AF_VulkanCreateFrameTimer, AF_VulkanDestroyFrameTimer,
                                   AF_VulkanBeginFrameTimer, AF_VulkanEndFrameTimer, AF_VulkanReadFrameMs};
    Uint32 count = 0;
    renderer->vkGetPhysicalDeviceQueueFamilyProperties(renderer->physicalDevice, &count, NULL);
    if (renderer->queueFamilyIndex >= count) {
        return;
    }
    VkQueueFamilyProperties* properties = (VkQueueFamilyProperties*)SDL_calloc(count, sizeof(*properties));
    if (!properties) {
        return;
    }
    renderer->vkGetPhysicalDeviceQueueFamilyProperties(renderer->physicalDevice, &count, properties);
    Uint32 bits = properties[renderer->queueFamilyIndex].timestampValidBits;
    SDL_free(properties);
    if (bits > 0 && bits <= 64 && renderer->physicalDeviceProperties.properties.limits.timestampPeriod > 0) {
        SDL_SetNumberProperty(renderer->props, AF_TIMESTAMP_BITS_PROPERTY, bits);
        SDL_SetPointerProperty(renderer->props, AF_GPU_FRAME_TIMING_PROPERTY, &api);
    }
}
