/*
  Simple DirectMedia Layer
  Copyright (C) 1997-2026 Sam Lantinga <slouken@libsdl.org>

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely, subject to the following restrictions:

  1. The origin of this software must not be misrepresented; you must not
     claim that you wrote the original software. If you use this software
     in a product, an acknowledgment in the product documentation would be
     appreciated but is not required.
  2. Altered source versions must be plainly marked as such, and must not be
     misrepresented as being the original software.
  3. This notice may not be removed or altered from any source distribution.
*/

/* Access internal driver types, but call the public SDL entry points. */
#include "../src/dynapi/SDL_dynapi.h"
#undef SDL_DYNAMIC_API
#define SDL_DYNAMIC_API 0
#define SDL_main_h_
#include "../src/SDL_internal.h"
#ifdef SDL_GPU_VULKAN
#include <vulkan/vulkan_core.h>
#endif
#include "../src/gpu/SDL_sysgpu.h"
#undef SDL_main_h_
#undef SDL_MAIN_NOIMPL
#include <SDL3/SDL_main.h>

#define CHECK(condition)                                                        \
    do {                                                                        \
        if (!(condition)) {                                                     \
            SDL_Log("Check failed at line %d: %s", __LINE__, #condition);       \
            return false;                                                       \
        }                                                                       \
    } while (0)

#ifdef SDL_GPU_VULKAN
/* Model only the fields used for mapping and flushing a padded allocation. */
typedef struct VulkanMemoryAllocation
{
    Uint8 *mapPointer;
    VkDeviceMemory memory;
    VkDeviceSize size;
} VulkanMemoryAllocation;

typedef struct VulkanMemoryUsedRegion
{
    VulkanMemoryAllocation *allocation;
    VkDeviceSize offset;
    VkDeviceSize resourceOffset;
} VulkanMemoryUsedRegion;

#include "../src/gpu/vulkan/sdl_vulkan_mapped_memory.h"
#include "../src/gpu/vulkan/sdl_vulkan_swapchain_transform.h"

static bool TestSwapchainPreTransform(void)
{
    VkSurfaceCapabilitiesKHR caps;
    VulkanSwapchainTransformSelection sel;

    SDL_zero(caps);
    caps.minImageExtent.width = 1;
    caps.minImageExtent.height = 1;
    caps.maxImageExtent.width = 16384;
    caps.maxImageExtent.height = 16384;
    caps.currentExtent.width = 2400;
    caps.currentExtent.height = 1080;
    caps.supportedTransforms =
        VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR |
        VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR |
        VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR |
        VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR;
    caps.currentTransform = VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR;

    /* Android default (opt-in disabled): preserves IDENTITY and unswapped extent, ignores SUBOPTIMAL. */
    sel = VULKAN_INTERNAL_SelectSwapchainTransformAndExtent(&caps, 2400, 1080, false, false, true);
    CHECK(sel.preTransform == VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR);
    CHECK(sel.sdlTransform == SDL_GPU_SWAPCHAINTRANSFORM_IDENTITY);
    CHECK(sel.imageExtent.width == 2400 && sel.imageExtent.height == 1080);
    CHECK(!sel.matchedCurrentTransform);
    CHECK(!VULKAN_INTERNAL_ShouldRecreateOnSuboptimal(true, false, sel.matchedCurrentTransform));

    /* Android opted-in LandscapeLeft (ROTATE_90): swaps imageExtent to native portrait panel 1080x2400. */
    sel = VULKAN_INTERNAL_SelectSwapchainTransformAndExtent(&caps, 2400, 1080, true, false, true);
    CHECK(sel.preTransform == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR);
    CHECK(sel.sdlTransform == SDL_GPU_SWAPCHAINTRANSFORM_ROTATE_90);
    CHECK(sel.imageExtent.width == 1080 && sel.imageExtent.height == 2400);
    CHECK(sel.matchedCurrentTransform);
    CHECK(VULKAN_INTERNAL_ShouldRecreateOnSuboptimal(true, true, sel.matchedCurrentTransform));

    /* Orientation flip to LandscapeRight (ROTATE_270): swaps imageExtent and keeps suboptimal recreation active. */
    caps.currentTransform = VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR;
    sel = VULKAN_INTERNAL_SelectSwapchainTransformAndExtent(&caps, 2400, 1080, true, false, true);
    CHECK(sel.preTransform == VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR);
    CHECK(sel.sdlTransform == SDL_GPU_SWAPCHAINTRANSFORM_ROTATE_270);
    CHECK(sel.imageExtent.width == 1080 && sel.imageExtent.height == 2400);
    CHECK(sel.matchedCurrentTransform);
    CHECK(VULKAN_INTERNAL_ShouldRecreateOnSuboptimal(true, true, sel.matchedCurrentTransform));

    /* ROTATE_180 preserves unswapped dimensions. */
    caps.currentTransform = VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR;
    caps.currentExtent.width = 1080;
    caps.currentExtent.height = 2400;
    sel = VULKAN_INTERNAL_SelectSwapchainTransformAndExtent(&caps, 1080, 2400, true, false, true);
    CHECK(sel.preTransform == VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR);
    CHECK(sel.sdlTransform == SDL_GPU_SWAPCHAINTRANSFORM_ROTATE_180);
    CHECK(sel.imageExtent.width == 1080 && sel.imageExtent.height == 2400);
    CHECK(sel.matchedCurrentTransform);

    /* Fresh currentExtent overrides stale cached portrait dimensions during rotation race. */
    caps.currentTransform = VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR;
    caps.currentExtent.width = 2400;
    caps.currentExtent.height = 1080;
    sel = VULKAN_INTERNAL_SelectSwapchainTransformAndExtent(&caps, 1080, 2400, true, false, true);
    CHECK(sel.imageExtent.width == 1080 && sel.imageExtent.height == 2400);

    /* Special undefined currentExtent falls back to cached window size and clamps to [min, max]. */
    caps.currentExtent.width = 0xFFFFFFFFu;
    caps.currentExtent.height = 0xFFFFFFFFu;
    caps.maxImageExtent.width = 1000;
    caps.maxImageExtent.height = 2000;
    sel = VULKAN_INTERNAL_SelectSwapchainTransformAndExtent(&caps, 2400, 1080, true, false, true);
    CHECK(sel.imageExtent.width == 1000 && sel.imageExtent.height == 2000);

    /* Unsupported mirror transform falls back to IDENTITY without triggering Android SUBOPTIMAL loops. */
    caps.maxImageExtent.width = 16384;
    caps.maxImageExtent.height = 16384;
    caps.currentExtent.width = 2400;
    caps.currentExtent.height = 1080;
    caps.currentTransform = VK_SURFACE_TRANSFORM_HORIZONTAL_MIRROR_BIT_KHR;
    sel = VULKAN_INTERNAL_SelectSwapchainTransformAndExtent(&caps, 2400, 1080, true, false, true);
    CHECK(sel.preTransform == VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR);
    CHECK(sel.sdlTransform == SDL_GPU_SWAPCHAINTRANSFORM_IDENTITY);
    CHECK(sel.imageExtent.width == 2400 && sel.imageExtent.height == 1080);
    CHECK(!sel.matchedCurrentTransform);
    CHECK(!VULKAN_INTERNAL_ShouldRecreateOnSuboptimal(true, true, sel.matchedCurrentTransform));

    /* Non-Android always recreates on SUBOPTIMAL. */
    CHECK(VULKAN_INTERNAL_ShouldRecreateOnSuboptimal(false, false, false));
    return true;
}

static bool TestMappedMemory(void)
{
    Uint8 data[420];
    VulkanMemoryAllocation allocation = { data, VK_NULL_HANDLE, sizeof(data) };
    VulkanMemoryUsedRegion region = { &allocation, 119, 160 };
    VkMappedMemoryRange range;

    /* Padding precedes the instance buffer. Flush every touched atom. */
    CHECK(VULKAN_INTERNAL_GetMappedPointer(&region) == data + 160);
    range = VULKAN_INTERNAL_GetMappedRange(&region, 0, sizeof(VkAccelerationStructureInstanceKHR), 64);
    CHECK(range.offset == 128 && range.size == 128);

    /* A partial update ending at the allocation boundary may have a short final atom. */
    range = VULKAN_INTERNAL_GetMappedRange(&region, 224, 36, 64);
    CHECK(range.offset == 384 && range.size == 36);
    return true;
}
#endif

#include "../src/gpu/d3d12/sdl_d3d12_resource_table.h"

static bool TestResourceTableLifetimes(void)
{
    SDL_AtomicInt table = { 0 }, texture = { 0 }, oldBuffer = { 0 }, newBuffer = { 0 };
    D3D12ResourceTableUses first = { 0 }, second = { 0 };
    D3D12ResourceTableViews *views = D3D12_INTERNAL_CreateTableViews(3);
    D3D12ResourceTableViews *original = views;
    CHECK(views != NULL);
    D3D12_INTERNAL_SetTableView(views, 0, &texture);
    D3D12_INTERNAL_SetTableView(views, 1, &oldBuffer);
    D3D12_INTERNAL_SetTableView(views, 2, &oldBuffer);
    D3D12_INTERNAL_SetTableView(views, 2, &oldBuffer);
    CHECK(SDL_GetAtomicInt(&oldBuffer) == 2);

    // A bind retains the staging table. Each upload pins the descriptor generation once.
    CHECK(D3D12_INTERNAL_TrackTableViews(&first, &table, NULL));
    CHECK(SDL_GetAtomicInt(&table) == 1);
    CHECK(D3D12_INTERNAL_PrepareTableUpdate(&views));
    CHECK(views == original);
    CHECK(D3D12_INTERNAL_TrackTableViews(&first, &table, views));
    CHECK(D3D12_INTERNAL_TrackTableViews(&first, &table, views));
    CHECK(first.count == 2);
    CHECK(D3D12_INTERNAL_TrackTableViews(&second, &table, views));

    // Replace and clear slots before either recording has completed.
    CHECK(D3D12_INTERNAL_PrepareTableUpdate(&views));
    CHECK(views != original);
    D3D12_INTERNAL_SetTableView(views, 1, &newBuffer);
    D3D12_INTERNAL_SetTableView(views, 2, NULL);
    CHECK(SDL_GetAtomicInt(&oldBuffer) == 2);
    CHECK(SDL_GetAtomicInt(&newBuffer) == 1);
    CHECK(SDL_GetAtomicInt(&texture) == 2);
    CHECK(D3D12_INTERNAL_TrackTableViews(&first, &table, views));

    // Cancelling one recording must preserve the older generation for the other.
    D3D12_INTERNAL_ReleaseTableUses(&first);
    CHECK(SDL_GetAtomicInt(&oldBuffer) == 2);
    CHECK(SDL_GetAtomicInt(&table) == 1);
    D3D12_INTERNAL_ReleaseTableUses(&second);
    CHECK(SDL_GetAtomicInt(&oldBuffer) == 0);
    CHECK(SDL_GetAtomicInt(&table) == 0);
    CHECK(SDL_GetAtomicInt(&texture) == 1);
    CHECK(SDL_GetAtomicInt(&newBuffer) == 1);
    D3D12_INTERNAL_ReleaseTableViews(views);
    CHECK(SDL_GetAtomicInt(&newBuffer) == 0);
    CHECK(SDL_GetAtomicInt(&texture) == 0);
    SDL_free(first.entries);
    SDL_free(second.entries);
    return true;
}

static bool TestTextureBackings(void)
{
    TextureCommonHeader header;
    SDL_GPUTexture *texture = (SDL_GPUTexture *)&header;

    CHECK(SDL_GetGPUTextureBackingCount(NULL) == 0);
    CHECK(SDL_GetGPUTextureTransientBackingCount(NULL) == 0);
    SDL_zero(header);
    header.info.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_TRANSIENT;
    SDL_GPU_InitTextureBacking(&header, true);
    CHECK(SDL_GetGPUTextureBackingCount(texture) == 1);
    CHECK(SDL_GetGPUTextureTransientBackingCount(texture) == 1);

    /* A cycle may require an ordinary backing even on a transient-capable device. */
    SDL_GPU_AddTextureBacking(&header, false);
    SDL_GPU_AddTextureBacking(&header, true);
    CHECK(SDL_GetGPUTextureBackingCount(texture) == 3);
    CHECK(SDL_GetGPUTextureTransientBackingCount(texture) == 2);

    SDL_GPU_InitTextureBacking(&header, false);
    CHECK(SDL_GetGPUTextureBackingCount(texture) == 1);
    CHECK(SDL_GetGPUTextureTransientBackingCount(texture) == 0);
    return true;
}

static SDL_GPUSwapchainTransform ReturnRotate90(
    SDL_GPURenderer *driverData,
    SDL_Window *window)
{
    (void)driverData;
    (void)window;
    return SDL_GPU_SWAPCHAINTRANSFORM_ROTATE_90;
}

static bool TestSwapchainTransformAPI(void)
{
    SDL_GPUDevice device;
    int dummyWindow = 0;
    SDL_Window *window = (SDL_Window *)&dummyWindow;

    SDL_zero(device);
    CHECK(SDL_GetGPUSwapchainTransform(NULL, window) == SDL_GPU_SWAPCHAINTRANSFORM_IDENTITY);
    CHECK(SDL_GetGPUSwapchainTransform(&device, NULL) == SDL_GPU_SWAPCHAINTRANSFORM_IDENTITY);
    CHECK(SDL_GetGPUSwapchainTransform(&device, window) == SDL_GPU_SWAPCHAINTRANSFORM_IDENTITY);

    device.GetSwapchainTransform = ReturnRotate90;
    CHECK(SDL_GetGPUSwapchainTransform(&device, window) == SDL_GPU_SWAPCHAINTRANSFORM_ROTATE_90);
    return true;
}

static void SetPass(SDL_GPUCommandBuffer *commandBuffer)
{
    (void)commandBuffer;
}

/* Attachment and ray tracing usage flags must not overlap graphics writes or queries. */
SDL_COMPILE_TIME_ASSERT(texture_usage_flags,
    ((SDL_GPU_TEXTUREUSAGE_TRANSIENT | SDL_GPU_TEXTUREUSAGE_FOVEATION_MAP | SDL_GPU_TEXTUREUSAGE_SUBSAMPLED) &
     (SDL_GPU_TEXTUREUSAGE_GRAPHICS_STORAGE_WRITE | SDL_GPU_TEXTUREUSAGE_GRAPHICS_STORAGE_SIMULTANEOUS_READ_WRITE)) == 0);
SDL_COMPILE_TIME_ASSERT(buffer_usage_flags,
    ((SDL_GPU_BUFFERUSAGE_ACCELERATION_STRUCTURE_BUILD_INPUT | SDL_GPU_BUFFERUSAGE_ACCELERATION_STRUCTURE_SCRATCH) &
     (SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_WRITE | SDL_GPU_BUFFERUSAGE_QUERY)) == 0);

typedef struct TestCommandBuffer
{
    CommandBufferCommonHeader header;
    SDL_GPUDepthStencilTargetInfo2 depth;
    Uint32 viewMask;
    SDL_GPUBuffer *fragmentBuffer;
    SDL_GPUBuffer *occlusionBuffer;
    Uint32 queryBegins;
    Uint32 queryEnds;
    Uint32 queryOffset;
    Uint32 renderEnds;
    Uint32 storageLayer;
    const SDL_GPUTimestampInfo *timestamps;
    bool failRenderPass;
} TestCommandBuffer;

static bool RecordRenderPass(SDL_GPUCommandBuffer *commandBuffer, const SDL_GPURenderPassInfo *info,
                             const SDL_GPURenderPassCreateInfo *createinfo)
{
    TestCommandBuffer *command = (TestCommandBuffer *)commandBuffer;
    CHECK(info && info->depth_stencil_target_info);
    command->depth = *info->depth_stencil_target_info;
    command->viewMask = createinfo ? createinfo->view_mask : 0;
    command->fragmentBuffer = info->num_readwrite_fragment_storage_buffer_bindings
                                  ? info->readwrite_fragment_storage_buffer_bindings[0].buffer : NULL;
    command->occlusionBuffer = info->occlusion_buffer;
    command->timestamps = info->timestamp_info;
    if (command->failRenderPass) {
        return SDL_SetError("Simulated render pass failure");
    }
    return true;
}

static void RecordComputePass(SDL_GPUCommandBuffer *commandBuffer, const SDL_GPUComputePassInfo *info)
{
    TestCommandBuffer *command = (TestCommandBuffer *)commandBuffer;
    command->storageLayer = info->num_readwrite_storage_texture_bindings
                                ? info->readwrite_storage_texture_bindings[0].layer : 0;
    command->timestamps = info->timestamp_info;
}

static void RecordCopyPass(SDL_GPUCommandBuffer *commandBuffer, const SDL_GPUCopyPassInfo *info)
{
    TestCommandBuffer *command = (TestCommandBuffer *)commandBuffer;
    command->timestamps = info->timestamp_info;
}

static void RecordQueryBegin(SDL_GPUCommandBuffer *commandBuffer, SDL_GPUOcclusionQueryType type, Uint32 offset)
{
    TestCommandBuffer *command = (TestCommandBuffer *)commandBuffer;
    (void)type;
    command->queryBegins += 1;
    command->queryOffset = offset;
}

static void RecordQueryEnd(SDL_GPUCommandBuffer *commandBuffer, Uint32 offset)
{
    TestCommandBuffer *command = (TestCommandBuffer *)commandBuffer;
    command->queryEnds += 1;
    command->queryOffset = offset;
}

static void RecordRenderEnd(SDL_GPUCommandBuffer *commandBuffer)
{
    TestCommandBuffer *command = (TestCommandBuffer *)commandBuffer;
    command->renderEnds += 1;
}

static bool TestOcclusionQueries(bool debug)
{
    SDL_GPUDevice device = { 0 };
    TestCommandBuffer command = { 0 };
    SDL_GPUCommandBuffer *cb = (SDL_GPUCommandBuffer *)&command;
    BufferCommonHeader query = { 0 };
    TextureCommonHeader target = { 0 };
    SDL_GPUDepthStencilTargetInfo2 depth = { 0 };
    SDL_GPURenderPassInfo info = { 0 };
    SDL_GPURenderPass *pass;

    command.header.device = &device;
    command.header.render_pass.command_buffer = cb;
    device.debug_mode = debug;
    device.BeginRenderPass = RecordRenderPass;
    device.BeginOcclusionQuery = RecordQueryBegin;
    device.EndOcclusionQuery = RecordQueryEnd;
    device.EndRenderPass = RecordRenderEnd;
    target.info.format = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;
    target.info.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
    target.info.layer_count_or_depth = target.info.num_levels = 1;
    target.info.width = target.info.height = 16;
    depth.texture = (SDL_GPUTexture *)&target;
    info.depth_stencil_target_info = &depth;
    pass = SDL_BeginGPURenderPass2(cb, &info);
    CHECK(pass);
    SDL_BeginGPUOcclusionQuery(pass, SDL_GPU_OCCLUSION_QUERY_BINARY, 0);
    CHECK(!command.queryBegins);
    SDL_EndGPURenderPass(pass);

    query.usage = SDL_GPU_BUFFERUSAGE_QUERY;
    query.size = 2048;
    info.occlusion_buffer = (SDL_GPUBuffer *)&query;
    pass = SDL_BeginGPURenderPass2(cb, &info);
    CHECK(pass);
    SDL_BeginGPUOcclusionQuery(pass, (SDL_GPUOcclusionQueryType)2, 0);
    SDL_BeginGPUOcclusionQuery(pass, SDL_GPU_OCCLUSION_QUERY_BINARY, 4);
    SDL_BeginGPUOcclusionQuery(pass, SDL_GPU_OCCLUSION_QUERY_BINARY, 2048);
    SDL_BeginGPUOcclusionQuery(pass, SDL_GPU_OCCLUSION_QUERY_BINARY, 0xfffffff8u);
    SDL_EndGPUOcclusionQuery(pass, SDL_MAX_UINT32);
    CHECK(!command.queryBegins && !command.queryEnds);

    SDL_BeginGPUOcclusionQuery(pass, SDL_GPU_OCCLUSION_QUERY_PRECISE, 2040);
    SDL_BeginGPUOcclusionQuery(pass, SDL_GPU_OCCLUSION_QUERY_BINARY, 0);
    SDL_EndGPUOcclusionQuery(pass, 0);
    SDL_EndGPURenderPass(pass);
    CHECK(command.renderEnds == 1 && !command.queryEnds);
    CHECK(command.queryBegins == 1 && command.queryOffset == 2040);
    SDL_EndGPUOcclusionQuery(pass, 2040);
    CHECK(command.queryEnds == 1 && command.queryOffset == 2040);
    for (Uint32 i = 1; i < MAX_OCCLUSION_QUERIES_PER_PASS; ++i) {
        // Reuse the last slot, then write sparse offsets in descending order.
        const Uint32 offset = (i == 1) ? 2040 : (MAX_OCCLUSION_QUERIES_PER_PASS - i) * 16;
        SDL_BeginGPUOcclusionQuery(pass, SDL_GPU_OCCLUSION_QUERY_BINARY, offset);
        SDL_EndGPUOcclusionQuery(pass, offset);
    }
    SDL_BeginGPUOcclusionQuery(pass, SDL_GPU_OCCLUSION_QUERY_BINARY, 0);
    CHECK(command.queryBegins == MAX_OCCLUSION_QUERIES_PER_PASS && command.queryEnds == command.queryBegins);
    SDL_EndGPURenderPass(pass);
    CHECK(command.renderEnds == 2);

    pass = SDL_BeginGPURenderPass2(cb, &info);
    CHECK(pass);
    SDL_BeginGPUOcclusionQuery(pass, SDL_GPU_OCCLUSION_QUERY_BINARY, 8);
    SDL_EndGPUOcclusionQuery(pass, 8);
    SDL_EndGPURenderPass(pass);
    CHECK(command.queryEnds == MAX_OCCLUSION_QUERIES_PER_PASS + 1 && command.renderEnds == 3);

    // A driver can have a smaller addressable range than the query buffer.
    query.size = 512 * 1024;
    for (Uint32 limit = 64 * 1024; limit <= 256 * 1024; limit *= 4) {
        const Uint32 begins = command.queryBegins;
        device.max_occlusion_query_offset = limit - 8;
        pass = SDL_BeginGPURenderPass2(cb, &info);
        CHECK(pass);
        SDL_BeginGPUOcclusionQuery(pass, SDL_GPU_OCCLUSION_QUERY_BINARY, limit);
        CHECK(command.queryBegins == begins);
        SDL_BeginGPUOcclusionQuery(pass, SDL_GPU_OCCLUSION_QUERY_BINARY, limit - 8);
        CHECK(command.queryBegins == begins + 1 && command.queryOffset == limit - 8);
        SDL_EndGPUOcclusionQuery(pass, limit - 8);
        CHECK(command.queryEnds == command.queryBegins);
        SDL_EndGPURenderPass(pass);
    }
    return true;
}

static bool TestPassRecording(void)
{
    SDL_GPUDevice device = { 0 };
    TestCommandBuffer command = { 0 };
    SDL_GPUCommandBuffer *cb = (SDL_GPUCommandBuffer *)&command;
    TextureCommonHeader target = { 0 }, storage[MAX_STORAGE_WRITE_TEXTURES] = { 0 };
    BufferCommonHeader query = { 0 }, buffers[MAX_STORAGE_WRITE_BUFFERS] = { 0 };
    SDL_GPUDepthStencilTargetInfo depth = { 0 };
    SDL_GPUDepthStencilTargetInfo2 depth2;
    SDL_GPURenderPassCreateInfo extended = { 0 };
    SDL_GPURenderPassInfo renderInfo = { 0 };
    SDL_GPUComputePassInfo computeInfo = { 0 };
    SDL_GPUCopyPassInfo copyInfo = { 0 };
    SDL_GPUTimestampInfo timestamps = { 0 };
    SDL_GPUStorageBufferReadWriteBinding writeBuffers[MAX_STORAGE_WRITE_BUFFERS] = { 0 };
    SDL_GPUStorageTextureReadWriteBinding writeTextures[MAX_STORAGE_WRITE_TEXTURES] = { 0 };
    SDL_GPURenderPass *render;
    SDL_GPUComputePass *compute;
    SDL_GPUCopyPass *copy;

    command.header.device = &device;
    command.header.render_pass.command_buffer = cb;
    command.header.compute_pass.command_buffer = cb;
    command.header.copy_pass.command_buffer = cb;
    device.debug_mode = true;
    device.max_multiview_views = 2;
    device.BeginRenderPass = RecordRenderPass;
    device.BeginComputePass = RecordComputePass;
    device.BeginCopyPass = RecordCopyPass;
    device.EndRenderPass = device.EndComputePass = device.EndCopyPass = SetPass;

    /* Both legacy entry points must widen the depth target before calling the driver. */
    target.info.type = SDL_GPU_TEXTURETYPE_2D_ARRAY;
    target.info.format = SDL_GPU_TEXTUREFORMAT_D24_UNORM_S8_UINT;
    target.info.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_TRANSIENT;
    target.info.width = target.info.height = 16;
    target.info.layer_count_or_depth = 255;
    target.info.num_levels = 1;
    depth.texture = (SDL_GPUTexture *)&target;
    depth.layer = 254;
    depth.load_op = depth.stencil_load_op = SDL_GPU_LOADOP_CLEAR;
    depth.store_op = depth.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
    depth.clear_depth = 0.5f;
    depth.clear_stencil = 7;
    render = SDL_BeginGPURenderPass(cb, NULL, 0, &depth);
    CHECK(render && !command.viewMask && !command.timestamps && !command.occlusionBuffer && !command.fragmentBuffer);
    CHECK(command.depth.texture == depth.texture && command.depth.layer == depth.layer);
    CHECK(command.depth.clear_depth == depth.clear_depth && command.depth.clear_stencil == depth.clear_stencil);
    SDL_EndGPURenderPass(render);

    /* Only one layer remains at 254. A two-view pass must start one layer earlier. */
    extended.depth_stencil_target_info = &depth;
    extended.view_mask = 3;
    CHECK(!SDL_BeginGPURenderPassEx(cb, &extended));
    CHECK(!command.viewMask);
    depth.layer = 253;
    command.failRenderPass = true;
    CHECK(!SDL_BeginGPURenderPassEx(cb, &extended));
    CHECK(command.viewMask == 3 && !command.header.render_pass.in_progress);
    CHECK(SDL_strcmp(SDL_GetError(), "Simulated render pass failure") == 0);
    command.failRenderPass = false;
    render = SDL_BeginGPURenderPassEx(cb, &extended);
    CHECK(render && command.header.render_pass.view_mask == 3 && command.depth.layer == depth.layer);
    CHECK(!command.timestamps && !command.occlusionBuffer);
    SDL_EndGPURenderPass(render);

    /* Native v2 passes preserve layers above 255, storage writes and timestamps. */
    query.usage = SDL_GPU_BUFFERUSAGE_QUERY;
    query.size = 16;
    timestamps.timestamp_buffer = (SDL_GPUBuffer *)&query;
    timestamps.pass_end_timestamp_offset = 8;
    for (Uint32 i = 0; i < SDL_arraysize(writeBuffers); ++i) {
        buffers[i].usage = SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_WRITE | SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_WRITE;
        buffers[i].size = 16;
        writeBuffers[i].buffer = (SDL_GPUBuffer *)&buffers[i];
    }
    target.info.layer_count_or_depth = 512;
    depth2 = command.depth;
    depth2.layer = 300;
    renderInfo.depth_stencil_target_info = &depth2;
    renderInfo.readwrite_fragment_storage_buffer_bindings = writeBuffers;
    renderInfo.num_readwrite_fragment_storage_buffer_bindings = SDL_arraysize(writeBuffers);
    renderInfo.timestamp_info = &timestamps;
    render = SDL_BeginGPURenderPass2(cb, &renderInfo);
    CHECK(render && !command.viewMask && command.depth.layer == 300);
    CHECK(command.fragmentBuffer == writeBuffers[0].buffer && command.timestamps == &timestamps);
    SDL_EndGPURenderPass(render);

    /* Both compute entry points accept whole-array bindings. */
    for (Uint32 i = 0; i < SDL_arraysize(writeTextures); ++i) {
        storage[i].info.type = SDL_GPU_TEXTURETYPE_2D_ARRAY;
        storage[i].info.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        storage[i].info.usage = SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE;
        storage[i].info.width = storage[i].info.height = 16;
        storage[i].info.layer_count_or_depth = 2;
        storage[i].info.num_levels = 1;
        writeTextures[i].texture = (SDL_GPUTexture *)&storage[i];
        writeTextures[i].layer = SDL_GPU_STORAGE_TEXTURE_ALL_LAYERS;
    }
    compute = SDL_BeginGPUComputePass(cb, writeTextures, 1, NULL, 0);
    CHECK(compute && command.storageLayer == SDL_GPU_STORAGE_TEXTURE_ALL_LAYERS && !command.timestamps);
    SDL_EndGPUComputePass(compute);

    computeInfo.readwrite_storage_texture_bindings = writeTextures;
    computeInfo.num_readwrite_storage_texture_bindings = SDL_arraysize(writeTextures);
    computeInfo.readwrite_storage_buffer_bindings = writeBuffers;
    computeInfo.num_readwrite_storage_buffer_bindings = SDL_arraysize(writeBuffers);
    computeInfo.timestamp_info = &timestamps;

    /* Both passes must reject a mapped buffer in the last slot even outside debug mode. */
    device.debug_mode = false;
    buffers[MAX_STORAGE_WRITE_BUFFERS - 1].persistent_mapped = true;
    CHECK(!SDL_BeginGPURenderPass2(cb, &renderInfo));
    CHECK(!SDL_BeginGPUComputePass2(cb, &computeInfo));
    CHECK(!command.timestamps);
    buffers[MAX_STORAGE_WRITE_BUFFERS - 1].persistent_mapped = false;

    /* A 3D mip is one subresource even when it contains several depth slices. */
    storage[0].info.type = SDL_GPU_TEXTURETYPE_3D;
    storage[0].info.usage |= SDL_GPU_TEXTUREUSAGE_GRAPHICS_STORAGE_WRITE;
    renderInfo.num_readwrite_fragment_storage_texture_bindings = 1;
    renderInfo.readwrite_fragment_storage_texture_bindings = writeTextures;
    CHECK(!SDL_BeginGPUComputePass2(cb, &computeInfo));
    writeTextures[0].layer = 1;
    CHECK(!SDL_BeginGPURenderPass2(cb, &renderInfo));
    CHECK(!SDL_BeginGPUComputePass2(cb, &computeInfo));
    writeTextures[0].layer = 0;
    render = SDL_BeginGPURenderPass2(cb, &renderInfo);
    CHECK(render);
    SDL_EndGPURenderPass(render);
    compute = SDL_BeginGPUComputePass2(cb, &computeInfo);
    CHECK(compute && command.storageLayer == 0);
    SDL_EndGPUComputePass(compute);
    storage[0].info.type = SDL_GPU_TEXTURETYPE_2D_ARRAY;
    writeTextures[0].layer = SDL_GPU_STORAGE_TEXTURE_ALL_LAYERS;
    CHECK(!SDL_BeginGPURenderPass2(cb, &renderInfo));
    renderInfo.num_readwrite_fragment_storage_texture_bindings = 0;
    renderInfo.readwrite_fragment_storage_texture_bindings = NULL;
    command.timestamps = NULL;

    /* Query results are GPU writes, even if the buffer was created for CPU writes only. */
    copyInfo.timestamp_info = &timestamps;
    query.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
    query.persistent_mapped = true;
    CHECK(!SDL_BeginGPURenderPass2(cb, &renderInfo));
    CHECK(!SDL_BeginGPUComputePass2(cb, &computeInfo));
    CHECK(!SDL_BeginGPUCopyPass2(cb, &copyInfo));
    renderInfo.timestamp_info = NULL;
    renderInfo.occlusion_buffer = (SDL_GPUBuffer *)&query;
    CHECK(!SDL_BeginGPURenderPass2(cb, &renderInfo));

    /* Check usage and persistent mapping independently. */
    query.persistent_mapped = false;
    CHECK(!SDL_BeginGPURenderPass2(cb, &renderInfo));
    CHECK(!SDL_BeginGPUCopyPass2(cb, &copyInfo));
    query.usage = SDL_GPU_BUFFERUSAGE_QUERY;
    query.persistent_mapped = true;
    CHECK(!SDL_BeginGPURenderPass2(cb, &renderInfo));
    CHECK(!SDL_BeginGPUComputePass2(cb, &computeInfo));
    query.persistent_mapped = false;

    query.size = 4;
    CHECK(!SDL_BeginGPURenderPass2(cb, &renderInfo));
    CHECK(!SDL_BeginGPUCopyPass2(cb, &copyInfo));
    query.size = 16;
    timestamps.timestamp_buffer = NULL;
    CHECK(!SDL_BeginGPUCopyPass2(cb, &copyInfo));
    timestamps.timestamp_buffer = (SDL_GPUBuffer *)&query;
    timestamps.pass_start_timestamp_offset = 4;
    CHECK(!SDL_BeginGPUComputePass2(cb, &computeInfo));
    timestamps.pass_start_timestamp_offset = 0;
    timestamps.pass_end_timestamp_offset = 0xFFFFFFF8u;
    CHECK(!SDL_BeginGPUCopyPass2(cb, &copyInfo));
    timestamps.pass_end_timestamp_offset = 8;
    CHECK(!command.timestamps && !command.occlusionBuffer);

    device.debug_mode = true;
    render = SDL_BeginGPURenderPass2(cb, &renderInfo);
    CHECK(render && command.occlusionBuffer == renderInfo.occlusion_buffer && !command.timestamps);
    SDL_EndGPURenderPass(render);

    compute = SDL_BeginGPUComputePass2(cb, &computeInfo);
    CHECK(compute && command.storageLayer == SDL_GPU_STORAGE_TEXTURE_ALL_LAYERS && command.timestamps == &timestamps);
    CHECK(command.header.compute_pass.read_write_storage_texture_bound[MAX_STORAGE_WRITE_TEXTURES - 1]);
    CHECK(command.header.compute_pass.read_write_storage_buffer_bound[MAX_STORAGE_WRITE_BUFFERS - 1]);
    SDL_EndGPUComputePass(compute);
    CHECK(!command.header.compute_pass.read_write_storage_texture_bound[MAX_STORAGE_WRITE_TEXTURES - 1]);
    CHECK(!command.header.compute_pass.read_write_storage_buffer_bound[MAX_STORAGE_WRITE_BUFFERS - 1]);

    copy = SDL_BeginGPUCopyPass(cb);
    CHECK(copy && !command.timestamps);
    SDL_EndGPUCopyPass(copy);
    copy = SDL_BeginGPUCopyPass2(cb, &copyInfo);
    CHECK(copy && command.timestamps == &timestamps);
    SDL_EndGPUCopyPass(copy);
    return true;
}

static int recorded;
static bool failBuild;
static int compactionQueriesRecorded;
static bool failCompactionQuery;
static Uint32 lastCompactionOffset;

static bool RecordCompactionQuery(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUAccelerationStructure *source,
    SDL_GPUBuffer *dstBuffer,
    Uint32 dstOffset)
{
    (void)commandBuffer;
    (void)source;
    (void)dstBuffer;
    ++compactionQueriesRecorded;
    lastCompactionOffset = dstOffset;
    if (failCompactionQuery) {
        return SDL_SetError("Simulated query pool creation failure");
    }
    return true;
}

static bool RecordBuild(SDL_GPUCommandBuffer *commandBuffer,
                        const SDL_GPUAccelerationStructureBuildInfo *buildinfo,
                        SDL_GPUAccelerationStructure *src, SDL_GPUAccelerationStructure *dst,
                        SDL_GPUBuffer *scratch, Uint64 offset)
{
    (void)commandBuffer;
    (void)buildinfo;
    (void)src;
    (void)dst;
    (void)scratch;
    (void)offset;
    ++recorded;
    if (failBuild) {
        return SDL_SetError("Simulated staging allocation failure");
    }
    return true;
}

static bool TestRecording(void)
{
    SDL_GPUDevice device;
    CommandBufferCommonHeader command;
    AccelerationStructureCommonHeader dst;
    BufferCommonHeader scratch;
    SDL_GPUAccelerationStructureBuildInfo build;
    SDL_GPUAccelerationStructurePass *pass;

    SDL_zero(device);
    SDL_zero(command);
    SDL_zero(dst);
    SDL_zero(scratch);
    SDL_zero(build);
    command.device = &device;
    device.supports_raytracing_inline = true;
    device.debug_mode = true;
    device.raytracing_scratch_alignment = 256;
    device.BeginAccelerationStructurePass = SetPass;
    device.BuildAccelerationStructure = RecordBuild;
    device.EndAccelerationStructurePass = SetPass;
    scratch.usage = SDL_GPU_BUFFERUSAGE_ACCELERATION_STRUCTURE_SCRATCH;
    build.type = dst.type = SDL_GPU_ACCELERATIONSTRUCTURETYPE_TOP_LEVEL;
    build.mode = SDL_GPU_ACCELERATIONSTRUCTUREBUILDMODE_BUILD;

    pass = SDL_BeginGPUAccelerationStructurePass((SDL_GPUCommandBuffer *)&command);
    CHECK(pass);
    CHECK(!SDL_TryBuildGPUAccelerationStructure(pass, &build, NULL, (SDL_GPUAccelerationStructure *)&dst, (SDL_GPUBuffer *)&scratch, 1));
    CHECK(recorded == 0);

    failBuild = true;
    CHECK(!SDL_TryBuildGPUAccelerationStructure(pass, &build, NULL, (SDL_GPUAccelerationStructure *)&dst, (SDL_GPUBuffer *)&scratch, 0));
    CHECK(recorded == 1 && SDL_strcmp(SDL_GetError(), "Simulated staging allocation failure") == 0);
    SDL_EndGPUAccelerationStructurePass(pass);

    failBuild = false;
    pass = SDL_BeginGPUAccelerationStructurePass((SDL_GPUCommandBuffer *)&command);
    CHECK(pass);
    CHECK(SDL_TryBuildGPUAccelerationStructure(pass, &build, NULL, (SDL_GPUAccelerationStructure *)&dst, (SDL_GPUBuffer *)&scratch, 0));
    SDL_BuildGPUAccelerationStructure(pass, &build, NULL, (SDL_GPUAccelerationStructure *)&dst, (SDL_GPUBuffer *)&scratch, 0);
    CHECK(recorded == 3);
    SDL_EndGPUAccelerationStructurePass(pass);
    return true;
}

static bool TestCompactedSizeQuery(void)
{
    SDL_GPUDevice device;
    CommandBufferCommonHeader command;
    AccelerationStructureCommonHeader blas;
    BufferCommonHeader dstBuf;
    SDL_GPUAccelerationStructurePass *pass;

    SDL_zero(device);
    SDL_zero(command);
    SDL_zero(blas);
    SDL_zero(dstBuf);
    compactionQueriesRecorded = 0;
    failCompactionQuery = false;
    lastCompactionOffset = 0;

    command.device = &device;
    device.supports_raytracing_inline = true;
    device.supports_raytracing_compaction = true;
    device.debug_mode = true;
    device.BeginAccelerationStructurePass = SetPass;
    device.WriteAccelerationStructureCompactedSize = RecordCompactionQuery;
    device.EndAccelerationStructurePass = SetPass;
    blas.type = SDL_GPU_ACCELERATIONSTRUCTURETYPE_BOTTOM_LEVEL;
    dstBuf.size = 16;
    dstBuf.usage = SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_WRITE;

    pass = SDL_BeginGPUAccelerationStructurePass((SDL_GPUCommandBuffer *)&command);
    CHECK(pass);

    /* Null checks, 8-byte alignment, bounds, and usage validation. */
    CHECK(!SDL_WriteGPUAccelerationStructureCompactedSize(NULL, (SDL_GPUAccelerationStructure *)&blas, (SDL_GPUBuffer *)&dstBuf, 0));
    CHECK(!SDL_WriteGPUAccelerationStructureCompactedSize(pass, NULL, (SDL_GPUBuffer *)&dstBuf, 0));
    CHECK(!SDL_WriteGPUAccelerationStructureCompactedSize(pass, (SDL_GPUAccelerationStructure *)&blas, NULL, 0));
    CHECK(!SDL_WriteGPUAccelerationStructureCompactedSize(pass, (SDL_GPUAccelerationStructure *)&blas, (SDL_GPUBuffer *)&dstBuf, 4));
    CHECK(!SDL_WriteGPUAccelerationStructureCompactedSize(pass, (SDL_GPUAccelerationStructure *)&blas, (SDL_GPUBuffer *)&dstBuf, 16));
    CHECK(!SDL_WriteGPUAccelerationStructureCompactedSize(pass, (SDL_GPUAccelerationStructure *)&blas, (SDL_GPUBuffer *)&dstBuf, 0xFFFFFFF8u));
    dstBuf.usage = SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_READ;
    CHECK(!SDL_WriteGPUAccelerationStructureCompactedSize(pass, (SDL_GPUAccelerationStructure *)&blas, (SDL_GPUBuffer *)&dstBuf, 0));
    dstBuf.usage = SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_WRITE;
    CHECK(compactionQueriesRecorded == 0);

    /* Compaction capability gate returns gracefully without invoking backend. */
    device.supports_raytracing_compaction = false;
    CHECK(!SDL_WriteGPUAccelerationStructureCompactedSize(pass, (SDL_GPUAccelerationStructure *)&blas, (SDL_GPUBuffer *)&dstBuf, 0));
    CHECK(compactionQueriesRecorded == 0);
    device.supports_raytracing_compaction = true;

    /* Valid 8-byte aligned offsets succeed and propagate backend failures cleanly. */
    CHECK(SDL_WriteGPUAccelerationStructureCompactedSize(pass, (SDL_GPUAccelerationStructure *)&blas, (SDL_GPUBuffer *)&dstBuf, 8));
    CHECK(compactionQueriesRecorded == 1 && lastCompactionOffset == 8);

    failCompactionQuery = true;
    CHECK(!SDL_WriteGPUAccelerationStructureCompactedSize(pass, (SDL_GPUAccelerationStructure *)&blas, (SDL_GPUBuffer *)&dstBuf, 0));
    CHECK(compactionQueriesRecorded == 2 && SDL_strcmp(SDL_GetError(), "Simulated query pool creation failure") == 0);

    SDL_EndGPUAccelerationStructurePass(pass);

    /* Calling outside an active AS pass fails in debug mode. */
    failCompactionQuery = false;
    CHECK(!SDL_WriteGPUAccelerationStructureCompactedSize(pass, (SDL_GPUAccelerationStructure *)&blas, (SDL_GPUBuffer *)&dstBuf, 0));
    CHECK(compactionQueriesRecorded == 2);
    return true;
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

#ifdef SDL_GPU_VULKAN
    if (!TestMappedMemory() || !TestSwapchainPreTransform()) {
        return 1;
    }
#endif
    return TestResourceTableLifetimes() && TestTextureBackings() && TestSwapchainTransformAPI() &&
           TestPassRecording() && TestOcclusionQueries(false) && TestOcclusionQueries(true) &&
           TestRecording() && TestCompactedSizeQuery() ? 0 : 1;
}
