# SDL3 Enhancements (`enhanced` branch)

This fork of [libsdl-org/SDL](https://github.com/libsdl-org/SDL) tracks upstream `main` on the `enhanced` branch and adds focused `SDL_GPU` and VR/XR improvements designed to be reusable by any SDL3 application.

Only major additions and behavioral changes are listed here; minor fixes and maintenance commits are tracked in the git history.

## GPU Fixes and Synchronization

- **Vulkan compute sampler barriers** (`src/gpu/vulkan/SDL_gpu_vulkan.c`): Includes `VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT` in `VULKAN_TEXTURE_USAGE_MODE_SAMPLER` source and destination barrier stage masks so compute passes sampling render/copy outputs synchronize properly without CPU waits.
- **Vulkan submitted fence lifetime** (`src/gpu/vulkan/SDL_gpu_vulkan.c`): Keeps submitted fences retained until command-buffer retirement instead of letting recycled caller fences reset early, preventing leaked in-flight command buffers, descriptor pools, and render targets.

## GPU Performance and Diagnostics

- **Transient memoryless / lazily-allocated attachments** (`include/SDL3/SDL_gpu.h`, `src/gpu/SDL_gpu.c`, `src/gpu/vulkan/SDL_gpu_vulkan.c`, `src/gpu/metal/SDL_gpu_metal.m`, `src/gpu/d3d12/SDL_gpu_d3d12.c`, `src/gpu/webgpu/SDL_gpu_webgpu.c`): Adds `SDL_GPU_TEXTUREUSAGE_TRANSIENT` and `SDL_PROP_GPU_DEVICE_CAP_TRANSIENT_TEXTURES_BOOLEAN` so in-pass color and depth-stencil targets use `VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT` with `VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT` on Vulkan TBDR GPUs and `MTLStorageModeMemoryless` on Apple GPUs, transparently falling back to regular device memory elsewhere.
- **Vulkan pipeline cache persistence** (`include/SDL3/SDL_gpu.h`, `src/gpu/SDL_sysgpu.h`, `src/gpu/SDL_gpu.c`, `src/gpu/vulkan/SDL_gpu_vulkan.c`, `src/dynapi/`): Maintains a device-wide `VkPipelineCache` for graphics and compute pipelines, seeded via `SDL_PROP_GPU_DEVICE_CREATE_PIPELINE_CACHE_DATA_POINTER` / `SDL_PROP_GPU_DEVICE_CREATE_PIPELINE_CACHE_SIZE_NUMBER` (with automatic empty-cache fallback on invalid data) and exportable through `SDL_GetGPUPipelineCacheData()` when `SDL_PROP_GPU_DEVICE_CAP_PIPELINE_CACHE_BOOLEAN` is true.
- **GPU-driven indirect draw count & multi-draw capabilities** (`include/SDL3/SDL_gpu.h`, `src/gpu/SDL_sysgpu.h`, `src/gpu/SDL_gpu.c`, `src/gpu/vulkan/SDL_gpu_vulkan.c`, `src/gpu/d3d12/SDL_gpu_d3d12.c`, `src/gpu/metal/SDL_gpu_metal.m`, `src/gpu/webgpu/SDL_gpu_webgpu.c`, `src/dynapi/`): Adds `SDL_DrawGPUPrimitivesIndirectCount()`, `SDL_DrawGPUIndexedPrimitivesIndirectCount()`, `SDL_PROP_GPU_DEVICE_CAP_MULTI_DRAW_INDIRECT_BOOLEAN`, and `SDL_PROP_GPU_DEVICE_CAP_DRAW_INDIRECT_COUNT_BOOLEAN`, backed by `vkCmdDraw*IndirectCount` (`VK_KHR_draw_indirect_count` / Vulkan 1.2) on Vulkan and `ID3D12GraphicsCommandList::ExecuteIndirect` count buffers on Direct3D 12.
- **GPU frame timing (Metal and Vulkan)** (`src/gpu/af_sdl_frame_timing.h`, `src/gpu/metal/SDL_gpu_metal.m`, `src/gpu/metal/af_frame_timing.h`, `src/gpu/vulkan/SDL_gpu_vulkan.c`, `src/gpu/vulkan/af_frame_timing.h`, `src/gpu/vulkan/SDL_gpu_vulkan_vkfuncs.h`): Publishes the fence-coupled GPU timing interface (`airfield.gpu.frame_timing.v1`) using `MTLCommandBuffer.GPUStartTime`/`GPUEndTime` on Metal and Vulkan timestamp query pools on Vulkan without stalling the CPU.

## OpenXR and Stereo Rendering

- **OpenXR Vulkan device and swapchain lifecycle** (`src/gpu/vulkan/SDL_gpu_vulkan.c`, `src/gpu/xr/SDL_gpu_openxr.c`, `src/gpu/xr/SDL_openxrdyn.c`): Single OpenXR instance creation during device init, runtime minimum Vulkan API version negotiation, non-transitioning swapchain image wrapping, and safe teardown after session loss without re-enumerating swapchain images.
- **Vulkan stereo multiview** (`src/gpu/SDL_gpu.c`, `src/gpu/vulkan/SDL_gpu_vulkan.c`, `src/gpu/af_sdl_multiview.h`, `src/gpu/vulkan/af_vulkan_multiview.h`, `src/gpu/vulkan/sdl_vulkan_multiview_query.h`): Single-pass two-view (`0b11`) rendering via Vulkan 1.1 / `VK_KHR_multiview` with 2-layer array color, depth and MSAA resolve attachment views and MoltenVK portability multisample array negotiation.
- **Vulkan foveated rendering** (`src/gpu/vulkan/SDL_gpu_vulkan.c`, `src/gpu/af_sdl_foveation.h`, `src/gpu/vulkan/sdl_vulkan_{density_map,shading_rate,foveation,foveation_pass}.h`): Fixed and dynamic foveated rendering supporting `VK_EXT_fragment_density_map` (Quest/Android) and `VK_KHR_fragment_shading_rate` (desktop PCVR) with graceful fallback when unsupported.
- **OpenXR Application SpaceWarp swapchains** (`src/gpu/vulkan/SDL_gpu_vulkan.c`): Wraps 2-layer OpenXR motion and reverse-Z depth swapchains with multiview attachment views for Meta/OpenXR Application SpaceWarp synthesis.
