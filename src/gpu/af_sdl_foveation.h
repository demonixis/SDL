#pragma once

#include <SDL3/SDL_gpu.h>
#include <SDL3/SDL_properties.h>

// Private ABI of the XR-enabled SDL Vulkan backend.
#define AF_GPU_FOVEATION_PROPERTY "airfield.gpu.foveation.v1"
#define AF_GPU_FOVEATION_REQUEST_PROPERTY "airfield.gpu.foveation.request"
#define AF_GPU_FOVEATION_MAP_PROPERTY "airfield.gpu.foveation.map"
#define AF_GPU_FOVEATION_PIPELINE_PROPERTY "airfield.gpu.foveation.pipeline"

typedef enum AF_FoveationMethod
{
    AF_FOVEATION_NONE,
    AF_FOVEATION_DENSITY,
    AF_FOVEATION_RATE
} AF_FoveationMethod;

typedef struct AF_GpuFoveation
{
    AF_FoveationMethod method;
    Uint32 texelWidth, texelHeight;
    bool layered;
    // Indexed by SDL_GPUSampleCount. Bit (log2(width) * 4 + log2(height)) denotes a supported fragment size.
    Uint16 rateMask[4];
    SDL_GPURenderPass* (*begin)(SDL_GPUCommandBuffer*, const SDL_GPUColorTargetInfo*, Uint32,
                                const SDL_GPUDepthStencilTargetInfo*, bool, SDL_GPUTexture*);
} AF_GpuFoveation;

static inline const AF_GpuFoveation* AF_GetFoveation(SDL_GPUDevice* device)
{
    return device ? (const AF_GpuFoveation*)SDL_GetPointerProperty(SDL_GetGPUDeviceProperties(device),
                                                                   AF_GPU_FOVEATION_PROPERTY, NULL)
                  : NULL;
}

static inline bool AF_FoveationSupportsSamples(const AF_GpuFoveation* api, SDL_GPUSampleCount samples)
{
    if (!api || (api->method != AF_FOVEATION_DENSITY && api->method != AF_FOVEATION_RATE) || !api->texelWidth ||
        !api->texelHeight || (Uint32)samples >= SDL_arraysize(api->rateMask))
        return false;
    const Uint16 supported = api->rateMask[samples];
    return (supported & 1u) && (supported & ~1u);
}

static inline SDL_GPURenderPass* AF_BeginFoveatedRenderPass(SDL_GPUDevice* device, SDL_GPUCommandBuffer* commands,
                                                            const SDL_GPUColorTargetInfo* colors, Uint32 count,
                                                            const SDL_GPUDepthStencilTargetInfo* depth, bool multiview,
                                                            SDL_GPUTexture* map)
{
    const AF_GpuFoveation* api = AF_GetFoveation(device);
    if (!api)
    {
        SDL_SetError("This GPU device does not support fixed foveated rendering");
        return NULL;
    }
    return api->begin(commands, colors, count, depth, multiview, map);
}
