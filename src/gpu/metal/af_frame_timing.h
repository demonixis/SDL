// Included in SDL_gpu_metal.m, where the retained fence owns the submitted MTLCommandBuffer.
#include "../af_sdl_frame_timing.h"

static double AF_MetalReadFrameMs(void* state, SDL_GPUFence* completedFence, Uint32 slot)
{
    if (@available(macOS 10.15, iOS 10.3, tvOS 10.3, *)) {
        id<MTLCommandBuffer> buffer = ((MetalFence*)completedFence)->commandBuffer;
        if (buffer.status == MTLCommandBufferStatusCompleted && buffer.GPUStartTime > 0) {
            return (buffer.GPUEndTime - buffer.GPUStartTime) * 1000.0;
        }
    }
    return 0.0;
}

static void AF_MetalRegisterFrameTiming(MetalRenderer* renderer)
{
    static AF_GpuFrameTiming api = {NULL, NULL, NULL, NULL, AF_MetalReadFrameMs};
    if (@available(macOS 10.15, iOS 10.3, tvOS 10.3, *)) {
        SDL_SetPointerProperty(renderer->props, AF_GPU_FRAME_TIMING_PROPERTY, &api);
    }
}
