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

static int recorded;
static bool failBuild;
static int compactionQueriesRecorded;
static bool failCompactionQuery;
static Uint32 lastCompactionOffset;

static void SetPass(SDL_GPUCommandBuffer *commandBuffer)
{
    (void)commandBuffer;
}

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
    return TestResourceTableLifetimes() && TestTextureBackings() && TestSwapchainTransformAPI() && TestRecording() && TestCompactedSizeQuery() ? 0 : 1;
}
