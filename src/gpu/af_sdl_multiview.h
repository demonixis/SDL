#pragma once

#include <SDL3/SDL_gpu.h>
#include <SDL3/SDL_properties.h>

// Private extension of the static SDL Vulkan backend. Both array layers share a single mip.
#define AF_GPU_MULTIVIEW_REQUEST_PROPERTY "airfield.gpu.multiview.request"
#define AF_GPU_MULTIVIEW_PIPELINE_PROPERTY "airfield.gpu.multiview.pipeline"
#define AF_GPU_MULTIVIEW_PROPERTY "airfield.gpu.multiview.v1"
#define AF_GPU_MULTIVIEW_MSAA_PROPERTY "airfield.gpu.multiview.msaa"

typedef struct AF_GpuMultiview
{
    SDL_GPURenderPass* (*begin)(SDL_GPUCommandBuffer*, const SDL_GPUColorTargetInfo*, Uint32,
                                const SDL_GPUDepthStencilTargetInfo*);
} AF_GpuMultiview;

static inline const AF_GpuMultiview* AF_GetMultiview(SDL_GPUDevice* device)
{
    return device ? (const AF_GpuMultiview*)SDL_GetPointerProperty(SDL_GetGPUDeviceProperties(device),
                                                                   AF_GPU_MULTIVIEW_PROPERTY, NULL)
                  : NULL;
}

static inline bool AF_SupportsMultiview(SDL_GPUDevice* device)
{
    return AF_GetMultiview(device) != NULL;
}

static inline bool AF_SupportsMultiviewMSAA(SDL_GPUDevice* device)
{
    return device && SDL_GetBooleanProperty(SDL_GetGPUDeviceProperties(device), AF_GPU_MULTIVIEW_MSAA_PROPERTY, false);
}

static inline SDL_GPURenderPass* AF_BeginMultiviewRenderPass(SDL_GPUDevice* device, SDL_GPUCommandBuffer* commands,
                                                             const SDL_GPUColorTargetInfo* colors, Uint32 count,
                                                             const SDL_GPUDepthStencilTargetInfo* depth)
{
    const AF_GpuMultiview* api = AF_GetMultiview(device);
    if (!api)
    {
        SDL_SetError("This GPU device does not support Vulkan multiview");
        return NULL;
    }
    return api->begin(commands, colors, count, depth);
}
