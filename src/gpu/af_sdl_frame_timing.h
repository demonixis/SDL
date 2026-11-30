#pragma once

// Private C ABI shared with the two SDL_GPU backends in the static build.
// SDL_GPU v3 exposes device properties and fences but no public command-buffer timestamps.
#define AF_GPU_FRAME_TIMING_PROPERTY "airfield.gpu.frame_timing.v1"

typedef struct AF_GpuFrameTiming
{
    void* (*create)(SDL_GPUDevice* device, Uint32 slots);
    void (*destroy)(void* state);
    void (*begin)(void* state, SDL_GPUCommandBuffer* commands, Uint32 slot);
    void (*end)(void* state, SDL_GPUCommandBuffer* commands, Uint32 slot);
    double (*readMs)(void* state, SDL_GPUFence* completedFence, Uint32 slot);
} AF_GpuFrameTiming;
