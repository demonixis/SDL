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

#include "SDL_internal.h"

#ifdef SDL_GPU_VULKAN

#define VK_NO_PROTOTYPES
#include "../../video/khronos/vulkan/vulkan.h"

#ifdef HAVE_GPU_OPENXR
#define XR_USE_GRAPHICS_API_VULKAN 1
#include "../xr/SDL_openxr_internal.h"
#include "../xr/SDL_openxrdyn.h"
#include "../xr/SDL_gpu_openxr.h"
#endif

#include <SDL3/SDL_vulkan.h>

#include "../SDL_sysgpu.h"
#include "../af_sdl_multiview.h"
#include "../af_sdl_foveation.h"
#include "sdl_vulkan_swapchain_transform.h"
#include "../../events/SDL_windowevents_c.h"

// Global Vulkan Loader Entry Points

static PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = NULL;

#define VULKAN_GLOBAL_FUNCTION(name) \
    static PFN_##name name = NULL;
#include "SDL_gpu_vulkan_vkfuncs.h"

typedef struct VulkanExtensions
{
    // These extensions are required!

    // Globally supported
    Uint8 KHR_swapchain;
    // Core since 1.1, needed for negative VkViewport::height
    Uint8 KHR_maintenance1;
    Uint8 KHR_multiview;
    Uint8 KHR_maintenance2;
    Uint8 KHR_create_renderpass2;
    Uint8 KHR_fragment_shading_rate;
    Uint8 EXT_fragment_density_map;
    Uint8 EXT_fragment_density_map2;
    Uint8 EXT_fragment_density_map_offset;
    Uint8 QCOM_fragment_density_map_offset;

    // These extensions are optional!

    // Core since 1.2, but requires annoying paperwork to implement
    Uint8 KHR_driver_properties;
    // Only required to detect devices using Dozen D3D12 driver
    Uint8 MSFT_layered_driver;
    // Only required for decoding HDR ASTC textures
    Uint8 EXT_texture_compression_astc_hdr;
    // Enables GPU-driven draw counts (promoted to Vulkan 1.2)
    Uint8 KHR_draw_indirect_count;
    // Enables 16-bit float shader arithmetic on Vulkan 1.1 (promoted to Vulkan 1.2)
    Uint8 KHR_shader_float16_int8;
    // Inline ray tracing extensions (Vulkan 1.2+)
    Uint8 KHR_acceleration_structure;
    Uint8 KHR_ray_query;
    Uint8 KHR_deferred_host_operations;
} VulkanExtensions;

// Defines

#define SMALL_ALLOCATION_THRESHOLD    2097152  // 2   MiB
#define SMALL_ALLOCATION_SIZE         16777216 // 16  MiB
#define LARGE_ALLOCATION_INCREMENT    67108864 // 64  MiB
#define MAX_UBO_SECTION_SIZE          4096     // 4   KiB
#define DESCRIPTOR_POOL_SIZE          128
#define WINDOW_PROPERTY_DATA          "SDL.internal.gpu.vulkan.data"

#define IDENTITY_SWIZZLE               \
    {                                  \
        VK_COMPONENT_SWIZZLE_IDENTITY, \
        VK_COMPONENT_SWIZZLE_IDENTITY, \
        VK_COMPONENT_SWIZZLE_IDENTITY, \
        VK_COMPONENT_SWIZZLE_IDENTITY  \
    }

// Conversions

static VkPresentModeKHR SDLToVK_PresentMode[] = {
    VK_PRESENT_MODE_FIFO_KHR,
    VK_PRESENT_MODE_IMMEDIATE_KHR,
    VK_PRESENT_MODE_MAILBOX_KHR
};

static VkFormat SDLToVK_TextureFormat[] = {
    VK_FORMAT_UNDEFINED,                   // INVALID
    VK_FORMAT_R8_UNORM,                    // A8_UNORM
    VK_FORMAT_R8_UNORM,                    // R8_UNORM
    VK_FORMAT_R8G8_UNORM,                  // R8G8_UNORM
    VK_FORMAT_R8G8B8A8_UNORM,              // R8G8B8A8_UNORM
    VK_FORMAT_R16_UNORM,                   // R16_UNORM
    VK_FORMAT_R16G16_UNORM,                // R16G16_UNORM
    VK_FORMAT_R16G16B16A16_UNORM,          // R16G16B16A16_UNORM
    VK_FORMAT_A2B10G10R10_UNORM_PACK32,    // R10G10B10A2_UNORM
    VK_FORMAT_R5G6B5_UNORM_PACK16,         // B5G6R5_UNORM
    VK_FORMAT_A1R5G5B5_UNORM_PACK16,       // B5G5R5A1_UNORM
    VK_FORMAT_B4G4R4A4_UNORM_PACK16,       // B4G4R4A4_UNORM
    VK_FORMAT_B8G8R8A8_UNORM,              // B8G8R8A8_UNORM
    VK_FORMAT_BC1_RGBA_UNORM_BLOCK,        // BC1_UNORM
    VK_FORMAT_BC2_UNORM_BLOCK,             // BC2_UNORM
    VK_FORMAT_BC3_UNORM_BLOCK,             // BC3_UNORM
    VK_FORMAT_BC4_UNORM_BLOCK,             // BC4_UNORM
    VK_FORMAT_BC5_UNORM_BLOCK,             // BC5_UNORM
    VK_FORMAT_BC7_UNORM_BLOCK,             // BC7_UNORM
    VK_FORMAT_BC6H_SFLOAT_BLOCK,           // BC6H_FLOAT
    VK_FORMAT_BC6H_UFLOAT_BLOCK,           // BC6H_UFLOAT
    VK_FORMAT_R8_SNORM,                    // R8_SNORM
    VK_FORMAT_R8G8_SNORM,                  // R8G8_SNORM
    VK_FORMAT_R8G8B8A8_SNORM,              // R8G8B8A8_SNORM
    VK_FORMAT_R16_SNORM,                   // R16_SNORM
    VK_FORMAT_R16G16_SNORM,                // R16G16_SNORM
    VK_FORMAT_R16G16B16A16_SNORM,          // R16G16B16A16_SNORM
    VK_FORMAT_R16_SFLOAT,                  // R16_FLOAT
    VK_FORMAT_R16G16_SFLOAT,               // R16G16_FLOAT
    VK_FORMAT_R16G16B16A16_SFLOAT,         // R16G16B16A16_FLOAT
    VK_FORMAT_R32_SFLOAT,                  // R32_FLOAT
    VK_FORMAT_R32G32_SFLOAT,               // R32G32_FLOAT
    VK_FORMAT_R32G32B32A32_SFLOAT,         // R32G32B32A32_FLOAT
    VK_FORMAT_B10G11R11_UFLOAT_PACK32,     // R11G11B10_UFLOAT
    VK_FORMAT_R8_UINT,                     // R8_UINT
    VK_FORMAT_R8G8_UINT,                   // R8G8_UINT
    VK_FORMAT_R8G8B8A8_UINT,               // R8G8B8A8_UINT
    VK_FORMAT_R16_UINT,                    // R16_UINT
    VK_FORMAT_R16G16_UINT,                 // R16G16_UINT
    VK_FORMAT_R16G16B16A16_UINT,           // R16G16B16A16_UINT
    VK_FORMAT_R32_UINT,                    // R32_UINT
    VK_FORMAT_R32G32_UINT,                 // R32G32_UINT
    VK_FORMAT_R32G32B32A32_UINT,           // R32G32B32A32_UINT
    VK_FORMAT_R8_SINT,                     // R8_INT
    VK_FORMAT_R8G8_SINT,                   // R8G8_INT
    VK_FORMAT_R8G8B8A8_SINT,               // R8G8B8A8_INT
    VK_FORMAT_R16_SINT,                    // R16_INT
    VK_FORMAT_R16G16_SINT,                 // R16G16_INT
    VK_FORMAT_R16G16B16A16_SINT,           // R16G16B16A16_INT
    VK_FORMAT_R32_SINT,                    // R32_INT
    VK_FORMAT_R32G32_SINT,                 // R32G32_INT
    VK_FORMAT_R32G32B32A32_SINT,           // R32G32B32A32_INT
    VK_FORMAT_R8G8B8A8_SRGB,               // R8G8B8A8_UNORM_SRGB
    VK_FORMAT_B8G8R8A8_SRGB,               // B8G8R8A8_UNORM_SRGB
    VK_FORMAT_BC1_RGBA_SRGB_BLOCK,         // BC1_UNORM_SRGB
    VK_FORMAT_BC2_SRGB_BLOCK,              // BC2_UNORM_SRGB
    VK_FORMAT_BC3_SRGB_BLOCK,              // BC3_UNORM_SRGB
    VK_FORMAT_BC7_SRGB_BLOCK,              // BC7_UNORM_SRGB
    VK_FORMAT_D16_UNORM,                   // D16_UNORM
    VK_FORMAT_X8_D24_UNORM_PACK32,         // D24_UNORM
    VK_FORMAT_D32_SFLOAT,                  // D32_FLOAT
    VK_FORMAT_D24_UNORM_S8_UINT,           // D24_UNORM_S8_UINT
    VK_FORMAT_D32_SFLOAT_S8_UINT,          // D32_FLOAT_S8_UINT
    VK_FORMAT_ASTC_4x4_UNORM_BLOCK,        // ASTC_4x4_UNORM
    VK_FORMAT_ASTC_5x4_UNORM_BLOCK,        // ASTC_5x4_UNORM
    VK_FORMAT_ASTC_5x5_UNORM_BLOCK,        // ASTC_5x5_UNORM
    VK_FORMAT_ASTC_6x5_UNORM_BLOCK,        // ASTC_6x5_UNORM
    VK_FORMAT_ASTC_6x6_UNORM_BLOCK,        // ASTC_6x6_UNORM
    VK_FORMAT_ASTC_8x5_UNORM_BLOCK,        // ASTC_8x5_UNORM
    VK_FORMAT_ASTC_8x6_UNORM_BLOCK,        // ASTC_8x6_UNORM
    VK_FORMAT_ASTC_8x8_UNORM_BLOCK,        // ASTC_8x8_UNORM
    VK_FORMAT_ASTC_10x5_UNORM_BLOCK,       // ASTC_10x5_UNORM
    VK_FORMAT_ASTC_10x6_UNORM_BLOCK,       // ASTC_10x6_UNORM
    VK_FORMAT_ASTC_10x8_UNORM_BLOCK,       // ASTC_10x8_UNORM
    VK_FORMAT_ASTC_10x10_UNORM_BLOCK,      // ASTC_10x10_UNORM
    VK_FORMAT_ASTC_12x10_UNORM_BLOCK,      // ASTC_12x10_UNORM
    VK_FORMAT_ASTC_12x12_UNORM_BLOCK,      // ASTC_12x12_UNORM
    VK_FORMAT_ASTC_4x4_SRGB_BLOCK,         // ASTC_4x4_UNORM_SRGB
    VK_FORMAT_ASTC_5x4_SRGB_BLOCK,         // ASTC_5x4_UNORM_SRGB
    VK_FORMAT_ASTC_5x5_SRGB_BLOCK,         // ASTC_5x5_UNORM_SRGB
    VK_FORMAT_ASTC_6x5_SRGB_BLOCK,         // ASTC_6x5_UNORM_SRGB
    VK_FORMAT_ASTC_6x6_SRGB_BLOCK,         // ASTC_6x6_UNORM_SRGB
    VK_FORMAT_ASTC_8x5_SRGB_BLOCK,         // ASTC_8x5_UNORM_SRGB
    VK_FORMAT_ASTC_8x6_SRGB_BLOCK,         // ASTC_8x6_UNORM_SRGB
    VK_FORMAT_ASTC_8x8_SRGB_BLOCK,         // ASTC_8x8_UNORM_SRGB
    VK_FORMAT_ASTC_10x5_SRGB_BLOCK,        // ASTC_10x5_UNORM_SRGB
    VK_FORMAT_ASTC_10x6_SRGB_BLOCK,        // ASTC_10x6_UNORM_SRGB
    VK_FORMAT_ASTC_10x8_SRGB_BLOCK,        // ASTC_10x8_UNORM_SRGB
    VK_FORMAT_ASTC_10x10_SRGB_BLOCK,       // ASTC_10x10_UNORM_SRGB
    VK_FORMAT_ASTC_12x10_SRGB_BLOCK,       // ASTC_12x10_UNORM_SRGB
    VK_FORMAT_ASTC_12x12_SRGB_BLOCK,       // ASTC_12x12_UNORM_SRGB
    VK_FORMAT_ASTC_4x4_SFLOAT_BLOCK_EXT,   // ASTC_4x4_FLOAT
    VK_FORMAT_ASTC_5x4_SFLOAT_BLOCK_EXT,   // ASTC_5x4_FLOAT
    VK_FORMAT_ASTC_5x5_SFLOAT_BLOCK_EXT,   // ASTC_5x5_FLOAT
    VK_FORMAT_ASTC_6x5_SFLOAT_BLOCK_EXT,   // ASTC_6x5_FLOAT
    VK_FORMAT_ASTC_6x6_SFLOAT_BLOCK_EXT,   // ASTC_6x6_FLOAT
    VK_FORMAT_ASTC_8x5_SFLOAT_BLOCK_EXT,   // ASTC_8x5_FLOAT
    VK_FORMAT_ASTC_8x6_SFLOAT_BLOCK_EXT,   // ASTC_8x6_FLOAT
    VK_FORMAT_ASTC_8x8_SFLOAT_BLOCK_EXT,   // ASTC_8x8_FLOAT
    VK_FORMAT_ASTC_10x5_SFLOAT_BLOCK_EXT,  // ASTC_10x5_FLOAT
    VK_FORMAT_ASTC_10x6_SFLOAT_BLOCK_EXT,  // ASTC_10x6_FLOAT
    VK_FORMAT_ASTC_10x8_SFLOAT_BLOCK_EXT,  // ASTC_10x8_FLOAT
    VK_FORMAT_ASTC_10x10_SFLOAT_BLOCK_EXT, // ASTC_10x10_FLOAT
    VK_FORMAT_ASTC_12x10_SFLOAT_BLOCK_EXT, // ASTC_12x10_FLOAT
    VK_FORMAT_ASTC_12x12_SFLOAT_BLOCK      // ASTC_12x12_FLOAT
};
SDL_COMPILE_TIME_ASSERT(SDLToVK_TextureFormat, SDL_arraysize(SDLToVK_TextureFormat) == SDL_GPU_TEXTUREFORMAT_MAX_ENUM_VALUE);

static VkComponentMapping SwizzleForSDLFormat(SDL_GPUTextureFormat format)
{
    if (format == SDL_GPU_TEXTUREFORMAT_A8_UNORM) {
        // TODO: use VK_FORMAT_A8_UNORM_KHR from VK_KHR_maintenance5 when available
        return (VkComponentMapping){
            VK_COMPONENT_SWIZZLE_ZERO,
            VK_COMPONENT_SWIZZLE_ZERO,
            VK_COMPONENT_SWIZZLE_ZERO,
            VK_COMPONENT_SWIZZLE_R,
        };
    }

    if (format == SDL_GPU_TEXTUREFORMAT_B4G4R4A4_UNORM) {
        // ARGB -> BGRA
        // TODO: use VK_FORMAT_A4R4G4B4_UNORM_PACK16_EXT from VK_EXT_4444_formats when available
        return (VkComponentMapping){
            VK_COMPONENT_SWIZZLE_G,
            VK_COMPONENT_SWIZZLE_R,
            VK_COMPONENT_SWIZZLE_A,
            VK_COMPONENT_SWIZZLE_B,
        };
    }

    return (VkComponentMapping)IDENTITY_SWIZZLE;
}

static VkFormat SwapchainCompositionToFormat[] = {
    VK_FORMAT_B8G8R8A8_UNORM,          // SDR
    VK_FORMAT_B8G8R8A8_SRGB,           // SDR_LINEAR
    VK_FORMAT_R16G16B16A16_SFLOAT,     // HDR_EXTENDED_LINEAR
    VK_FORMAT_A2B10G10R10_UNORM_PACK32 // HDR10_ST2084
};

static VkFormat SwapchainCompositionToFallbackFormat[] = {
    VK_FORMAT_R8G8B8A8_UNORM, // SDR
    VK_FORMAT_R8G8B8A8_SRGB,  // SDR_LINEAR
    VK_FORMAT_UNDEFINED,      // HDR_EXTENDED_LINEAR (no fallback)
    VK_FORMAT_UNDEFINED       // HDR10_ST2084 (no fallback)
};

static SDL_GPUTextureFormat SwapchainCompositionToSDLFormat(
    SDL_GPUSwapchainComposition composition,
    bool usingFallback)
{
    switch (composition) {
    case SDL_GPU_SWAPCHAINCOMPOSITION_SDR:
        return usingFallback ? SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM : SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM;
    case SDL_GPU_SWAPCHAINCOMPOSITION_SDR_LINEAR:
        return usingFallback ? SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM_SRGB : SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM_SRGB;
    case SDL_GPU_SWAPCHAINCOMPOSITION_HDR_EXTENDED_LINEAR:
        return SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT;
    case SDL_GPU_SWAPCHAINCOMPOSITION_HDR10_ST2084:
        return SDL_GPU_TEXTUREFORMAT_R10G10B10A2_UNORM;
    default:
        return SDL_GPU_TEXTUREFORMAT_INVALID;
    }
}

static VkColorSpaceKHR SwapchainCompositionToColorSpace[] = {
    VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,       // SDR
    VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,       // SDR_LINEAR
    VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT, // HDR_EXTENDED_LINEAR
    VK_COLOR_SPACE_HDR10_ST2084_EXT          // HDR10_ST2084
};

static VkComponentMapping SwapchainCompositionSwizzle[] = {
    IDENTITY_SWIZZLE, // SDR
    IDENTITY_SWIZZLE, // SDR_LINEAR
    IDENTITY_SWIZZLE, // HDR_EXTENDED_LINEAR
    {
        // HDR10_ST2084
        VK_COMPONENT_SWIZZLE_R,
        VK_COMPONENT_SWIZZLE_G,
        VK_COMPONENT_SWIZZLE_B,
        VK_COMPONENT_SWIZZLE_A,
    }
};

static VkFormat SDLToVK_VertexFormat[] = {
    VK_FORMAT_UNDEFINED,               // INVALID
    VK_FORMAT_R32_SINT,                // INT
    VK_FORMAT_R32G32_SINT,             // INT2
    VK_FORMAT_R32G32B32_SINT,          // INT3
    VK_FORMAT_R32G32B32A32_SINT,       // INT4
    VK_FORMAT_R32_UINT,                // UINT
    VK_FORMAT_R32G32_UINT,             // UINT2
    VK_FORMAT_R32G32B32_UINT,          // UINT3
    VK_FORMAT_R32G32B32A32_UINT,       // UINT4
    VK_FORMAT_R32_SFLOAT,              // FLOAT
    VK_FORMAT_R32G32_SFLOAT,           // FLOAT2
    VK_FORMAT_R32G32B32_SFLOAT,        // FLOAT3
    VK_FORMAT_R32G32B32A32_SFLOAT,     // FLOAT4
    VK_FORMAT_R8G8_SINT,               // BYTE2
    VK_FORMAT_R8G8B8A8_SINT,           // BYTE4
    VK_FORMAT_R8G8_UINT,               // UBYTE2
    VK_FORMAT_R8G8B8A8_UINT,           // UBYTE4
    VK_FORMAT_R8G8_SNORM,              // BYTE2_NORM
    VK_FORMAT_R8G8B8A8_SNORM,          // BYTE4_NORM
    VK_FORMAT_R8G8_UNORM,              // UBYTE2_NORM
    VK_FORMAT_R8G8B8A8_UNORM,          // UBYTE4_NORM
    VK_FORMAT_R16G16_SINT,             // SHORT2
    VK_FORMAT_R16G16B16A16_SINT,       // SHORT4
    VK_FORMAT_R16G16_UINT,             // USHORT2
    VK_FORMAT_R16G16B16A16_UINT,       // USHORT4
    VK_FORMAT_R16G16_SNORM,            // SHORT2_NORM
    VK_FORMAT_R16G16B16A16_SNORM,      // SHORT4_NORM
    VK_FORMAT_R16G16_UNORM,            // USHORT2_NORM
    VK_FORMAT_R16G16B16A16_UNORM,      // USHORT4_NORM
    VK_FORMAT_R16G16_SFLOAT,           // HALF2
    VK_FORMAT_R16G16B16A16_SFLOAT,     // HALF4
    VK_FORMAT_A2B10G10R10_UNORM_PACK32 // R10G10B10A2_UNORM
};
SDL_COMPILE_TIME_ASSERT(SDLToVK_VertexFormat, SDL_arraysize(SDLToVK_VertexFormat) == SDL_GPU_VERTEXELEMENTFORMAT_MAX_ENUM_VALUE);

static VkIndexType SDLToVK_IndexType[] = {
    VK_INDEX_TYPE_UINT16,
    VK_INDEX_TYPE_UINT32
};

static VkPrimitiveTopology SDLToVK_PrimitiveType[] = {
    VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
    VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
    VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
    VK_PRIMITIVE_TOPOLOGY_LINE_STRIP,
    VK_PRIMITIVE_TOPOLOGY_POINT_LIST
};

static VkCullModeFlags SDLToVK_CullMode[] = {
    VK_CULL_MODE_NONE,
    VK_CULL_MODE_FRONT_BIT,
    VK_CULL_MODE_BACK_BIT,
    VK_CULL_MODE_FRONT_AND_BACK
};

static VkFrontFace SDLToVK_FrontFace[] = {
    VK_FRONT_FACE_COUNTER_CLOCKWISE,
    VK_FRONT_FACE_CLOCKWISE
};

static VkBlendFactor SDLToVK_BlendFactor[] = {
    VK_BLEND_FACTOR_ZERO, // INVALID
    VK_BLEND_FACTOR_ZERO,
    VK_BLEND_FACTOR_ONE,
    VK_BLEND_FACTOR_SRC_COLOR,
    VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
    VK_BLEND_FACTOR_DST_COLOR,
    VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR,
    VK_BLEND_FACTOR_SRC_ALPHA,
    VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
    VK_BLEND_FACTOR_DST_ALPHA,
    VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA,
    VK_BLEND_FACTOR_CONSTANT_COLOR,
    VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR,
    VK_BLEND_FACTOR_SRC_ALPHA_SATURATE
};
SDL_COMPILE_TIME_ASSERT(SDLToVK_BlendFactor, SDL_arraysize(SDLToVK_BlendFactor) == SDL_GPU_BLENDFACTOR_MAX_ENUM_VALUE);

static VkBlendOp SDLToVK_BlendOp[] = {
    VK_BLEND_OP_ADD, // INVALID
    VK_BLEND_OP_ADD,
    VK_BLEND_OP_SUBTRACT,
    VK_BLEND_OP_REVERSE_SUBTRACT,
    VK_BLEND_OP_MIN,
    VK_BLEND_OP_MAX
};
SDL_COMPILE_TIME_ASSERT(SDLToVK_BlendOp, SDL_arraysize(SDLToVK_BlendOp) == SDL_GPU_BLENDOP_MAX_ENUM_VALUE);

static VkCompareOp SDLToVK_CompareOp[] = {
    VK_COMPARE_OP_NEVER, // INVALID
    VK_COMPARE_OP_NEVER,
    VK_COMPARE_OP_LESS,
    VK_COMPARE_OP_EQUAL,
    VK_COMPARE_OP_LESS_OR_EQUAL,
    VK_COMPARE_OP_GREATER,
    VK_COMPARE_OP_NOT_EQUAL,
    VK_COMPARE_OP_GREATER_OR_EQUAL,
    VK_COMPARE_OP_ALWAYS
};
SDL_COMPILE_TIME_ASSERT(SDLToVK_CompareOp, SDL_arraysize(SDLToVK_CompareOp) == SDL_GPU_COMPAREOP_MAX_ENUM_VALUE);

static VkStencilOp SDLToVK_StencilOp[] = {
    VK_STENCIL_OP_KEEP, // INVALID
    VK_STENCIL_OP_KEEP,
    VK_STENCIL_OP_ZERO,
    VK_STENCIL_OP_REPLACE,
    VK_STENCIL_OP_INCREMENT_AND_CLAMP,
    VK_STENCIL_OP_DECREMENT_AND_CLAMP,
    VK_STENCIL_OP_INVERT,
    VK_STENCIL_OP_INCREMENT_AND_WRAP,
    VK_STENCIL_OP_DECREMENT_AND_WRAP
};
SDL_COMPILE_TIME_ASSERT(SDLToVK_StencilOp, SDL_arraysize(SDLToVK_StencilOp) == SDL_GPU_STENCILOP_MAX_ENUM_VALUE);

static VkAttachmentLoadOp SDLToVK_LoadOp[] = {
    VK_ATTACHMENT_LOAD_OP_LOAD,
    VK_ATTACHMENT_LOAD_OP_CLEAR,
    VK_ATTACHMENT_LOAD_OP_DONT_CARE
};

static VkAttachmentStoreOp SDLToVK_StoreOp[] = {
    VK_ATTACHMENT_STORE_OP_STORE,
    VK_ATTACHMENT_STORE_OP_DONT_CARE,
    VK_ATTACHMENT_STORE_OP_DONT_CARE,
    VK_ATTACHMENT_STORE_OP_STORE
};

static VkSampleCountFlagBits SDLToVK_SampleCount[] = {
    VK_SAMPLE_COUNT_1_BIT,
    VK_SAMPLE_COUNT_2_BIT,
    VK_SAMPLE_COUNT_4_BIT,
    VK_SAMPLE_COUNT_8_BIT
};

static VkVertexInputRate SDLToVK_VertexInputRate[] = {
    VK_VERTEX_INPUT_RATE_VERTEX,
    VK_VERTEX_INPUT_RATE_INSTANCE
};

static VkFilter SDLToVK_Filter[] = {
    VK_FILTER_NEAREST,
    VK_FILTER_LINEAR
};

static VkSamplerMipmapMode SDLToVK_SamplerMipmapMode[] = {
    VK_SAMPLER_MIPMAP_MODE_NEAREST,
    VK_SAMPLER_MIPMAP_MODE_LINEAR
};

static VkSamplerAddressMode SDLToVK_SamplerAddressMode[] = {
    VK_SAMPLER_ADDRESS_MODE_REPEAT,
    VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT,
    VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE
};

// Structures

typedef struct VulkanRenderer VulkanRenderer;
typedef struct VulkanCommandPool VulkanCommandPool;
typedef struct VulkanMemoryAllocation VulkanMemoryAllocation;
typedef struct VulkanBuffer VulkanBuffer;
typedef struct VulkanBufferContainer VulkanBufferContainer;
typedef struct VulkanUniformBuffer VulkanUniformBuffer;
typedef struct VulkanTexture VulkanTexture;
typedef struct VulkanTextureContainer VulkanTextureContainer;
typedef struct VulkanSampler VulkanSampler;

typedef struct VulkanCommandBufferTimingSlot
{
    VkQueryPool pool;
} VulkanCommandBufferTimingSlot;

typedef struct VulkanTimestampQueryPool
{
    TimestampQueryPoolCommonHeader header;
    VkQueryPool pool;
    SDL_AtomicInt referenceCount;
} VulkanTimestampQueryPool;

typedef struct VulkanResourceTable
{
    ResourceTableCommonHeader header;
    VkDescriptorPool descriptorPool;
    VkDescriptorSet descriptorSet;
    SDL_Mutex *lock;
    VulkanTexture **slotTextures;
    VulkanSampler **slotSamplers;
    VulkanBuffer **slotBuffers;
    SDL_AtomicInt hasPendingComputeSamplerBarrier;
    SDL_AtomicInt referenceCount;
} VulkanResourceTable;

typedef struct VulkanRetiredBindlessTexture
{
    VulkanTexture *texture;
    Uint64 retireSerial;
} VulkanRetiredBindlessTexture;

typedef struct VulkanRetiredBindlessSampler
{
    VulkanSampler *sampler;
    Uint64 retireSerial;
} VulkanRetiredBindlessSampler;

typedef struct VulkanRetiredBindlessBuffer
{
    VulkanBuffer *buffer;
    Uint64 retireSerial;
} VulkanRetiredBindlessBuffer;

typedef struct VulkanFenceHandle
{
    VkFence fence;
    SDL_AtomicInt referenceCount;
    VulkanCommandBufferTimingSlot *timingSlot;
    bool timingEnabled;
} VulkanFenceHandle;

// Memory Allocation

typedef struct VulkanMemoryFreeRegion
{
    VulkanMemoryAllocation *allocation;
    VkDeviceSize offset;
    VkDeviceSize size;
    Uint32 allocationIndex;
    Uint32 sortedIndex;
} VulkanMemoryFreeRegion;

typedef struct VulkanMemoryUsedRegion
{
    VulkanMemoryAllocation *allocation;
    VkDeviceSize offset;
    VkDeviceSize size;
    VkDeviceSize resourceOffset; // differs from offset based on alignment
    VkDeviceSize resourceSize;   // differs from size based on alignment
    VkDeviceSize alignment;
    Uint8 isBuffer;
    Uint32 pinCount;
    union
    {
        VulkanBuffer *vulkanBuffer;
        VulkanTexture *vulkanTexture;
    };
} VulkanMemoryUsedRegion;

typedef struct VulkanMemorySubAllocator
{
    Uint32 memoryTypeIndex;
    VulkanMemoryAllocation **allocations;
    Uint32 allocationCount;
    VulkanMemoryFreeRegion **sortedFreeRegions;
    Uint32 sortedFreeRegionCount;
    Uint32 sortedFreeRegionCapacity;
} VulkanMemorySubAllocator;

struct VulkanMemoryAllocation
{
    VulkanMemorySubAllocator *allocator;
    VkDeviceMemory memory;
    VkDeviceSize size;
    VulkanMemoryUsedRegion **usedRegions;
    Uint32 usedRegionCount;
    Uint32 usedRegionCapacity;
    VulkanMemoryFreeRegion **freeRegions;
    Uint32 freeRegionCount;
    Uint32 freeRegionCapacity;
    Uint8 availableForAllocation;
    VkDeviceSize freeSpace;
    VkDeviceSize usedSpace;
    Uint8 *mapPointer;
    bool isHostCoherent;
    Uint32 pinnedRegionCount; // Prevents defragmentation while persistent mapped or bindless resources are bound
    SDL_Mutex *memoryLock;
    SDL_AtomicInt referenceCount; // Used to avoid defrag races
};

typedef struct VulkanMemoryAllocator
{
    VulkanMemorySubAllocator subAllocators[VK_MAX_MEMORY_TYPES];
} VulkanMemoryAllocator;

// Memory structures

typedef enum VulkanBufferType
{
    VULKAN_BUFFER_TYPE_GPU,
    VULKAN_BUFFER_TYPE_UNIFORM,
    VULKAN_BUFFER_TYPE_TRANSFER,
    VULKAN_BUFFER_TYPE_PERSISTENT_MAP
} VulkanBufferType;

struct VulkanBuffer
{
    VulkanBufferContainer *container;
    Uint32 containerIndex;

    VkBuffer buffer;
    VulkanMemoryUsedRegion *usedRegion;

    // Needed for uniforms and defrag
    VulkanBufferType type;
    SDL_GPUBufferUsageFlags usage;
    VkDeviceSize size;

    SDL_AtomicInt referenceCount;
    SDL_AtomicInt resourceTableRefCount;
    bool transitioned;
    bool markedForDestroy; // so that defrag doesn't double-free
    VulkanUniformBuffer *uniformBufferForDefrag;
};

struct VulkanBufferContainer
{
    BufferCommonHeader header;

    VulkanBuffer *activeBuffer;

    VulkanBuffer **buffers;
    Uint32 bufferCapacity;
    Uint32 bufferCount;

    bool dedicated;
    char *debugName;
};

// Renderer Structure

typedef struct QueueFamilyIndices
{
    Uint32 graphicsFamily;
    Uint32 presentFamily;
    Uint32 computeFamily;
    Uint32 transferFamily;
} QueueFamilyIndices;

struct VulkanSampler
{
    VkSampler sampler;
    SDL_AtomicInt referenceCount;
    SDL_AtomicInt resourceTableRefCount;
};

typedef struct VulkanShader
{
    VkShaderModule shaderModule;
    char *entrypointName;
    SDL_GPUShaderStage stage;
    Uint32 numSamplers;
    Uint32 numReadonlyStorageTextures;
    Uint32 numReadonlyStorageBuffers;
    Uint32 numReadWriteStorageTextures;
    Uint32 numReadWriteStorageBuffers;
    Uint32 numUniformBuffers;
    bool usesResourceTable;
    SDL_AtomicInt referenceCount;
} VulkanShader;

/* Textures are made up of individual subresources.
 * This helps us barrier the resource efficiently.
 */
typedef struct VulkanTextureSubresource
{
    VulkanTexture *parent;
    Uint32 layer;
    Uint32 level;

    VkImageView *renderTargetViews; // One render target view per depth slice
    VkImageView computeWriteView;
    VkImageView depthStencilView;
} VulkanTextureSubresource;

typedef struct VulkanLayeredAttachmentView
{
    Uint32 mipLevel;
    Uint32 baseLayer;
    Uint32 layerCount;
    VkImageView view;
} VulkanLayeredAttachmentView;

struct VulkanTexture
{
    VulkanTextureContainer *container;
    Uint32 containerIndex;

    VulkanMemoryUsedRegion *usedRegion;

    VkImage image;
    VkImageView fullView; // used for samplers, storage reads, and foveation maps
    bool foveationMap;
    bool supportsFoveationOffset;
    bool subsampled;
    VkFormat imageFormat;
    VulkanLayeredAttachmentView *layeredAttachmentViews;
    Uint32 layeredAttachmentViewCount;
    Uint32 layeredAttachmentViewCapacity;
    VkComponentMapping swizzle;
    VkImageAspectFlags aspectFlags;
    Uint32 depth; // used for cleanup only

    // used to avoid indirection on barriers
    Uint32 levelCount;
    Uint32 layerCount;
    SDL_GPUTextureType type;

    // FIXME: It'd be nice if we didn't have to have this on the texture...
    SDL_GPUTextureUsageFlags usage; // used for defrag transitions only.

    Uint32 subresourceCount;
    VulkanTextureSubresource *subresources;
    VkImageView *computeWriteArrayViews; // per-mip 2D_ARRAY views for SDL_GPU_STORAGE_TEXTURE_ALL_LAYERS

    bool markedForDestroy; // so that defrag doesn't double-free
    bool externallyManaged; // true for XR swapchain images
    VkPipelineStageFlags samplerSrcStages;
    bool samplerMissingCompute;
    SDL_AtomicInt referenceCount;
    SDL_AtomicInt resourceTableRefCount;
};

struct VulkanTextureContainer
{
    TextureCommonHeader header;

    VulkanTexture *activeTexture;

    Uint32 textureCapacity;
    VulkanTexture **textures;

    char *debugName;
    bool canBeCycled;
    bool externallyManaged; // true for XR swapchain images
    bool usedAsVertexSampler;
    VulkanTextureContainer *xrFoveationTexture; // runtime-managed FDM texture for XR_FB_foveation_vulkan
};

typedef Uint32 VulkanBufferUsageModeFlags;

#define VULKAN_BUFFER_USAGE_MODE_COPY_SOURCE                    (1u << 0)
#define VULKAN_BUFFER_USAGE_MODE_COPY_DESTINATION               (1u << 1)
#define VULKAN_BUFFER_USAGE_MODE_VERTEX_READ                    (1u << 2)
#define VULKAN_BUFFER_USAGE_MODE_INDEX_READ                     (1u << 3)
#define VULKAN_BUFFER_USAGE_MODE_INDIRECT                       (1u << 4)
#define VULKAN_BUFFER_USAGE_MODE_GRAPHICS_STORAGE_READ          (1u << 5)
#define VULKAN_BUFFER_USAGE_MODE_GRAPHICS_STORAGE_READ_WRITE    (1u << 6)
#define VULKAN_BUFFER_USAGE_MODE_COMPUTE_STORAGE_READ           (1u << 7)
#define VULKAN_BUFFER_USAGE_MODE_COMPUTE_STORAGE_READ_WRITE     (1u << 8)

typedef enum VulkanTextureUsageMode
{
    VULKAN_TEXTURE_USAGE_MODE_UNINITIALIZED,
    VULKAN_TEXTURE_USAGE_MODE_COPY_SOURCE,
    VULKAN_TEXTURE_USAGE_MODE_COPY_DESTINATION,
    VULKAN_TEXTURE_USAGE_MODE_SAMPLER,
    VULKAN_TEXTURE_USAGE_MODE_FOVEATION_MAP,
    VULKAN_TEXTURE_USAGE_MODE_GRAPHICS_STORAGE_READ,
    VULKAN_TEXTURE_USAGE_MODE_GRAPHICS_STORAGE_READ_WRITE,
    VULKAN_TEXTURE_USAGE_MODE_COMPUTE_STORAGE_READ,
    VULKAN_TEXTURE_USAGE_MODE_COMPUTE_STORAGE_READ_WRITE,
    VULKAN_TEXTURE_USAGE_MODE_COLOR_ATTACHMENT,
    VULKAN_TEXTURE_USAGE_MODE_DEPTH_STENCIL_ATTACHMENT,
    VULKAN_TEXTURE_USAGE_MODE_PRESENT
} VulkanTextureUsageMode;

typedef enum VulkanUniformBufferStage
{
    VULKAN_UNIFORM_BUFFER_STAGE_VERTEX,
    VULKAN_UNIFORM_BUFFER_STAGE_FRAGMENT,
    VULKAN_UNIFORM_BUFFER_STAGE_COMPUTE
} VulkanUniformBufferStage;

typedef struct VulkanFramebuffer
{
    VkFramebuffer framebuffer;
    SDL_AtomicInt referenceCount;
} VulkanFramebuffer;

typedef struct WindowData
{
    SDL_Window *window;
    VulkanRenderer *renderer;
    int refcount;
    SDL_GPUSwapchainComposition swapchainComposition;
    SDL_GPUPresentMode presentMode;
    SDL_GPUSwapchainTransform swapchainTransform;
    bool allowPreTransform;
    bool preTransformMatchedSurface;
    bool needsSwapchainRecreate;
    bool needsSurfaceRecreate;
    Uint32 swapchainCreateWidth;
    Uint32 swapchainCreateHeight;

    // Window surface
    VkSurfaceKHR surface;

    // Swapchain for window surface
    VkSwapchainKHR swapchain;
    VkFormat format;
    VkColorSpaceKHR colorSpace;
    VkComponentMapping swapchainSwizzle;
    bool usingFallbackFormat;

    // Swapchain images
    VulkanTextureContainer *textureContainers; // use containers so that swapchain textures can use the same API as other textures
    Uint32 imageCount;
    Uint32 width;
    Uint32 height;

    // Synchronization primitives
    VkSemaphore imageAvailableSemaphore[MAX_FRAMES_IN_FLIGHT];
    VkSemaphore *renderFinishedSemaphore;
    SDL_GPUFence *inFlightFences[MAX_FRAMES_IN_FLIGHT];

    Uint32 frameCounter;
} WindowData;

typedef struct SwapchainSupportDetails
{
    VkSurfaceCapabilitiesKHR capabilities;
    VkSurfaceFormatKHR *formats;
    Uint32 formatsLength;
    VkPresentModeKHR *presentModes;
    Uint32 presentModesLength;
} SwapchainSupportDetails;

typedef struct VulkanPresentData
{
    WindowData *windowData;
    Uint32 swapchainImageIndex;
} VulkanPresentData;

struct VulkanUniformBuffer
{
    VulkanBuffer *buffer;
    Uint32 drawOffset;
    Uint32 writeOffset;
};

typedef struct VulkanDescriptorInfo
{
    VkDescriptorType descriptorType;
    VkShaderStageFlagBits stageFlag;
} VulkanDescriptorInfo;

typedef struct DescriptorSetPool
{
    // It's a pool... of pools!!!
    Uint32 poolCount;
    VkDescriptorPool *descriptorPools;

    // We'll just manage the descriptor sets ourselves instead of freeing the sets
    VkDescriptorSet *descriptorSets;
    Uint32 descriptorSetCount;
    Uint32 descriptorSetIndex;
} DescriptorSetPool;

// A command buffer acquires a cache at command buffer acquisition time
typedef struct DescriptorSetCache
{
    // Pools are indexed by DescriptorSetLayoutID which increases monotonically
    // There's only a certain number of maximum layouts possible since we de-duplicate them.
    DescriptorSetPool *pools;
    Uint32 poolCount;
} DescriptorSetCache;

typedef struct DescriptorSetLayoutHashTableKey
{
    VkShaderStageFlagBits shaderStage;
    // Category 1: read resources
    Uint32 samplerCount;
    Uint32 storageBufferCount;
    Uint32 storageTextureCount;
    Uint32 accelerationStructureCount;
    Uint32 subsampledSamplerMask;
    Uint32 subsampledNearestMask;
    Uint32 subsampledCoarseMask;
    // Category 2: write resources
    Uint32 writeStorageBufferCount;
    Uint32 writeStorageTextureCount;
    // Category 3: uniform buffers
    Uint32 uniformBufferCount;
} DescriptorSetLayoutHashTableKey;

typedef uint32_t DescriptorSetLayoutID;

typedef struct DescriptorSetLayout
{
    DescriptorSetLayoutID ID;
    VkDescriptorSetLayout descriptorSetLayout;

    // Category 1: read resources
    Uint32 samplerCount;
    Uint32 storageBufferCount;
    Uint32 storageTextureCount;
    Uint32 accelerationStructureCount;
    // Category 2: write resources
    Uint32 writeStorageBufferCount;
    Uint32 writeStorageTextureCount;
    // Category 3: uniform buffers
    Uint32 uniformBufferCount;
} DescriptorSetLayout;

typedef struct GraphicsPipelineResourceLayoutHashTableKey
{
    Uint32 vertexSamplerCount;
    Uint32 vertexStorageTextureCount;
    Uint32 vertexStorageBufferCount;
    Uint32 vertexWriteStorageTextureCount;
    Uint32 vertexWriteStorageBufferCount;
    Uint32 vertexUniformBufferCount;

    Uint32 fragmentSamplerCount;
    Uint32 fragmentStorageTextureCount;
    Uint32 fragmentStorageBufferCount;
    Uint32 fragmentWriteStorageTextureCount;
    Uint32 fragmentWriteStorageBufferCount;
    Uint32 fragmentUniformBufferCount;
    Uint32 fragmentSubsampledSamplerMask;
    Uint32 fragmentSubsampledNearestMask;
    Uint32 fragmentSubsampledCoarseMask;
    bool usesResourceTable;
} GraphicsPipelineResourceLayoutHashTableKey;

typedef struct VulkanGraphicsPipelineResourceLayout
{
    VkPipelineLayout pipelineLayout;

    /*
     * Descriptor set layout is as follows:
     * 0: vertex resources
     * 1: vertex uniform buffers
     * 2: fragment resources
     * 3: fragment uniform buffers
     * 4: optional bindless resource table
     */
    DescriptorSetLayout *descriptorSetLayouts[4];
    bool usesResourceTable;

    Uint32 numVertexSamplers;
    Uint32 numReadonlyVertexStorageTextures;
    Uint32 numReadonlyVertexStorageBuffers;
    Uint32 numReadWriteVertexStorageTextures;
    Uint32 numReadWriteVertexStorageBuffers;
    Uint32 numVertexUniformBuffers;

    Uint32 numFragmentSamplers;
    Uint32 numReadonlyFragmentStorageTextures;
    Uint32 numReadonlyFragmentStorageBuffers;
    Uint32 numReadWriteFragmentStorageTextures;
    Uint32 numReadWriteFragmentStorageBuffers;
    Uint32 numFragmentUniformBuffers;
} VulkanGraphicsPipelineResourceLayout;

typedef struct VulkanGraphicsPipeline
{
    GraphicsPipelineCommonHeader header;

    VkPipeline pipeline;
    SDL_GPUPrimitiveType primitiveType;

    VulkanGraphicsPipelineResourceLayout *resourceLayout;

    VulkanShader *vertexShader;
    VulkanShader *fragmentShader;

    SDL_AtomicInt referenceCount;
} VulkanGraphicsPipeline;

typedef struct ComputePipelineResourceLayoutHashTableKey
{
    Uint32 samplerCount;
    Uint32 readonlyStorageTextureCount;
    Uint32 readonlyStorageBufferCount;
    Uint32 accelerationStructureCount;
    Uint32 readWriteStorageTextureCount;
    Uint32 readWriteStorageBufferCount;
    Uint32 uniformBufferCount;
    Uint32 subsampledSamplerMask;
    Uint32 subsampledNearestMask;
    Uint32 subsampledCoarseMask;
    bool usesResourceTable;
} ComputePipelineResourceLayoutHashTableKey;

typedef struct VulkanComputePipelineResourceLayout
{
    VkPipelineLayout pipelineLayout;

    /*
     * Descriptor set layout is as follows:
     * 0: samplers, then read-only textures, then read-only buffers, then acceleration structures
     * 1: write-only textures, then write-only buffers
     * 2: uniform buffers
     * 3: empty padding set (when usesResourceTable)
     * 4: optional bindless resource table
     */
    DescriptorSetLayout *descriptorSetLayouts[3];
    bool usesResourceTable;

    Uint32 numSamplers;
    Uint32 numReadonlyStorageTextures;
    Uint32 numReadonlyStorageBuffers;
    Uint32 numAccelerationStructures;
    Uint32 numReadWriteStorageTextures;
    Uint32 numReadWriteStorageBuffers;
    Uint32 numUniformBuffers;
} VulkanComputePipelineResourceLayout;

typedef struct VulkanAccelerationStructure
{
    AccelerationStructureCommonHeader header;
    VkAccelerationStructureKHR handle;
    VulkanBuffer *backingBuffer;
    VkDeviceAddress deviceAddress;
    SDL_AtomicInt referenceCount;
} VulkanAccelerationStructure;

typedef struct VulkanComputePipeline
{
    ComputePipelineCommonHeader header;

    VkShaderModule shaderModule;
    VkPipeline pipeline;
    VulkanComputePipelineResourceLayout *resourceLayout;
    SDL_AtomicInt referenceCount;
} VulkanComputePipeline;

typedef struct RenderPassColorTargetDescription
{
    VkFormat format;
    SDL_GPULoadOp loadOp;
    SDL_GPUStoreOp storeOp;
} RenderPassColorTargetDescription;

typedef struct RenderPassDepthStencilTargetDescription
{
    VkFormat format;
    SDL_GPULoadOp loadOp;
    SDL_GPUStoreOp storeOp;
    SDL_GPULoadOp stencilLoadOp;
    SDL_GPUStoreOp stencilStoreOp;
} RenderPassDepthStencilTargetDescription;

typedef struct CommandPoolHashTableKey
{
    SDL_ThreadID threadID;
} CommandPoolHashTableKey;

typedef struct RenderPassHashTableKey
{
    RenderPassColorTargetDescription colorTargetDescriptions[MAX_COLOR_TARGET_BINDINGS];
    Uint32 numColorTargets;
    VkFormat resolveTargetFormats[MAX_COLOR_TARGET_BINDINGS];
    Uint32 numResolveTargets;
    RenderPassDepthStencilTargetDescription depthStencilTargetDescription;
    VkSampleCountFlagBits sampleCount;
    Uint32 viewMask;
    bool foveated;
} RenderPassHashTableKey;

typedef struct VulkanRenderPassHashTableValue
{
    VkRenderPass handle;
} VulkanRenderPassHashTableValue;

typedef struct FramebufferHashTableKey
{
    VkImageView colorAttachmentViews[MAX_COLOR_TARGET_BINDINGS];
    Uint32 numColorTargets;
    VkImageView resolveAttachmentViews[MAX_COLOR_TARGET_BINDINGS];
    Uint32 numResolveAttachments;
    VkImageView depthStencilAttachmentView;
    VkImageView foveationView;
    Uint32 width;
    Uint32 height;
} FramebufferHashTableKey;

// Command structures

typedef struct VulkanFencePool
{
    SDL_Mutex *lock;

    VulkanFenceHandle **availableFences;
    Uint32 availableFenceCount;
    Uint32 availableFenceCapacity;

    VulkanCommandBufferTimingSlot **availableTimingSlots;
    Uint32 availableTimingSlotCount;
    Uint32 availableTimingSlotCapacity;
} VulkanFencePool;

typedef struct VulkanCommandBuffer
{
    CommandBufferCommonHeader common;
    VulkanRenderer *renderer;

    VkCommandBuffer commandBuffer;
    VulkanCommandPool *commandPool;
    VulkanCommandBufferTimingSlot *timingSlot;
    bool timingEnabled;
    VulkanTimestampQueryPool *pendingTimestampPool;
    Uint32 pendingTimestampBegin;
    Uint32 pendingTimestampEnd;
    VulkanTimestampQueryPool *activePassTimestampPool;
    Uint32 activePassTimestampEnd;

    VulkanPresentData *presentDatas;
    Uint32 presentDataCount;
    Uint32 presentDataCapacity;

    VkSemaphore *waitSemaphores;
    Uint32 waitSemaphoreCount;
    Uint32 waitSemaphoreCapacity;

    VkSemaphore *signalSemaphores;
    Uint32 signalSemaphoreCount;
    Uint32 signalSemaphoreCapacity;

    VulkanComputePipeline *currentComputePipeline;
    VulkanGraphicsPipeline *currentGraphicsPipeline;
    Uint32 renderPassViewMask;
    Uint32 renderPassLayerCount;
    Uint32 activeViewportCount;
    bool renderPassStarted;
    bool renderPassUsesRenderPass2;
    VulkanTexture *foveationMap;
    VkOffset2D foveationOffsets[32];
    Uint32 foveationOffsetCount;

    // Keep track of resources transitioned away from their default state to barrier them on pass end

    VulkanTextureSubresource *colorAttachmentSubresources[MAX_COLOR_TARGET_BINDINGS];
    Uint32 colorAttachmentSubresourceCount;
    VulkanTextureSubresource *resolveAttachmentSubresources[MAX_COLOR_TARGET_BINDINGS];
    Uint32 resolveAttachmentSubresourceCount;

    VulkanTextureSubresource *depthStencilAttachmentSubresource; // may be NULL

    // Dynamic state

    VkViewport currentViewports[MAX_VIEWPORT_COUNT];
    VkRect2D currentScissors[MAX_VIEWPORT_COUNT];
    float blendConstants[4];
    Uint8 stencilRef;

    // Resource bind state

    DescriptorSetCache *descriptorSetCache; // acquired when command buffer is acquired

    bool needNewVertexResourceDescriptorSet;
    bool needNewVertexUniformDescriptorSet;
    bool needNewVertexUniformOffsets;
    bool needNewFragmentResourceDescriptorSet;
    bool needNewFragmentUniformDescriptorSet;
    bool needNewFragmentUniformOffsets;

    bool needNewComputeReadOnlyDescriptorSet;
    bool needNewComputeReadWriteDescriptorSet;
    bool needNewComputeUniformDescriptorSet;
    bool needNewComputeUniformOffsets;

    VkDescriptorSet vertexResourceDescriptorSet;
    VkDescriptorSet vertexUniformDescriptorSet;
    VkDescriptorSet fragmentResourceDescriptorSet;
    VkDescriptorSet fragmentUniformDescriptorSet;

    VkDescriptorSet computeReadOnlyDescriptorSet;
    VkDescriptorSet computeReadWriteDescriptorSet;
    VkDescriptorSet computeUniformDescriptorSet;

    VkBuffer vertexBuffers[MAX_VERTEX_BUFFERS];
    VkDeviceSize vertexBufferOffsets[MAX_VERTEX_BUFFERS];
    Uint32 vertexBufferCount;
    bool needVertexBufferBind;

    VkImageView vertexSamplerTextureViewBindings[MAX_TEXTURE_SAMPLERS_PER_STAGE];
    VkSampler vertexSamplerBindings[MAX_TEXTURE_SAMPLERS_PER_STAGE];
    VkImageView readWriteVertexStorageTextureViewBindings[MAX_STORAGE_TEXTURES_PER_STAGE];
    VkBuffer readWriteVertexStorageBufferBindings[MAX_STORAGE_BUFFERS_PER_STAGE];
    VkImageView readOnlyVertexStorageTextureViewBindings[MAX_STORAGE_TEXTURES_PER_STAGE];
    VkBuffer readOnlyVertexStorageBufferBindings[MAX_STORAGE_BUFFERS_PER_STAGE];

    VulkanTextureSubresource *readWriteVertexStorageTextureSubresources[MAX_STORAGE_WRITE_TEXTURES];
    Uint32 readWriteVertexStorageTextureSubresourceCount;
    VulkanBuffer *readWriteVertexStorageBuffers[MAX_STORAGE_WRITE_BUFFERS];
    Uint32 readWriteVertexStorageBufferCount;

    VkImageView fragmentSamplerTextureViewBindings[MAX_TEXTURE_SAMPLERS_PER_STAGE];
    VkSampler fragmentSamplerBindings[MAX_TEXTURE_SAMPLERS_PER_STAGE];
    VkImageView readWriteFragmentStorageTextureViewBindings[MAX_STORAGE_TEXTURES_PER_STAGE];
    VkBuffer readWriteFragmentStorageBufferBindings[MAX_STORAGE_BUFFERS_PER_STAGE];
    VkImageView readOnlyFragmentStorageTextureViewBindings[MAX_STORAGE_TEXTURES_PER_STAGE];
    VkBuffer readOnlyFragmentStorageBufferBindings[MAX_STORAGE_BUFFERS_PER_STAGE];

    VulkanTextureSubresource *readWriteFragmentStorageTextureSubresources[MAX_STORAGE_WRITE_TEXTURES];
    Uint32 readWriteFragmentStorageTextureSubresourceCount;
    VulkanBuffer *readWriteFragmentStorageBuffers[MAX_STORAGE_WRITE_BUFFERS];
    Uint32 readWriteFragmentStorageBufferCount;

    VkImageView computeSamplerTextureViewBindings[MAX_TEXTURE_SAMPLERS_PER_STAGE];
    VkSampler computeSamplerBindings[MAX_TEXTURE_SAMPLERS_PER_STAGE];
    VkImageView readOnlyComputeStorageTextureViewBindings[MAX_STORAGE_TEXTURES_PER_STAGE];
    VkBuffer readOnlyComputeStorageBufferBindings[MAX_STORAGE_BUFFERS_PER_STAGE];
    VkAccelerationStructureKHR computeAccelerationStructureBindings[MAX_COMPUTE_ACCELERATION_STRUCTURES];

    // Track these separately because barriers can happen mid compute pass
    VulkanTexture *readOnlyComputeStorageTextures[MAX_STORAGE_TEXTURES_PER_STAGE];
    VulkanBuffer *readOnlyComputeStorageBuffers[MAX_STORAGE_BUFFERS_PER_STAGE];

    VkImageView readWriteComputeStorageTextureViewBindings[MAX_STORAGE_WRITE_TEXTURES];
    VkBuffer readWriteComputeStorageBufferBindings[MAX_STORAGE_WRITE_BUFFERS];

    // Track these separately because they are barriered when the compute pass begins
    VulkanTextureSubresource *readWriteComputeStorageTextureSubresources[MAX_STORAGE_WRITE_TEXTURES];
    Uint32 readWriteComputeStorageTextureLayerCounts[MAX_STORAGE_WRITE_TEXTURES];
    Uint32 readWriteComputeStorageTextureSubresourceCount;
    VulkanBuffer *readWriteComputeStorageBuffers[MAX_STORAGE_WRITE_BUFFERS];

    // Uniform buffers

    VulkanUniformBuffer *vertexUniformBuffers[MAX_UNIFORM_BUFFERS_PER_STAGE];
    VulkanUniformBuffer *fragmentUniformBuffers[MAX_UNIFORM_BUFFERS_PER_STAGE];
    VulkanUniformBuffer *computeUniformBuffers[MAX_UNIFORM_BUFFERS_PER_STAGE];

    // Track used resources

    VulkanBuffer **usedBuffers;
    Sint32 usedBufferCount;
    Sint32 usedBufferCapacity;

    VulkanBuffer **buffersUsedInPendingTransfers;
    Sint32 buffersUsedInPendingTransfersCount;
    Sint32 buffersUsedInPendingTransfersCapacity;

    VulkanTexture **usedTextures;
    Sint32 usedTextureCount;
    Sint32 usedTextureCapacity;

    VulkanTexture **texturesUsedInPendingTransfers;
    Sint32 texturesUsedInPendingTransfersCount;
    Sint32 texturesUsedInPendingTransfersCapacity;

    VulkanSampler **usedSamplers;
    Sint32 usedSamplerCount;
    Sint32 usedSamplerCapacity;

    VulkanTimestampQueryPool **usedTimestampQueryPools;
    Sint32 usedTimestampQueryPoolCount;
    Sint32 usedTimestampQueryPoolCapacity;

    VulkanResourceTable **usedResourceTables;
    Sint32 usedResourceTableCount;
    Sint32 usedResourceTableCapacity;

    VulkanResourceTable *boundRenderResourceTable;
    VulkanResourceTable *boundComputeResourceTable;
    VulkanResourceTable *activeRenderResourceTable;
    VkPipelineLayout activeRenderResourceTableLayout;
    VulkanResourceTable *activeComputeResourceTable;
    VkPipelineLayout activeComputeResourceTableLayout;
    bool needBindRenderResourceTable;
    bool needBindComputeResourceTable;

    VulkanAccelerationStructure **usedAccelerationStructures;
    Sint32 usedAccelerationStructureCount;
    Sint32 usedAccelerationStructureCapacity;

    VulkanBuffer **transientRTStagingBuffers;
    Sint32 transientRTStagingBufferCount;
    Sint32 transientRTStagingBufferCapacity;

    VkQueryPool *asCompactionQueryPools;
    Uint32 *asCompactionQueryPoolCapacities;
    Uint32 asCompactionQueryPoolCount;
    Uint32 asCompactionQueryPoolCapacity;
    Uint32 asCompactionActivePoolIndex;
    Uint32 asCompactionNextQueryIndex;

    bool asPassHasPendingWrite;
    struct {
        VkBuffer buffer;
        Uint64 offset;
        Uint64 size;
    } asPassScratchRanges[64];
    Uint32 asPassScratchRangeCount;
    VulkanAccelerationStructure *asPassWrittenBlases[64];
    Uint32 asPassWrittenBlasCount;

    VulkanGraphicsPipeline **usedGraphicsPipelines;
    Sint32 usedGraphicsPipelineCount;
    Sint32 usedGraphicsPipelineCapacity;

    VulkanComputePipeline **usedComputePipelines;
    Sint32 usedComputePipelineCount;
    Sint32 usedComputePipelineCapacity;

    VulkanFramebuffer **usedFramebuffers;
    Sint32 usedFramebufferCount;
    Sint32 usedFramebufferCapacity;

    VulkanUniformBuffer **usedUniformBuffers;
    Sint32 usedUniformBufferCount;
    Sint32 usedUniformBufferCapacity;

    VulkanFenceHandle *inFlightFence;
    Uint64 commandBufferSerial;

    bool swapchainRequested;
    bool isDefrag; // Whether this CB was created for defragging

    VkQueryPool occlusionQueryPool; // FIXME: these should be pooled and acquired on demand
    SDL_GPUBuffer *occlusionBuffer; // optionally set by BeginRenderPass
    Uint32 occlusionQueryOffsets[MAX_OCCLUSION_QUERIES_PER_PASS];
    Uint32 occlusionQueryCount;

    VkQueryPool timestampQueryPool; // FIXME: these should be pooled and acquired on demand
    SDL_GPUBuffer *timestampBuffer; // optionally set by BeginRenderPass
    Uint32 passStartTimestampOffset;
    Uint32 passEndTimestampOffset;
} VulkanCommandBuffer;

struct VulkanCommandPool
{
    SDL_ThreadID threadID;
    VkCommandPool commandPool;

    VulkanCommandBuffer **inactiveCommandBuffers;
    Uint32 inactiveCommandBufferCapacity;
    Uint32 inactiveCommandBufferCount;
};

// Feature Checks

typedef struct VulkanFeatures
{
    Uint32 desiredApiVersion;
    bool requestFoveation;
    bool requestBindless;
    bool requestRayTracing;
    VkPhysicalDeviceFeatures desiredVulkan10DeviceFeatures;
    VkPhysicalDeviceVulkan11Features desiredVulkan11DeviceFeatures;
    VkPhysicalDeviceVulkan12Features desiredVulkan12DeviceFeatures;
    VkPhysicalDeviceVulkan13Features desiredVulkan13DeviceFeatures;

    bool usesCustomVulkanOptions;

    Uint32 additionalDeviceExtensionCount;
    const char **additionalDeviceExtensionNames;
    Uint32 additionalInstanceExtensionCount;
    const char **additionalInstanceExtensionNames;
} VulkanFeatures;

// Context

#ifndef SDL_VULKAN_FOVEATION_STATE_DEFINED
#define SDL_VULKAN_FOVEATION_STATE_DEFINED
typedef struct VulkanFoveationState
{
    SDL_GPUFoveationCapabilities caps;
    bool supportsDynamic;
    bool supportsDeferred;
    bool supportsNonSubsampledImages;
    bool usesExtOffsetExtension;
    Uint32 maxTileWidth;
    Uint32 maxTileHeight;
    Uint32 maxSubsampledArrayLayers;
    Uint32 maxSubsampledSamplers;
} VulkanFoveationState;
#endif

struct VulkanRenderer
{
    VkInstance instance;
    VkPhysicalDevice physicalDevice;
    VkPhysicalDeviceProperties2KHR physicalDeviceProperties;
    VkPhysicalDeviceDriverPropertiesKHR physicalDeviceDriverProperties;
    VkDevice logicalDevice;
    Uint8 integratedMemoryNotification;
    Uint8 outOfDeviceLocalMemoryWarning;
    Uint8 outofBARMemoryWarning;
    Uint8 fillModeOnlyWarning;

    // OpenXR
    Uint32 minimumVkVersion;
    Uint32 instanceApiVersion;
    bool xrAllowsVulkan12;
#ifdef HAVE_GPU_OPENXR
    XrInstance xrInstance; // a non-null instance also states this vk device was created by OpenXR
    XrSystemId xrSystemId;
    XrInstancePfns *xr;
#endif

    bool debugMode;
    bool preferLowPower;
    bool requireHardwareAcceleration;
    SDL_PropertiesID props;
    Uint32 allowedFramesInFlight;

    VulkanExtensions supports;
    bool supportsDebugUtils;
    bool supportsColorspace;
    bool supportsPhysicalDeviceProperties2;
    bool supportsFillModeNonSolid;
    bool supportsMultiViewport;
    Uint32 maxViewports;
    bool supportsMultiDrawIndirect;
    bool supportsDrawIndirectCount;
    PFN_vkCmdDrawIndirectCount drawIndirectCount;
    PFN_vkCmdDrawIndexedIndirectCount drawIndexedIndirectCount;
    bool supportsCommandBufferTiming;
    Uint32 timestampValidBits;
    Uint64 timestampMask;
    float timestampPeriodNs;
    Uint32 maxMultiviewViews;
    bool supportsMultiview;
    bool supportsMultiviewMSAA;
    VulkanFoveationState foveationState;
    VkSampler subsampledSamplers[4]; // Immutable subsampled samplers: bit0=coarse, bit1=nearest
    AF_GpuFoveation foveation;
    PFN_vkCreateRenderPass2 createFoveatedRenderPass2;
    PFN_vkCmdBeginRenderPass2 cmdBeginRenderPass2;
    PFN_vkCmdEndRenderPass2 cmdEndRenderPass2;

    VulkanMemoryAllocator *memoryAllocator;
    VkPhysicalDeviceMemoryProperties memoryProperties;
    bool checkEmptyAllocations;

    WindowData **claimedWindows;
    Uint32 claimedWindowCount;
    Uint32 claimedWindowCapacity;

    Uint32 queueFamilyIndex;
    VkQueue unifiedQueue;
    VkPipelineCache pipelineCache;

    VulkanCommandBuffer **submittedCommandBuffers;
    Uint32 submittedCommandBufferCount;
    Uint32 submittedCommandBufferCapacity;

    VulkanCommandBuffer **activeCommandBuffers;
    Uint32 activeCommandBufferCount;
    Uint32 activeCommandBufferCapacity;
    Uint64 nextCommandBufferSerial;

    VulkanFencePool fencePool;

    SDL_HashTable *commandPoolHashTable;
    SDL_HashTable *renderPassHashTable;
    SDL_HashTable *framebufferHashTable;
    SDL_HashTable *graphicsPipelineResourceLayoutHashTable;
    SDL_HashTable *computePipelineResourceLayoutHashTable;
    SDL_HashTable *descriptorSetLayoutHashTable;

    VulkanUniformBuffer **uniformBufferPool;
    Uint32 uniformBufferPoolCount;
    Uint32 uniformBufferPoolCapacity;

    VulkanBuffer **rtStagingBufferPool;
    Uint32 rtStagingBufferPoolCount;
    Uint32 rtStagingBufferPoolCapacity;

    DescriptorSetCache **descriptorSetCachePool;
    Uint32 descriptorSetCachePoolCount;
    Uint32 descriptorSetCachePoolCapacity;

    SDL_AtomicInt layoutResourceID;

    Uint32 minUBOAlignment;

    // Deferred resource destruction

    VulkanTexture **texturesToDestroy;
    Uint32 texturesToDestroyCount;
    Uint32 texturesToDestroyCapacity;

    VulkanBuffer **buffersToDestroy;
    Uint32 buffersToDestroyCount;
    Uint32 buffersToDestroyCapacity;

    VulkanSampler **samplersToDestroy;
    Uint32 samplersToDestroyCount;
    Uint32 samplersToDestroyCapacity;

    VulkanTimestampQueryPool **timestampQueryPoolsToDestroy;
    Uint32 timestampQueryPoolsToDestroyCount;
    Uint32 timestampQueryPoolsToDestroyCapacity;

    VulkanResourceTable **resourceTablesToDestroy;
    Uint32 resourceTablesToDestroyCount;
    Uint32 resourceTablesToDestroyCapacity;

    VulkanRetiredBindlessTexture *retiredBindlessTextures;
    Uint32 retiredBindlessTextureCount;
    Uint32 retiredBindlessTextureCapacity;

    VulkanRetiredBindlessSampler *retiredBindlessSamplers;
    Uint32 retiredBindlessSamplerCount;
    Uint32 retiredBindlessSamplerCapacity;

    VulkanRetiredBindlessBuffer *retiredBindlessBuffers;
    Uint32 retiredBindlessBufferCount;
    Uint32 retiredBindlessBufferCapacity;

    bool supportsBindless;
    bool supportsBindlessVariableCount;
    Uint32 bindlessMaxTextures;
    Uint32 bindlessMaxSamplers;
    Uint32 bindlessMaxBuffers;
    Uint32 bindlessLayoutTextures;
    Uint32 bindlessLayoutSamplers;
    Uint32 bindlessLayoutBuffers;
    VkDescriptorSetLayout bindlessDescriptorSetLayout;

    bool supportsRayTracing;
    bool supportsRayTracingCompaction;
    bool supportsBufferDeviceAddress;
    Uint32 rtScratchAlignment;
    PFN_vkGetBufferDeviceAddress vkGetBufferDeviceAddress;
    PFN_vkGetAccelerationStructureBuildSizesKHR vkGetAccelerationStructureBuildSizesKHR;
    PFN_vkCreateAccelerationStructureKHR vkCreateAccelerationStructureKHR;
    PFN_vkDestroyAccelerationStructureKHR vkDestroyAccelerationStructureKHR;
    PFN_vkGetAccelerationStructureDeviceAddressKHR vkGetAccelerationStructureDeviceAddressKHR;
    PFN_vkCmdBuildAccelerationStructuresKHR vkCmdBuildAccelerationStructuresKHR;
    PFN_vkCmdCopyAccelerationStructureKHR vkCmdCopyAccelerationStructureKHR;
    PFN_vkCmdWriteAccelerationStructuresPropertiesKHR vkCmdWriteAccelerationStructuresPropertiesKHR;

    VulkanAccelerationStructure **accelerationStructuresToDestroy;
    Uint32 accelerationStructuresToDestroyCount;
    Uint32 accelerationStructuresToDestroyCapacity;

    VulkanGraphicsPipeline **graphicsPipelinesToDestroy;
    Uint32 graphicsPipelinesToDestroyCount;
    Uint32 graphicsPipelinesToDestroyCapacity;

    VulkanComputePipeline **computePipelinesToDestroy;
    Uint32 computePipelinesToDestroyCount;
    Uint32 computePipelinesToDestroyCapacity;

    VulkanShader **shadersToDestroy;
    Uint32 shadersToDestroyCount;
    Uint32 shadersToDestroyCapacity;

    VulkanFramebuffer **framebuffersToDestroy;
    Uint32 framebuffersToDestroyCount;
    Uint32 framebuffersToDestroyCapacity;

    SDL_Mutex *allocatorLock;
    SDL_Mutex *disposeLock;
    SDL_Mutex *submitLock;
    SDL_Mutex *acquireCommandBufferLock;
    SDL_Mutex *acquireUniformBufferLock;
    SDL_Mutex *rtStagingBufferPoolLock;
    SDL_Mutex *renderPassFetchLock;
    SDL_Mutex *framebufferFetchLock;
    SDL_Mutex *graphicsPipelineLayoutFetchLock;
    SDL_Mutex *computePipelineLayoutFetchLock;
    SDL_Mutex *descriptorSetLayoutFetchLock;
    SDL_Mutex *windowLock;

    Uint8 defragInProgress;

    VulkanMemoryAllocation **allocationsToDefrag;
    Uint32 allocationsToDefragCount;
    Uint32 allocationsToDefragCapacity;

#define VULKAN_INSTANCE_FUNCTION(func) \
    PFN_##func func;
#define VULKAN_DEVICE_FUNCTION(func) \
    PFN_##func func;
#include "SDL_gpu_vulkan_vkfuncs.h"
};

// Forward declarations

static bool VULKAN_INTERNAL_DefragmentMemory(VulkanRenderer *renderer, VulkanCommandBuffer *commandBuffer);
static bool VULKAN_INTERNAL_BeginCommandBuffer(VulkanRenderer *renderer, VulkanCommandBuffer *commandBuffer);
static void VULKAN_INTERNAL_DrainRetiredBindlessResources(VulkanRenderer *renderer, bool forceAll);
static void VULKAN_INTERNAL_PerformPendingDestroys(VulkanRenderer *renderer);
static void VULKAN_ReleaseTexture(SDL_GPURenderer *driverData, SDL_GPUTexture *texture);
static void VULKAN_ReleaseWindow(SDL_GPURenderer *driverData, SDL_Window *window);
static bool VULKAN_Wait(SDL_GPURenderer *driverData);
static bool VULKAN_WaitForFences(SDL_GPURenderer *driverData, bool waitAll, SDL_GPUFence *const *fences, Uint32 numFences);
static bool VULKAN_Submit(SDL_GPUCommandBuffer *commandBuffer);
static SDL_GPUCommandBuffer *VULKAN_AcquireCommandBuffer(SDL_GPURenderer *driverData);

// Error Handling

static inline const char *VkErrorMessages(VkResult code)
{
#define ERR_TO_STR(e) \
    case e:           \
        return #e;
    switch (code) {
        ERR_TO_STR(VK_ERROR_OUT_OF_HOST_MEMORY)
        ERR_TO_STR(VK_ERROR_OUT_OF_DEVICE_MEMORY)
        ERR_TO_STR(VK_ERROR_FRAGMENTED_POOL)
        ERR_TO_STR(VK_ERROR_OUT_OF_POOL_MEMORY)
        ERR_TO_STR(VK_ERROR_INITIALIZATION_FAILED)
        ERR_TO_STR(VK_ERROR_LAYER_NOT_PRESENT)
        ERR_TO_STR(VK_ERROR_EXTENSION_NOT_PRESENT)
        ERR_TO_STR(VK_ERROR_FEATURE_NOT_PRESENT)
        ERR_TO_STR(VK_ERROR_TOO_MANY_OBJECTS)
        ERR_TO_STR(VK_ERROR_DEVICE_LOST)
        ERR_TO_STR(VK_ERROR_INCOMPATIBLE_DRIVER)
        ERR_TO_STR(VK_ERROR_OUT_OF_DATE_KHR)
        ERR_TO_STR(VK_ERROR_SURFACE_LOST_KHR)
        ERR_TO_STR(VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT)
        ERR_TO_STR(VK_SUBOPTIMAL_KHR)
        ERR_TO_STR(VK_ERROR_NATIVE_WINDOW_IN_USE_KHR)
        ERR_TO_STR(VK_ERROR_INVALID_SHADER_NV)
    default:
        return "Unhandled VkResult!";
    }
#undef ERR_TO_STR
}

#define SET_ERROR(fmt, msg)                               \
    do {                                                  \
        if (renderer->debugMode) {                        \
            SDL_LogError(SDL_LOG_CATEGORY_GPU, fmt, msg); \
        }                                                 \
        SDL_SetError((fmt), (msg));                       \
    } while (0)

#define SET_STRING_ERROR(msg) SET_ERROR("%s", msg)

#define SET_ERROR_AND_RETURN(fmt, msg, ret) \
    do {                                    \
        SET_ERROR(fmt, msg);                \
        return ret;                         \
    } while (0)

#define SET_STRING_ERROR_AND_RETURN(msg, ret) SET_ERROR_AND_RETURN("%s", msg, ret)

#define CHECK_VULKAN_ERROR_AND_RETURN(res, fn, ret)                                     \
    do {                                                                                \
        if ((res) != VK_SUCCESS) {                                                      \
            if (renderer->debugMode) {                                                  \
                SDL_LogError(SDL_LOG_CATEGORY_GPU, "%s %s", #fn, VkErrorMessages(res)); \
            }                                                                           \
            SDL_SetError("%s %s", #fn, VkErrorMessages(res));                           \
            return (ret);                                                               \
        }                                                                               \
    } while (0)

// Utility

static inline VkPolygonMode SDLToVK_PolygonMode(
    VulkanRenderer *renderer,
    SDL_GPUFillMode mode)
{
    if (mode == SDL_GPU_FILLMODE_FILL) {
        return VK_POLYGON_MODE_FILL; // always available!
    }

    if (renderer->supportsFillModeNonSolid && mode == SDL_GPU_FILLMODE_LINE) {
        return VK_POLYGON_MODE_LINE;
    }

    if (!renderer->fillModeOnlyWarning) {
        SDL_LogWarn(SDL_LOG_CATEGORY_GPU, "Unsupported fill mode requested, using FILL!");
        renderer->fillModeOnlyWarning = 1;
    }
    return VK_POLYGON_MODE_FILL;
}

// Memory Management

// Vulkan: Memory Allocation

static inline VkDeviceSize VULKAN_INTERNAL_NextHighestAlignment(
    VkDeviceSize n,
    VkDeviceSize align)
{
    return align * ((n + align - 1) / align);
}

static inline Uint32 VULKAN_INTERNAL_NextHighestAlignment32(
    Uint32 n,
    Uint32 align)
{
    return align * ((n + align - 1) / align);
}

static void VULKAN_INTERNAL_MakeMemoryUnavailable(
    VulkanMemoryAllocation *allocation)
{
    Uint32 i, j;
    VulkanMemoryFreeRegion *freeRegion;

    allocation->availableForAllocation = 0;

    for (i = 0; i < allocation->freeRegionCount; i += 1) {
        freeRegion = allocation->freeRegions[i];

        // close the gap in the sorted list
        if (allocation->allocator->sortedFreeRegionCount > 1) {
            for (j = freeRegion->sortedIndex; j < allocation->allocator->sortedFreeRegionCount - 1; j += 1) {
                allocation->allocator->sortedFreeRegions[j] =
                    allocation->allocator->sortedFreeRegions[j + 1];

                allocation->allocator->sortedFreeRegions[j]->sortedIndex = j;
            }
        }

        allocation->allocator->sortedFreeRegionCount -= 1;
    }
}

static void VULKAN_INTERNAL_MakeMemoryAvailable(
    VulkanMemoryAllocation *allocation)
{
    if (allocation->availableForAllocation) {
        return;
    }

    allocation->availableForAllocation = 1;

    for (Uint32 i = 0; i < allocation->freeRegionCount; i += 1) {
        VulkanMemoryFreeRegion *freeRegion = allocation->freeRegions[i];
        Sint32 insertionIndex = 0;

        for (Uint32 j = 0; j < allocation->allocator->sortedFreeRegionCount; j += 1) {
            if (allocation->allocator->sortedFreeRegions[j]->size < freeRegion->size) {
                break;
            }
            insertionIndex += 1;
        }

        if (allocation->allocator->sortedFreeRegionCount + 1 > allocation->allocator->sortedFreeRegionCapacity) {
            allocation->allocator->sortedFreeRegionCapacity *= 2;
            allocation->allocator->sortedFreeRegions = SDL_realloc(
                allocation->allocator->sortedFreeRegions,
                sizeof(VulkanMemoryFreeRegion *) * allocation->allocator->sortedFreeRegionCapacity);
        }

        if (allocation->allocator->sortedFreeRegionCount > 0 && (Uint32)insertionIndex != allocation->allocator->sortedFreeRegionCount) {
            for (Sint32 j = (Sint32)allocation->allocator->sortedFreeRegionCount; j > insertionIndex && j > 0; j -= 1) {
                allocation->allocator->sortedFreeRegions[j] = allocation->allocator->sortedFreeRegions[j - 1];
                allocation->allocator->sortedFreeRegions[j]->sortedIndex = (Uint32)j;
            }
        }

        allocation->allocator->sortedFreeRegionCount += 1;
        allocation->allocator->sortedFreeRegions[insertionIndex] = freeRegion;
        freeRegion->sortedIndex = (Uint32)insertionIndex;
    }
}

static void VULKAN_INTERNAL_PinMemoryUsedRegionLocked(
    VulkanRenderer *renderer,
    VulkanMemoryUsedRegion *usedRegion)
{
    if (usedRegion == NULL) {
        return;
    }

    if (usedRegion->pinCount == 0) {
        VulkanMemoryAllocation *allocation = usedRegion->allocation;
        allocation->pinnedRegionCount += 1;

        for (Uint32 i = 0; i < renderer->allocationsToDefragCount; i += 1) {
            if (renderer->allocationsToDefrag[i] == allocation) {
                renderer->allocationsToDefrag[i] =
                    renderer->allocationsToDefrag[renderer->allocationsToDefragCount - 1];
                renderer->allocationsToDefragCount -= 1;
                VULKAN_INTERNAL_MakeMemoryAvailable(allocation);
                break;
            }
        }
    }

    usedRegion->pinCount += 1;
}

static void VULKAN_INTERNAL_UnpinMemoryUsedRegion(
    VulkanRenderer *renderer,
    VulkanMemoryUsedRegion *usedRegion)
{
    if (usedRegion == NULL) {
        return;
    }

    SDL_LockMutex(renderer->allocatorLock);
    if (usedRegion->pinCount > 0) {
        usedRegion->pinCount -= 1;
        if (usedRegion->pinCount == 0 && usedRegion->allocation->pinnedRegionCount > 0) {
            usedRegion->allocation->pinnedRegionCount -= 1;
        }
    }
    SDL_UnlockMutex(renderer->allocatorLock);
}

static void VULKAN_INTERNAL_MarkAllocationsForDefrag(
    VulkanRenderer *renderer)
{
    Uint32 memoryType, allocationIndex;
    VulkanMemorySubAllocator *currentAllocator;

    for (memoryType = 0; memoryType < VK_MAX_MEMORY_TYPES; memoryType += 1) {
        currentAllocator = &renderer->memoryAllocator->subAllocators[memoryType];

        for (allocationIndex = 0; allocationIndex < currentAllocator->allocationCount; allocationIndex += 1) {
            if (currentAllocator->allocations[allocationIndex]->availableForAllocation == 1 &&
                currentAllocator->allocations[allocationIndex]->pinnedRegionCount == 0) {
                if (currentAllocator->allocations[allocationIndex]->freeRegionCount > 1) {
                    EXPAND_ARRAY_IF_NEEDED(
                        renderer->allocationsToDefrag,
                        VulkanMemoryAllocation *,
                        renderer->allocationsToDefragCount + 1,
                        renderer->allocationsToDefragCapacity,
                        renderer->allocationsToDefragCapacity * 2);

                    renderer->allocationsToDefrag[renderer->allocationsToDefragCount] =
                        currentAllocator->allocations[allocationIndex];

                    renderer->allocationsToDefragCount += 1;

                    VULKAN_INTERNAL_MakeMemoryUnavailable(
                        currentAllocator->allocations[allocationIndex]);
                }
            }
        }
    }
}

static void VULKAN_INTERNAL_RemoveMemoryFreeRegion(
    VulkanRenderer *renderer,
    VulkanMemoryFreeRegion *freeRegion)
{
    Uint32 i;

    SDL_LockMutex(renderer->allocatorLock);

    if (freeRegion->allocation->availableForAllocation) {
        // close the gap in the sorted list
        if (freeRegion->allocation->allocator->sortedFreeRegionCount > 1) {
            for (i = freeRegion->sortedIndex; i < freeRegion->allocation->allocator->sortedFreeRegionCount - 1; i += 1) {
                freeRegion->allocation->allocator->sortedFreeRegions[i] =
                    freeRegion->allocation->allocator->sortedFreeRegions[i + 1];

                freeRegion->allocation->allocator->sortedFreeRegions[i]->sortedIndex = i;
            }
        }

        freeRegion->allocation->allocator->sortedFreeRegionCount -= 1;
    }

    // close the gap in the buffer list
    if (freeRegion->allocation->freeRegionCount > 1 && freeRegion->allocationIndex != freeRegion->allocation->freeRegionCount - 1) {
        freeRegion->allocation->freeRegions[freeRegion->allocationIndex] =
            freeRegion->allocation->freeRegions[freeRegion->allocation->freeRegionCount - 1];

        freeRegion->allocation->freeRegions[freeRegion->allocationIndex]->allocationIndex =
            freeRegion->allocationIndex;
    }

    freeRegion->allocation->freeRegionCount -= 1;

    freeRegion->allocation->freeSpace -= freeRegion->size;

    SDL_free(freeRegion);

    SDL_UnlockMutex(renderer->allocatorLock);
}

static void VULKAN_INTERNAL_NewMemoryFreeRegion(
    VulkanRenderer *renderer,
    VulkanMemoryAllocation *allocation,
    VkDeviceSize offset,
    VkDeviceSize size)
{
    VulkanMemoryFreeRegion *newFreeRegion;
    VkDeviceSize newOffset, newSize;
    Sint32 insertionIndex = 0;

    SDL_LockMutex(renderer->allocatorLock);

    // look for an adjacent region to merge
    for (Sint32 i = allocation->freeRegionCount - 1; i >= 0; i -= 1) {
        // check left side
        if (allocation->freeRegions[i]->offset + allocation->freeRegions[i]->size == offset) {
            newOffset = allocation->freeRegions[i]->offset;
            newSize = allocation->freeRegions[i]->size + size;

            VULKAN_INTERNAL_RemoveMemoryFreeRegion(renderer, allocation->freeRegions[i]);
            VULKAN_INTERNAL_NewMemoryFreeRegion(renderer, allocation, newOffset, newSize);

            SDL_UnlockMutex(renderer->allocatorLock);
            return;
        }

        // check right side
        if (allocation->freeRegions[i]->offset == offset + size) {
            newOffset = offset;
            newSize = allocation->freeRegions[i]->size + size;

            VULKAN_INTERNAL_RemoveMemoryFreeRegion(renderer, allocation->freeRegions[i]);
            VULKAN_INTERNAL_NewMemoryFreeRegion(renderer, allocation, newOffset, newSize);

            SDL_UnlockMutex(renderer->allocatorLock);
            return;
        }
    }

    // region is not contiguous with another free region, make a new one
    allocation->freeRegionCount += 1;
    if (allocation->freeRegionCount > allocation->freeRegionCapacity) {
        allocation->freeRegionCapacity *= 2;
        allocation->freeRegions = SDL_realloc(
            allocation->freeRegions,
            sizeof(VulkanMemoryFreeRegion *) * allocation->freeRegionCapacity);
    }

    newFreeRegion = SDL_malloc(sizeof(VulkanMemoryFreeRegion));
    newFreeRegion->offset = offset;
    newFreeRegion->size = size;
    newFreeRegion->allocation = allocation;

    allocation->freeSpace += size;

    allocation->freeRegions[allocation->freeRegionCount - 1] = newFreeRegion;
    newFreeRegion->allocationIndex = allocation->freeRegionCount - 1;

    if (allocation->availableForAllocation) {
        for (Uint32 i = 0; i < allocation->allocator->sortedFreeRegionCount; i += 1) {
            if (allocation->allocator->sortedFreeRegions[i]->size < size) {
                // this is where the new region should go
                break;
            }

            insertionIndex += 1;
        }

        if (allocation->allocator->sortedFreeRegionCount + 1 > allocation->allocator->sortedFreeRegionCapacity) {
            allocation->allocator->sortedFreeRegionCapacity *= 2;
            allocation->allocator->sortedFreeRegions = SDL_realloc(
                allocation->allocator->sortedFreeRegions,
                sizeof(VulkanMemoryFreeRegion *) * allocation->allocator->sortedFreeRegionCapacity);
        }

        // perform insertion sort
        if (allocation->allocator->sortedFreeRegionCount > 0 && (Uint32)insertionIndex != allocation->allocator->sortedFreeRegionCount) {
            for (Sint32 i = allocation->allocator->sortedFreeRegionCount; i > insertionIndex && i > 0; i -= 1) {
                allocation->allocator->sortedFreeRegions[i] = allocation->allocator->sortedFreeRegions[i - 1];
                allocation->allocator->sortedFreeRegions[i]->sortedIndex = i;
            }
        }

        allocation->allocator->sortedFreeRegionCount += 1;
        allocation->allocator->sortedFreeRegions[insertionIndex] = newFreeRegion;
        newFreeRegion->sortedIndex = insertionIndex;
    }

    SDL_UnlockMutex(renderer->allocatorLock);
}

static VulkanMemoryUsedRegion *VULKAN_INTERNAL_NewMemoryUsedRegion(
    VulkanRenderer *renderer,
    VulkanMemoryAllocation *allocation,
    VkDeviceSize offset,
    VkDeviceSize size,
    VkDeviceSize resourceOffset,
    VkDeviceSize resourceSize,
    VkDeviceSize alignment)
{
    VulkanMemoryUsedRegion *memoryUsedRegion;

    SDL_LockMutex(renderer->allocatorLock);

    if (allocation->usedRegionCount == allocation->usedRegionCapacity) {
        allocation->usedRegionCapacity *= 2;
        allocation->usedRegions = SDL_realloc(
            allocation->usedRegions,
            allocation->usedRegionCapacity * sizeof(VulkanMemoryUsedRegion *));
    }

    memoryUsedRegion = SDL_malloc(sizeof(VulkanMemoryUsedRegion));
    memoryUsedRegion->allocation = allocation;
    memoryUsedRegion->offset = offset;
    memoryUsedRegion->size = size;
    memoryUsedRegion->resourceOffset = resourceOffset;
    memoryUsedRegion->resourceSize = resourceSize;
    memoryUsedRegion->alignment = alignment;
    memoryUsedRegion->pinCount = 0;

    allocation->usedSpace += size;

    allocation->usedRegions[allocation->usedRegionCount] = memoryUsedRegion;
    allocation->usedRegionCount += 1;

    SDL_UnlockMutex(renderer->allocatorLock);

    return memoryUsedRegion;
}

static void VULKAN_INTERNAL_RemoveMemoryUsedRegion(
    VulkanRenderer *renderer,
    VulkanMemoryUsedRegion *usedRegion)
{
    Uint32 i;

    SDL_LockMutex(renderer->allocatorLock);

    for (i = 0; i < usedRegion->allocation->usedRegionCount; i += 1) {
        if (usedRegion->allocation->usedRegions[i] == usedRegion) {
            // plug the hole
            if (i != usedRegion->allocation->usedRegionCount - 1) {
                usedRegion->allocation->usedRegions[i] = usedRegion->allocation->usedRegions[usedRegion->allocation->usedRegionCount - 1];
            }

            break;
        }
    }

    usedRegion->allocation->usedSpace -= usedRegion->size;

    usedRegion->allocation->usedRegionCount -= 1;

    if (usedRegion->pinCount > 0 && usedRegion->allocation->pinnedRegionCount > 0) {
        usedRegion->allocation->pinnedRegionCount -= 1;
    }

    VULKAN_INTERNAL_NewMemoryFreeRegion(
        renderer,
        usedRegion->allocation,
        usedRegion->offset,
        usedRegion->size);

    if (usedRegion->allocation->usedRegionCount == 0) {
        renderer->checkEmptyAllocations = true;
    }

    SDL_free(usedRegion);

    SDL_UnlockMutex(renderer->allocatorLock);
}

static bool VULKAN_INTERNAL_CheckMemoryTypeArrayUnique(
    Uint32 memoryTypeIndex,
    const Uint32 *memoryTypeIndexArray,
    Uint32 count)
{
    Uint32 i = 0;

    for (i = 0; i < count; i += 1) {
        if (memoryTypeIndexArray[i] == memoryTypeIndex) {
            return false;
        }
    }

    return true;
}

/* Returns an array of memory type indices in order of preference.
 * Memory types are requested with the following three guidelines:
 *
 * Required: Absolutely necessary
 * Preferred: Nice to have, but not necessary
 * Tolerable: Can be allowed if there are no other options
 *
 * We return memory types in this order:
 * 1. Required and preferred. This is the best category.
 * 2. Required only.
 * 3. Required, preferred, and tolerable.
 * 4. Required and tolerable. This is the worst category.
 */
static Uint32 *VULKAN_INTERNAL_FindBestMemoryTypes(
    VulkanRenderer *renderer,
    Uint32 typeFilter,
    VkMemoryPropertyFlags requiredProperties,
    VkMemoryPropertyFlags preferredProperties,
    VkMemoryPropertyFlags tolerableProperties,
    Uint32 *pCount)
{
    Uint32 i;
    Uint32 index = 0;
    Uint32 *result = SDL_malloc(sizeof(Uint32) * renderer->memoryProperties.memoryTypeCount);

    // required + preferred + !tolerable
    for (i = 0; i < renderer->memoryProperties.memoryTypeCount; i += 1) {
        if ((typeFilter & (1 << i)) &&
            (renderer->memoryProperties.memoryTypes[i].propertyFlags & requiredProperties) == requiredProperties &&
            (renderer->memoryProperties.memoryTypes[i].propertyFlags & preferredProperties) == preferredProperties &&
            (renderer->memoryProperties.memoryTypes[i].propertyFlags & tolerableProperties) == 0) {
            if (VULKAN_INTERNAL_CheckMemoryTypeArrayUnique(
                    i,
                    result,
                    index)) {
                result[index] = i;
                index += 1;
            }
        }
    }

    // required + !preferred + !tolerable
    for (i = 0; i < renderer->memoryProperties.memoryTypeCount; i += 1) {
        if ((typeFilter & (1 << i)) &&
            (renderer->memoryProperties.memoryTypes[i].propertyFlags & requiredProperties) == requiredProperties &&
            (renderer->memoryProperties.memoryTypes[i].propertyFlags & preferredProperties) == 0 &&
            (renderer->memoryProperties.memoryTypes[i].propertyFlags & tolerableProperties) == 0) {
            if (VULKAN_INTERNAL_CheckMemoryTypeArrayUnique(
                    i,
                    result,
                    index)) {
                result[index] = i;
                index += 1;
            }
        }
    }

    // required + preferred + tolerable
    for (i = 0; i < renderer->memoryProperties.memoryTypeCount; i += 1) {
        if ((typeFilter & (1 << i)) &&
            (renderer->memoryProperties.memoryTypes[i].propertyFlags & requiredProperties) == requiredProperties &&
            (renderer->memoryProperties.memoryTypes[i].propertyFlags & preferredProperties) == preferredProperties &&
            (renderer->memoryProperties.memoryTypes[i].propertyFlags & tolerableProperties) == tolerableProperties) {
            if (VULKAN_INTERNAL_CheckMemoryTypeArrayUnique(
                    i,
                    result,
                    index)) {
                result[index] = i;
                index += 1;
            }
        }
    }

    // required + !preferred + tolerable
    for (i = 0; i < renderer->memoryProperties.memoryTypeCount; i += 1) {
        if ((typeFilter & (1 << i)) &&
            (renderer->memoryProperties.memoryTypes[i].propertyFlags & requiredProperties) == requiredProperties &&
            (renderer->memoryProperties.memoryTypes[i].propertyFlags & preferredProperties) == 0 &&
            (renderer->memoryProperties.memoryTypes[i].propertyFlags & tolerableProperties) == tolerableProperties) {
            if (VULKAN_INTERNAL_CheckMemoryTypeArrayUnique(
                    i,
                    result,
                    index)) {
                result[index] = i;
                index += 1;
            }
        }
    }

    *pCount = index;
    return result;
}

static Uint32 *VULKAN_INTERNAL_FindBestBufferMemoryTypes(
    VulkanRenderer *renderer,
    VkBuffer buffer,
    VkMemoryPropertyFlags requiredMemoryProperties,
    VkMemoryPropertyFlags preferredMemoryProperties,
    VkMemoryPropertyFlags tolerableMemoryProperties,
    VkMemoryRequirements *pMemoryRequirements,
    Uint32 *pCount)
{
    renderer->vkGetBufferMemoryRequirements(
        renderer->logicalDevice,
        buffer,
        pMemoryRequirements);

    return VULKAN_INTERNAL_FindBestMemoryTypes(
        renderer,
        pMemoryRequirements->memoryTypeBits,
        requiredMemoryProperties,
        preferredMemoryProperties,
        tolerableMemoryProperties,
        pCount);
}

static Uint32 *VULKAN_INTERNAL_FindBestImageMemoryTypes(
    VulkanRenderer *renderer,
    VkImage image,
    VkMemoryPropertyFlags preferredMemoryPropertyFlags,
    VkMemoryRequirements *pMemoryRequirements,
    Uint32 *pCount)
{
    renderer->vkGetImageMemoryRequirements(
        renderer->logicalDevice,
        image,
        pMemoryRequirements);

    return VULKAN_INTERNAL_FindBestMemoryTypes(
        renderer,
        pMemoryRequirements->memoryTypeBits,
        0,
        preferredMemoryPropertyFlags,
        0,
        pCount);
}

static void VULKAN_INTERNAL_DeallocateMemory(
    VulkanRenderer *renderer,
    VulkanMemorySubAllocator *allocator,
    Uint32 allocationIndex)
{
    Uint32 i;

    VulkanMemoryAllocation *allocation = allocator->allocations[allocationIndex];

    SDL_LockMutex(renderer->allocatorLock);

    // If this allocation was marked for defrag, cancel that
    for (i = 0; i < renderer->allocationsToDefragCount; i += 1) {
        if (allocation == renderer->allocationsToDefrag[i]) {
            renderer->allocationsToDefrag[i] = renderer->allocationsToDefrag[renderer->allocationsToDefragCount - 1];
            renderer->allocationsToDefragCount -= 1;

            break;
        }
    }

    for (i = 0; i < allocation->freeRegionCount; i += 1) {
        VULKAN_INTERNAL_RemoveMemoryFreeRegion(
            renderer,
            allocation->freeRegions[i]);
    }
    SDL_free(allocation->freeRegions);

    /* no need to iterate used regions because deallocate
     * only happens when there are 0 used regions
     */
    SDL_free(allocation->usedRegions);

    renderer->vkFreeMemory(
        renderer->logicalDevice,
        allocation->memory,
        NULL);

    SDL_DestroyMutex(allocation->memoryLock);
    SDL_free(allocation);

    if (allocationIndex != allocator->allocationCount - 1) {
        allocator->allocations[allocationIndex] = allocator->allocations[allocator->allocationCount - 1];
    }

    allocator->allocationCount -= 1;

    SDL_UnlockMutex(renderer->allocatorLock);
}

static Uint8 VULKAN_INTERNAL_AllocateMemory(
    VulkanRenderer *renderer,
    Uint32 memoryTypeIndex,
    VkDeviceSize allocationSize,
    Uint8 isHostVisible,
    VulkanMemoryAllocation **pMemoryAllocation)
{
    VulkanMemoryAllocation *allocation;
    VulkanMemorySubAllocator *allocator = &renderer->memoryAllocator->subAllocators[memoryTypeIndex];
    VkMemoryAllocateInfo allocInfo;
    VkResult result;

    allocInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocInfo.pNext = NULL;
    allocInfo.memoryTypeIndex = memoryTypeIndex;
    allocInfo.allocationSize = allocationSize;

    allocation = SDL_malloc(sizeof(VulkanMemoryAllocation));
    allocation->size = allocationSize;
    allocation->freeSpace = 0; // added by FreeRegions
    allocation->usedSpace = 0; // added by UsedRegions
    allocation->isHostCoherent =
        (renderer->memoryProperties.memoryTypes[memoryTypeIndex].propertyFlags &
         VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
    allocation->pinnedRegionCount = 0;
    allocation->memoryLock = SDL_CreateMutex();

    allocator->allocationCount += 1;
    allocator->allocations = SDL_realloc(
        allocator->allocations,
        sizeof(VulkanMemoryAllocation *) * allocator->allocationCount);

    allocator->allocations[allocator->allocationCount - 1] = allocation;

    allocInfo.pNext = NULL;
    VkMemoryAllocateFlagsInfo allocFlagsInfo;
    if (renderer->supportsBufferDeviceAddress) {
        SDL_zero(allocFlagsInfo);
        allocFlagsInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
        allocFlagsInfo.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
        allocInfo.pNext = &allocFlagsInfo;
    }
    allocation->availableForAllocation = 1;

    allocation->usedRegions = SDL_malloc(sizeof(VulkanMemoryUsedRegion *));
    allocation->usedRegionCount = 0;
    allocation->usedRegionCapacity = 1;

    allocation->freeRegions = SDL_malloc(sizeof(VulkanMemoryFreeRegion *));
    allocation->freeRegionCount = 0;
    allocation->freeRegionCapacity = 1;

    SDL_SetAtomicInt(&allocation->referenceCount, 0);

    allocation->allocator = allocator;

    result = renderer->vkAllocateMemory(
        renderer->logicalDevice,
        &allocInfo,
        NULL,
        &allocation->memory);

    if (result != VK_SUCCESS) {
        // Uh oh, we couldn't allocate, time to clean up
        SDL_free(allocation->freeRegions);

        allocator->allocationCount -= 1;
        allocator->allocations = SDL_realloc(
            allocator->allocations,
            sizeof(VulkanMemoryAllocation *) * allocator->allocationCount);

        SDL_free(allocation);

        return 0;
    }

    // Persistent mapping for host-visible memory
    if (isHostVisible) {
        result = renderer->vkMapMemory(
            renderer->logicalDevice,
            allocation->memory,
            0,
            VK_WHOLE_SIZE,
            0,
            (void **)&allocation->mapPointer);
        CHECK_VULKAN_ERROR_AND_RETURN(result, vkMapMemory, 0);
    } else {
        allocation->mapPointer = NULL;
    }

    VULKAN_INTERNAL_NewMemoryFreeRegion(
        renderer,
        allocation,
        0,
        allocation->size);

    *pMemoryAllocation = allocation;
    return 1;
}

static Uint8 VULKAN_INTERNAL_BindBufferMemory(
    VulkanRenderer *renderer,
    VulkanMemoryUsedRegion *usedRegion,
    VkDeviceSize alignedOffset,
    VkBuffer buffer)
{
    VkResult vulkanResult;

    SDL_LockMutex(usedRegion->allocation->memoryLock);

    vulkanResult = renderer->vkBindBufferMemory(
        renderer->logicalDevice,
        buffer,
        usedRegion->allocation->memory,
        alignedOffset);

    SDL_UnlockMutex(usedRegion->allocation->memoryLock);

    CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkBindBufferMemory, 0);

    return 1;
}

static Uint8 VULKAN_INTERNAL_BindImageMemory(
    VulkanRenderer *renderer,
    VulkanMemoryUsedRegion *usedRegion,
    VkDeviceSize alignedOffset,
    VkImage image)
{
    VkResult vulkanResult;

    SDL_LockMutex(usedRegion->allocation->memoryLock);

    vulkanResult = renderer->vkBindImageMemory(
        renderer->logicalDevice,
        image,
        usedRegion->allocation->memory,
        alignedOffset);

    SDL_UnlockMutex(usedRegion->allocation->memoryLock);

    CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkBindImageMemory, 0);

    return 1;
}

static Uint8 VULKAN_INTERNAL_BindResourceMemory(
    VulkanRenderer *renderer,
    Uint32 memoryTypeIndex,
    VkMemoryRequirements *memoryRequirements,
    VkDeviceSize resourceSize, // may be different from requirements size!
    bool dedicated,            // the entire memory allocation should be used for this resource
    bool pinAllocation,        // prevents defragmentation while this region is bound
    VkBuffer buffer,           // may be VK_NULL_HANDLE
    VkImage image,             // may be VK_NULL_HANDLE
    VulkanMemoryUsedRegion **pMemoryUsedRegion)
{
    VulkanMemoryAllocation *allocation;
    VulkanMemorySubAllocator *allocator;
    VulkanMemoryFreeRegion *region;
    VulkanMemoryFreeRegion *selectedRegion;
    VulkanMemoryUsedRegion *usedRegion;

    VkDeviceSize requiredSize, allocationSize, alignment;
    VkDeviceSize alignedOffset = 0;
    VkDeviceSize newRegionSize, newRegionOffset;
    Uint8 isHostVisible, smallAllocation, allocationResult;
    Sint32 i;

    isHostVisible =
        (renderer->memoryProperties.memoryTypes[memoryTypeIndex].propertyFlags &
         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0;

    allocator = &renderer->memoryAllocator->subAllocators[memoryTypeIndex];
    requiredSize = memoryRequirements->size;
    alignment = memoryRequirements->alignment;

    if (!dedicated) {
        // Buffers and optimal-tiling images share allocations, so neighboring
        // resources must not share a bufferImageGranularity page.
        const VkDeviceSize granularity = renderer->physicalDeviceProperties.properties.limits.bufferImageGranularity;
        if (granularity > 1) {
            alignment = SDL_max(alignment, granularity);
            requiredSize = VULKAN_INTERNAL_NextHighestAlignment(requiredSize, granularity);
        }
    }

    smallAllocation = requiredSize <= SMALL_ALLOCATION_THRESHOLD;

    if ((buffer == VK_NULL_HANDLE && image == VK_NULL_HANDLE) ||
        (buffer != VK_NULL_HANDLE && image != VK_NULL_HANDLE)) {
        SDL_LogError(SDL_LOG_CATEGORY_GPU, "BindResourceMemory must be given either a VulkanBuffer or a VulkanTexture");
        return 0;
    }

    SDL_LockMutex(renderer->allocatorLock);

    selectedRegion = NULL;

    if (dedicated) {
        // Force an allocation
        allocationSize = requiredSize;
    } else {
        // Search for a suitable existing free region
        for (i = allocator->sortedFreeRegionCount - 1; i >= 0; i -= 1) {
            region = allocator->sortedFreeRegions[i];

            if (smallAllocation && region->allocation->size != SMALL_ALLOCATION_SIZE) {
                // region is not in a small allocation
                continue;
            }

            if (!smallAllocation && region->allocation->size == SMALL_ALLOCATION_SIZE) {
                // allocation is not small and current region is in a small allocation
                continue;
            }

            alignedOffset = VULKAN_INTERNAL_NextHighestAlignment(
                region->offset,
                alignment);

            if (alignedOffset + requiredSize <= region->offset + region->size) {
                selectedRegion = region;
                break;
            }
        }

        if (selectedRegion != NULL) {
            region = selectedRegion;
            allocation = region->allocation;

            usedRegion = VULKAN_INTERNAL_NewMemoryUsedRegion(
                renderer,
                allocation,
                region->offset,
                requiredSize + (alignedOffset - region->offset),
                alignedOffset,
                resourceSize,
                alignment);

            usedRegion->isBuffer = buffer != VK_NULL_HANDLE;
            if (pinAllocation) {
                usedRegion->pinCount = 1;
                allocation->pinnedRegionCount += 1;
            }

            newRegionSize = region->size - ((alignedOffset - region->offset) + requiredSize);
            newRegionOffset = alignedOffset + requiredSize;

            // remove and add modified region to re-sort
            VULKAN_INTERNAL_RemoveMemoryFreeRegion(renderer, region);

            // if size is 0, no need to re-insert
            if (newRegionSize != 0) {
                VULKAN_INTERNAL_NewMemoryFreeRegion(
                    renderer,
                    allocation,
                    newRegionOffset,
                    newRegionSize);
            }

            SDL_UnlockMutex(renderer->allocatorLock);

            if (buffer != VK_NULL_HANDLE) {
                if (!VULKAN_INTERNAL_BindBufferMemory(
                        renderer,
                        usedRegion,
                        alignedOffset,
                        buffer)) {
                    VULKAN_INTERNAL_RemoveMemoryUsedRegion(
                        renderer,
                        usedRegion);

                    return 0;
                }
            } else if (image != VK_NULL_HANDLE) {
                if (!VULKAN_INTERNAL_BindImageMemory(
                        renderer,
                        usedRegion,
                        alignedOffset,
                        image)) {
                    VULKAN_INTERNAL_RemoveMemoryUsedRegion(
                        renderer,
                        usedRegion);

                    return 0;
                }
            }

            *pMemoryUsedRegion = usedRegion;
            return 1;
        }

        // No suitable free regions exist, allocate a new memory region
        if (
            renderer->allocationsToDefragCount == 0 &&
            !renderer->defragInProgress) {
            // Mark currently fragmented allocations for defrag
            VULKAN_INTERNAL_MarkAllocationsForDefrag(renderer);
        }

        if (requiredSize > SMALL_ALLOCATION_THRESHOLD) {
            // allocate a page of required size aligned to LARGE_ALLOCATION_INCREMENT increments
            allocationSize =
                VULKAN_INTERNAL_NextHighestAlignment(requiredSize, LARGE_ALLOCATION_INCREMENT);
        } else {
            allocationSize = SMALL_ALLOCATION_SIZE;
        }
    }

    allocationResult = VULKAN_INTERNAL_AllocateMemory(
        renderer,
        memoryTypeIndex,
        allocationSize,
        isHostVisible,
        &allocation);

    // Uh oh, we're out of memory
    if (allocationResult == 0) {
        SDL_UnlockMutex(renderer->allocatorLock);

        // Responsibility of the caller to handle being out of memory
        return 2;
    }

    usedRegion = VULKAN_INTERNAL_NewMemoryUsedRegion(
        renderer,
        allocation,
        0,
        requiredSize,
        0,
        resourceSize,
        alignment);

    usedRegion->isBuffer = buffer != VK_NULL_HANDLE;
    if (pinAllocation) {
        usedRegion->pinCount = 1;
        allocation->pinnedRegionCount += 1;
    }

    region = allocation->freeRegions[0];

    newRegionOffset = region->offset + requiredSize;
    newRegionSize = region->size - requiredSize;

    VULKAN_INTERNAL_RemoveMemoryFreeRegion(renderer, region);

    if (newRegionSize != 0) {
        VULKAN_INTERNAL_NewMemoryFreeRegion(
            renderer,
            allocation,
            newRegionOffset,
            newRegionSize);
    }

    SDL_UnlockMutex(renderer->allocatorLock);

    if (buffer != VK_NULL_HANDLE) {
        if (!VULKAN_INTERNAL_BindBufferMemory(
                renderer,
                usedRegion,
                0,
                buffer)) {
            VULKAN_INTERNAL_RemoveMemoryUsedRegion(
                renderer,
                usedRegion);

            return 0;
        }
    } else if (image != VK_NULL_HANDLE) {
        if (!VULKAN_INTERNAL_BindImageMemory(
                renderer,
                usedRegion,
                0,
                image)) {
            VULKAN_INTERNAL_RemoveMemoryUsedRegion(
                renderer,
                usedRegion);

            return 0;
        }
    }

    *pMemoryUsedRegion = usedRegion;
    return 1;
}

static Uint8 VULKAN_INTERNAL_BindMemoryForImage(
    VulkanRenderer *renderer,
    VkImage image,
    bool dedicated,
    bool preferLazilyAllocated,
    VulkanMemoryUsedRegion **usedRegion)
{
    Uint8 bindResult = 0;
    Uint32 memoryTypeCount = 0;
    Uint32 *memoryTypesToTry = NULL;
    Uint32 selectedMemoryTypeIndex = 0;
    Uint32 i;
    VkMemoryPropertyFlags preferredMemoryPropertyFlags;
    VkMemoryRequirements memoryRequirements;

    if (preferLazilyAllocated) {
        renderer->vkGetImageMemoryRequirements(
            renderer->logicalDevice,
            image,
            &memoryRequirements);

        memoryTypesToTry = VULKAN_INTERNAL_FindBestMemoryTypes(
            renderer,
            memoryRequirements.memoryTypeBits,
            VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
            0,
            &memoryTypeCount);

        for (i = 0; i < memoryTypeCount; i += 1) {
            bindResult = VULKAN_INTERNAL_BindResourceMemory(
                renderer,
                memoryTypesToTry[i],
                &memoryRequirements,
                memoryRequirements.size,
                dedicated,
                false,
                VK_NULL_HANDLE,
                image,
                usedRegion);

            if (bindResult == 1) {
                selectedMemoryTypeIndex = memoryTypesToTry[i];
                break;
            }
        }

        SDL_free(memoryTypesToTry);
    }

    if (bindResult != 1) {
        /* Vulkan memory types have several memory properties.
         *
         * Unlike buffers, images are always optimally stored device-local,
         * so that is the only property we prefer here.
         *
         * If memory is constrained, it is fine for the texture to not
         * be device-local.
         */
        preferredMemoryPropertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;

        memoryTypesToTry = VULKAN_INTERNAL_FindBestImageMemoryTypes(
            renderer,
            image,
            preferredMemoryPropertyFlags,
            &memoryRequirements,
            &memoryTypeCount);

        for (i = 0; i < memoryTypeCount; i += 1) {
            bindResult = VULKAN_INTERNAL_BindResourceMemory(
                renderer,
                memoryTypesToTry[i],
                &memoryRequirements,
                memoryRequirements.size,
                dedicated,
                false,
                VK_NULL_HANDLE,
                image,
                usedRegion);

            if (bindResult == 1) {
                selectedMemoryTypeIndex = memoryTypesToTry[i];
                break;
            }
        }

        SDL_free(memoryTypesToTry);
    }

    // Check for warnings on success
    if (bindResult == 1) {
        if (!renderer->outOfDeviceLocalMemoryWarning) {
            if ((renderer->memoryProperties.memoryTypes[selectedMemoryTypeIndex].propertyFlags &
                 (VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT)) == 0) {
                SDL_LogWarn(SDL_LOG_CATEGORY_GPU, "Out of device-local memory, allocating textures on host-local memory!");
                renderer->outOfDeviceLocalMemoryWarning = 1;
            }
        }
    }

    return bindResult;
}

static Uint8 VULKAN_INTERNAL_BindMemoryForBuffer(
    VulkanRenderer *renderer,
    VkBuffer buffer,
    VkDeviceSize size,
    VulkanBufferType type,
    bool dedicated,
    bool forcePin,
    VulkanMemoryUsedRegion **usedRegion)
{
    Uint8 bindResult = 0;
    Uint32 memoryTypeCount = 0;
    Uint32 *memoryTypesToTry = NULL;
    Uint32 selectedMemoryTypeIndex = 0;
    Uint32 i;
    VkMemoryPropertyFlags requiredMemoryPropertyFlags = 0;
    VkMemoryPropertyFlags preferredMemoryPropertyFlags = 0;
    VkMemoryPropertyFlags tolerableMemoryPropertyFlags = 0;
    VkMemoryRequirements memoryRequirements;

    /* Buffers need to be optimally bound to a memory type
     * based on their use case and the architecture of the system.
     *
     * It is important to understand the distinction between device and host.
     *
     * On a traditional high-performance desktop computer,
     * the "device" would be the GPU, and the "host" would be the CPU.
     * Memory being copied between these two must cross the PCI bus.
     * On these systems we have to be concerned about bandwidth limitations
     * and causing memory stalls, so we have taken a great deal of care
     * to structure this API to guide the client towards optimal usage.
     *
     * Other kinds of devices do not necessarily have this distinction.
     * On an iPhone or Nintendo Switch, all memory is accessible both to the
     * GPU and the CPU at all times. These kinds of systems are known as
     * UMA, or Unified Memory Architecture. A desktop computer using the
     * CPU's integrated graphics can also be thought of as UMA.
     *
     * Vulkan memory types have several memory properties.
     * The relevant memory properties are as follows:
     *
     * DEVICE_LOCAL:
     *   This memory is on-device and most efficient for device access.
     *   On UMA systems all memory is device-local.
     *   If memory is not device-local, then it is host-local.
     *
     * HOST_VISIBLE:
     *   This memory can be mapped for host access, meaning we can obtain
     *   a pointer to directly access the memory.
     *
     * HOST_COHERENT:
     *   Host-coherent memory does not require cache management operations
     *   when mapped, so we always set this alongside HOST_VISIBLE
     *   to avoid extra record keeping.
     *
     * HOST_CACHED:
     *   Host-cached memory is faster to access than uncached memory
     *   but memory of this type might not always be available.
     *
     * GPU buffers, like vertex buffers, indirect buffers, etc
     * are optimally stored in device-local memory.
     * However, if device-local memory is low, these buffers
     * can be accessed from host-local memory with a performance penalty.
     *
     * Uniform buffers must be host-visible and coherent because
     * the client uses them to quickly push small amounts of data.
     * We prefer uniform buffers to also be device-local because
     * they are accessed by shaders, but the amount of memory
     * that is both device-local and host-visible
     * is often constrained, particularly on low-end devices.
     *
     * Transfer buffers must be host-visible and coherent because
     * the client uses them to stage data to be transferred
     * to device-local memory, or to read back data transferred
     * from the device. We prefer the cache bit for performance
     * but it isn't strictly necessary. We tolerate device-local
     * memory in this situation because, as mentioned above,
     * on certain devices all memory is device-local, and even
     * though the transfer isn't strictly necessary it is still
     * useful for correctly timelining data.
     */
    if (type == VULKAN_BUFFER_TYPE_GPU) {
        preferredMemoryPropertyFlags |=
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    } else if (type == VULKAN_BUFFER_TYPE_UNIFORM) {
        requiredMemoryPropertyFlags |=
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

        preferredMemoryPropertyFlags |=
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    } else if (type == VULKAN_BUFFER_TYPE_TRANSFER) {
        requiredMemoryPropertyFlags |=
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

        preferredMemoryPropertyFlags |=
            VK_MEMORY_PROPERTY_HOST_CACHED_BIT;

        tolerableMemoryPropertyFlags |=
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    } else if (type == VULKAN_BUFFER_TYPE_PERSISTENT_MAP) {
        requiredMemoryPropertyFlags |=
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

        preferredMemoryPropertyFlags |=
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    } else {
        SDL_LogError(SDL_LOG_CATEGORY_GPU, "Unrecognized buffer type!");
        return 0;
    }

    memoryTypesToTry = VULKAN_INTERNAL_FindBestBufferMemoryTypes(
        renderer,
        buffer,
        requiredMemoryPropertyFlags,
        preferredMemoryPropertyFlags,
        tolerableMemoryPropertyFlags,
        &memoryRequirements,
        &memoryTypeCount);

    bool pinAllocation = forcePin || (type == VULKAN_BUFFER_TYPE_PERSISTENT_MAP);

    for (i = 0; i < memoryTypeCount; i += 1) {
        bindResult = VULKAN_INTERNAL_BindResourceMemory(
            renderer,
            memoryTypesToTry[i],
            &memoryRequirements,
            size,
            dedicated,
            pinAllocation,
            buffer,
            VK_NULL_HANDLE,
            usedRegion);

        if (bindResult == 1) {
            selectedMemoryTypeIndex = memoryTypesToTry[i];
            break;
        }
    }

    SDL_free(memoryTypesToTry);

    // Fallback to non-coherent host-visible memory if coherent host-visible allocation failed
    if (bindResult != 1 && type == VULKAN_BUFFER_TYPE_PERSISTENT_MAP) {
        memoryTypesToTry = VULKAN_INTERNAL_FindBestBufferMemoryTypes(
            renderer,
            buffer,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
            0,
            &memoryRequirements,
            &memoryTypeCount);

        for (i = 0; i < memoryTypeCount; i += 1) {
            bindResult = VULKAN_INTERNAL_BindResourceMemory(
                renderer,
                memoryTypesToTry[i],
                &memoryRequirements,
                size,
                dedicated,
                true,
                buffer,
                VK_NULL_HANDLE,
                usedRegion);

            if (bindResult == 1) {
                selectedMemoryTypeIndex = memoryTypesToTry[i];
                break;
            }
        }

        SDL_free(memoryTypesToTry);
    }

    // Check for warnings on success
    if (bindResult == 1) {
        if (type == VULKAN_BUFFER_TYPE_GPU) {
            if (!renderer->outOfDeviceLocalMemoryWarning) {
                if ((renderer->memoryProperties.memoryTypes[selectedMemoryTypeIndex].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) == 0) {
                    SDL_LogWarn(SDL_LOG_CATEGORY_GPU, "Out of device-local memory, allocating buffers on host-local memory, expect degraded performance!");
                    renderer->outOfDeviceLocalMemoryWarning = 1;
                }
            }
        } else if (type == VULKAN_BUFFER_TYPE_UNIFORM) {
            if (!renderer->outofBARMemoryWarning) {
                if ((renderer->memoryProperties.memoryTypes[selectedMemoryTypeIndex].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) == 0) {
                    SDL_LogWarn(SDL_LOG_CATEGORY_GPU, "Out of BAR memory, allocating uniform buffers on host-local memory, expect degraded performance!");
                    renderer->outofBARMemoryWarning = 1;
                }
            }
        } else if (type == VULKAN_BUFFER_TYPE_TRANSFER) {
            if (!renderer->integratedMemoryNotification) {
                if ((renderer->memoryProperties.memoryTypes[selectedMemoryTypeIndex].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) == VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) {
                    SDL_LogInfo(SDL_LOG_CATEGORY_GPU, "Integrated memory detected, allocating TransferBuffers on device-local memory!");
                    renderer->integratedMemoryNotification = 1;
                }
            }
        }
    }

    return bindResult;
}

// Resource tracking

#define TRACK_RESOURCE(resource, type, array, count, capacity, refcountvar)  \
    for (Sint32 i = commandBuffer->count - 1; i >= 0; i -= 1) { \
        if (commandBuffer->array[i] == resource) {              \
            return;                                             \
        }                                                       \
    }                                                           \
                                                                \
    if (commandBuffer->count == commandBuffer->capacity) {      \
        commandBuffer->capacity = (commandBuffer->capacity > 0) ? (commandBuffer->capacity * 2) : 8; \
        commandBuffer->array = SDL_realloc(                     \
            commandBuffer->array,                               \
            commandBuffer->capacity * sizeof(type));            \
    }                                                           \
    commandBuffer->array[commandBuffer->count] = resource;      \
    commandBuffer->count += 1;                                  \
    SDL_AtomicIncRef(&refcountvar)


static void VULKAN_INTERNAL_TrackBuffer(
    VulkanCommandBuffer *commandBuffer,
    VulkanBuffer *buffer)
{
    TRACK_RESOURCE(
        buffer,
        VulkanBuffer *,
        usedBuffers,
        usedBufferCount,
        usedBufferCapacity,
        buffer->referenceCount);
}

// Use this function when a GPU buffer is part of a transfer or write operation.
// Note that this isn't for transfer buffers, those don't need to refcount their allocations.
static void VULKAN_INTERNAL_TrackBufferMemory(
    VulkanCommandBuffer *commandBuffer,
    VulkanBuffer *buffer)
{
    TRACK_RESOURCE(
        buffer,
        VulkanBuffer *,
        buffersUsedInPendingTransfers,
        buffersUsedInPendingTransfersCount,
        buffersUsedInPendingTransfersCapacity,
        buffer->usedRegion->allocation->referenceCount);
}

static void VULKAN_INTERNAL_TrackTexture(
    VulkanCommandBuffer *commandBuffer,
    VulkanTexture *texture)
{
    TRACK_RESOURCE(
        texture,
        VulkanTexture *,
        usedTextures,
        usedTextureCount,
        usedTextureCapacity,
        texture->referenceCount);
}

// Use this when a texture is part of a transfer or write operation.
static void VULKAN_INTERNAL_TrackTextureMemory(
    VulkanCommandBuffer *commandBuffer,
    VulkanTexture *texture)
{
    // Textures not managed by our allocator (i.e. the swapchain) don't need to be refcounted.
    if (texture->usedRegion == NULL) {
        return;
    }

    TRACK_RESOURCE(
        texture,
        VulkanTexture *,
        texturesUsedInPendingTransfers,
        texturesUsedInPendingTransfersCount,
        texturesUsedInPendingTransfersCapacity,
        texture->usedRegion->allocation->referenceCount);
}

static void VULKAN_INTERNAL_TrackSampler(
    VulkanCommandBuffer *commandBuffer,
    VulkanSampler *sampler)
{
    TRACK_RESOURCE(
        sampler,
        VulkanSampler *,
        usedSamplers,
        usedSamplerCount,
        usedSamplerCapacity,
        sampler->referenceCount);
}

static void VULKAN_INTERNAL_TrackTimestampQueryPool(
    VulkanCommandBuffer *commandBuffer,
    VulkanTimestampQueryPool *pool)
{
    TRACK_RESOURCE(
        pool,
        VulkanTimestampQueryPool *,
        usedTimestampQueryPools,
        usedTimestampQueryPoolCount,
        usedTimestampQueryPoolCapacity,
        pool->referenceCount);
}

static void VULKAN_INTERNAL_TrackResourceTable(
    VulkanCommandBuffer *commandBuffer,
    VulkanResourceTable *table)
{
    TRACK_RESOURCE(
        table,
        VulkanResourceTable *,
        usedResourceTables,
        usedResourceTableCount,
        usedResourceTableCapacity,
        table->referenceCount);
}

static void VULKAN_INTERNAL_TrackAccelerationStructure(
    VulkanCommandBuffer *commandBuffer,
    VulkanAccelerationStructure *as)
{
    TRACK_RESOURCE(
        as,
        VulkanAccelerationStructure *,
        usedAccelerationStructures,
        usedAccelerationStructureCount,
        usedAccelerationStructureCapacity,
        as->referenceCount);
}

static void VULKAN_INTERNAL_DestroyResourceTable(
    VulkanRenderer *renderer,
    VulkanResourceTable *table)
{
    if (table == NULL) {
        return;
    }
    if (table->slotTextures != NULL) {
        for (Uint32 i = 0; i < table->header.max_textures; i += 1) {
            VulkanTexture *texture = table->slotTextures[i];
            if (texture != NULL) {
                VULKAN_INTERNAL_UnpinMemoryUsedRegion(renderer, texture->usedRegion);
                (void)SDL_AtomicDecRef(&texture->resourceTableRefCount);
            }
        }
        SDL_free(table->slotTextures);
        table->slotTextures = NULL;
    }
    if (table->slotSamplers != NULL) {
        for (Uint32 i = 0; i < table->header.max_samplers; i += 1) {
            VulkanSampler *sampler = table->slotSamplers[i];
            if (sampler != NULL) {
                (void)SDL_AtomicDecRef(&sampler->resourceTableRefCount);
            }
        }
        SDL_free(table->slotSamplers);
        table->slotSamplers = NULL;
    }
    if (table->slotBuffers != NULL) {
        for (Uint32 i = 0; i < table->header.max_storage_buffers; i += 1) {
            VulkanBuffer *buffer = table->slotBuffers[i];
            if (buffer != NULL) {
                VULKAN_INTERNAL_UnpinMemoryUsedRegion(renderer, buffer->usedRegion);
                (void)SDL_AtomicDecRef(&buffer->resourceTableRefCount);
            }
        }
        SDL_free(table->slotBuffers);
        table->slotBuffers = NULL;
    }
    if (table->lock != NULL) {
        SDL_DestroyMutex(table->lock);
        table->lock = NULL;
    }
    if (table->descriptorPool != VK_NULL_HANDLE) {
        renderer->vkDestroyDescriptorPool(
            renderer->logicalDevice,
            table->descriptorPool,
            NULL);
    }
    SDL_free(table);
}

static void VULKAN_INTERNAL_BeginPassTimestamps(
    VulkanRenderer *renderer,
    VulkanCommandBuffer *commandBuffer)
{
    VulkanTimestampQueryPool *pool = commandBuffer->pendingTimestampPool;
    const Uint32 beginIndex = commandBuffer->pendingTimestampBegin;
    const Uint32 endIndex = commandBuffer->pendingTimestampEnd;

    commandBuffer->pendingTimestampPool = NULL;
    commandBuffer->pendingTimestampBegin = SDL_GPU_TIMESTAMP_DONT_SAMPLE;
    commandBuffer->pendingTimestampEnd = SDL_GPU_TIMESTAMP_DONT_SAMPLE;
    commandBuffer->activePassTimestampPool = pool;
    commandBuffer->activePassTimestampEnd = endIndex;

    if (pool != NULL) {
        VULKAN_INTERNAL_TrackTimestampQueryPool(commandBuffer, pool);
        if (beginIndex != SDL_GPU_TIMESTAMP_DONT_SAMPLE) {
            renderer->vkCmdWriteTimestamp(
                commandBuffer->commandBuffer,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                pool->pool,
                beginIndex);
        }
    }
}

static void VULKAN_INTERNAL_EndPassTimestamps(
    VulkanRenderer *renderer,
    VulkanCommandBuffer *commandBuffer)
{
    VulkanTimestampQueryPool *pool = commandBuffer->activePassTimestampPool;
    const Uint32 endIndex = commandBuffer->activePassTimestampEnd;

    commandBuffer->activePassTimestampPool = NULL;
    commandBuffer->activePassTimestampEnd = SDL_GPU_TIMESTAMP_DONT_SAMPLE;

    if (pool != NULL && endIndex != SDL_GPU_TIMESTAMP_DONT_SAMPLE) {
        renderer->vkCmdWriteTimestamp(
            commandBuffer->commandBuffer,
            VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
            pool->pool,
            endIndex);
    }
}

static void VULKAN_INTERNAL_TrackGraphicsPipeline(
    VulkanCommandBuffer *commandBuffer,
    VulkanGraphicsPipeline *graphicsPipeline)
{
    TRACK_RESOURCE(
        graphicsPipeline,
        VulkanGraphicsPipeline *,
        usedGraphicsPipelines,
        usedGraphicsPipelineCount,
        usedGraphicsPipelineCapacity,
        graphicsPipeline->referenceCount);
}

static void VULKAN_INTERNAL_TrackComputePipeline(
    VulkanCommandBuffer *commandBuffer,
    VulkanComputePipeline *computePipeline)
{
    TRACK_RESOURCE(
        computePipeline,
        VulkanComputePipeline *,
        usedComputePipelines,
        usedComputePipelineCount,
        usedComputePipelineCapacity,
        computePipeline->referenceCount);
}

static void VULKAN_INTERNAL_TrackFramebuffer(
    VulkanCommandBuffer *commandBuffer,
    VulkanFramebuffer *framebuffer)
{
    TRACK_RESOURCE(
        framebuffer,
        VulkanFramebuffer *,
        usedFramebuffers,
        usedFramebufferCount,
        usedFramebufferCapacity,
        framebuffer->referenceCount);
}

static void VULKAN_INTERNAL_TrackUniformBuffer(
    VulkanCommandBuffer *commandBuffer,
    VulkanUniformBuffer *uniformBuffer)
{
    for (Sint32 i = commandBuffer->usedUniformBufferCount - 1; i >= 0; i -= 1) {
        if (commandBuffer->usedUniformBuffers[i] == uniformBuffer) {
            return;
        }
    }

    if (commandBuffer->usedUniformBufferCount == commandBuffer->usedUniformBufferCapacity) {
        commandBuffer->usedUniformBufferCapacity += 1;
        commandBuffer->usedUniformBuffers = SDL_realloc(
            commandBuffer->usedUniformBuffers,
            commandBuffer->usedUniformBufferCapacity * sizeof(VulkanUniformBuffer *));
    }
    commandBuffer->usedUniformBuffers[commandBuffer->usedUniformBufferCount] = uniformBuffer;
    commandBuffer->usedUniformBufferCount += 1;

    VULKAN_INTERNAL_TrackBuffer(
        commandBuffer,
        uniformBuffer->buffer);
}

#undef TRACK_RESOURCE

// Memory Barriers

/*
 * In Vulkan, we must manually synchronize operations that write to resources on the GPU
 * so that read-after-write, write-after-read, and write-after-write hazards do not occur.
 * Additionally, textures are required to be in specific layouts for specific use cases.
 * Both of these tasks are accomplished with vkCmdPipelineBarrier.
 *
 * To insert the correct barriers, we keep track of "usage modes" for buffers and textures.
 * These indicate the current usage of that resource on the command buffer.
 * The transition from one usage mode to another indicates how the barrier should be constructed.
 *
 * For buffer reads, read usage modes can be combined.
 * This can be a useful shortcut in certain cases, like when reading GLTF data.
 *
 * Pipeline barriers cannot be inserted during a render pass, but they can be inserted
 * during a compute or copy pass.
 *
 * This means that the "default" usage mode of any given resource should be that it should be
 * ready for a graphics-read operation, because we cannot barrier during a render pass.
 * In the case where a resource is only used in compute, its default usage mode can be compute-read.
 * This strategy allows us to avoid expensive record keeping of command buffer/resource usage mode pairs,
 * and it fully covers synchronization between all combinations of stages.
 *
 * In Upload and Copy functions, we transition the resource immediately before and after the copy command.
 *
 * When binding a resource for compute, we transition when the Bind functions are called.
 * If a bind slot containing a resource is overwritten, we transition the resource in that slot back to its default.
 * When EndComputePass is called we transition all bound resources back to their default state.
 *
 * When binding a texture as a render pass attachment, we transition the resource on BeginRenderPass
 * and transition it back to its default on EndRenderPass.
 *
 * This strategy imposes certain limitations on resource usage flags.
 * For example, a texture cannot have both the SAMPLER and STORAGE_READ usage flags,
 * because then it is impossible for the backend to infer which default usage mode the texture should use.
 *
 * Sync hazards can be detected by setting VK_KHRONOS_VALIDATION_VALIDATE_SYNC=1 when using validation layers.
 */

static void VULKAN_INTERNAL_SetMemoryBarrierFlags(
    VulkanBufferUsageModeFlags usageModeFlags,
    VkPipelineStageFlags *stageFlags,
    VkAccessFlags *accessMask)
{
    // Combinable read flags
    if (usageModeFlags & VULKAN_BUFFER_USAGE_MODE_VERTEX_READ) {
        *stageFlags |= VK_PIPELINE_STAGE_VERTEX_INPUT_BIT;
        *accessMask |= VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
    }

    if (usageModeFlags & VULKAN_BUFFER_USAGE_MODE_INDEX_READ) {
        *stageFlags |= VK_PIPELINE_STAGE_VERTEX_INPUT_BIT;
        *accessMask |= VK_ACCESS_INDEX_READ_BIT;
    }

    if (usageModeFlags & VULKAN_BUFFER_USAGE_MODE_INDIRECT) {
        *stageFlags |= VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT;
        *accessMask |= VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
    }

    if (usageModeFlags & VULKAN_BUFFER_USAGE_MODE_GRAPHICS_STORAGE_READ) {
        *stageFlags |= VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        *accessMask |= VK_ACCESS_SHADER_READ_BIT;
    }

    if (usageModeFlags & VULKAN_BUFFER_USAGE_MODE_COMPUTE_STORAGE_READ) {
        *stageFlags |= VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        *accessMask |= VK_ACCESS_SHADER_READ_BIT;
    }

    // Transfer flags (these will never be combined with other usages)
    if (usageModeFlags & VULKAN_BUFFER_USAGE_MODE_COPY_SOURCE) {
        *stageFlags |= VK_PIPELINE_STAGE_TRANSFER_BIT;
        *accessMask |= VK_ACCESS_TRANSFER_READ_BIT;
    }

    if (usageModeFlags & VULKAN_BUFFER_USAGE_MODE_COPY_DESTINATION) {
        *stageFlags |= VK_PIPELINE_STAGE_TRANSFER_BIT;
        *accessMask |= VK_ACCESS_TRANSFER_WRITE_BIT;
    }

    // Read-write flags
    if (usageModeFlags & VULKAN_BUFFER_USAGE_MODE_GRAPHICS_STORAGE_READ_WRITE) {
        *stageFlags |= VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        *accessMask |= VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    }

    if (usageModeFlags & VULKAN_BUFFER_USAGE_MODE_COMPUTE_STORAGE_READ_WRITE) {
        *stageFlags |= VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        *accessMask |= VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    }
}

static void VULKAN_INTERNAL_BufferMemoryBarrier(
    VulkanRenderer *renderer,
    VulkanCommandBuffer *commandBuffer,
    VulkanBufferUsageModeFlags sourceUsageMode,
    VulkanBufferUsageModeFlags destinationUsageMode,
    VulkanBuffer *buffer)
{
    VkPipelineStageFlags srcStages = 0;
    VkPipelineStageFlags dstStages = 0;
    VkBufferMemoryBarrier memoryBarrier;

    memoryBarrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    memoryBarrier.pNext = NULL;
    memoryBarrier.srcAccessMask = 0;
    memoryBarrier.dstAccessMask = 0;
    memoryBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    memoryBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    memoryBarrier.buffer = buffer->buffer;
    memoryBarrier.offset = 0;
    memoryBarrier.size = buffer->size;

    VULKAN_INTERNAL_SetMemoryBarrierFlags(
        sourceUsageMode,
        &srcStages,
        &memoryBarrier.srcAccessMask);

    VULKAN_INTERNAL_SetMemoryBarrierFlags(
        destinationUsageMode,
        &dstStages,
        &memoryBarrier.dstAccessMask);

    renderer->vkCmdPipelineBarrier(
        commandBuffer->commandBuffer,
        srcStages,
        dstStages,
        0,
        0,
        NULL,
        1,
        &memoryBarrier,
        0,
        NULL);

    buffer->transitioned = true;
}

typedef struct VulkanImageBarrierBatch
{
    VkPipelineStageFlags srcStages;
    VkPipelineStageFlags dstStages;
    VkImageMemoryBarrier barriers[2 * MAX_COLOR_TARGET_BINDINGS + 1 + MAX_STORAGE_WRITE_TEXTURES];
    Uint32 count;
} VulkanImageBarrierBatch;

static bool VULKAN_INTERNAL_BuildTextureMemoryBarrier(
    VulkanRenderer *renderer,
    VulkanTextureUsageMode sourceUsageMode,
    VulkanTextureUsageMode destinationUsageMode,
    Uint32 baseLevel,
    Uint32 levelCount,
    Uint32 baseLayer,
    Uint32 layerCount,
    VulkanTexture *texture,
    VkPipelineStageFlags *outSrcStages,
    VkPipelineStageFlags *outDstStages,
    VkImageMemoryBarrier *outBarrier)
{
    VkPipelineStageFlags srcStages = 0;
    VkPipelineStageFlags dstStages = 0;

    outBarrier->sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    outBarrier->pNext = NULL;
    outBarrier->srcAccessMask = 0;
    outBarrier->dstAccessMask = 0;
    outBarrier->oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    outBarrier->newLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    outBarrier->srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    outBarrier->dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    outBarrier->image = texture->image;
    outBarrier->subresourceRange.aspectMask = texture->aspectFlags;
    outBarrier->subresourceRange.baseMipLevel = baseLevel;
    outBarrier->subresourceRange.levelCount = levelCount;
    outBarrier->subresourceRange.baseArrayLayer = baseLayer;
    outBarrier->subresourceRange.layerCount = layerCount;

    if (sourceUsageMode == VULKAN_TEXTURE_USAGE_MODE_UNINITIALIZED) {
        srcStages = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
        outBarrier->srcAccessMask = 0;
        outBarrier->oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    } else if (sourceUsageMode == VULKAN_TEXTURE_USAGE_MODE_COPY_SOURCE) {
        srcStages = VK_PIPELINE_STAGE_TRANSFER_BIT;
        outBarrier->srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        outBarrier->oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    } else if (sourceUsageMode == VULKAN_TEXTURE_USAGE_MODE_COPY_DESTINATION) {
        srcStages = VK_PIPELINE_STAGE_TRANSFER_BIT;
        outBarrier->srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        outBarrier->oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    } else if (sourceUsageMode == VULKAN_TEXTURE_USAGE_MODE_FOVEATION_MAP) {
        const bool density = (renderer->foveationState.caps.method == SDL_GPU_FOVEATIONMETHOD_FRAGMENT_DENSITY_MAP);
        srcStages = density ? VK_PIPELINE_STAGE_FRAGMENT_DENSITY_PROCESS_BIT_EXT : VK_PIPELINE_STAGE_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR;
        outBarrier->srcAccessMask = density ? VK_ACCESS_FRAGMENT_DENSITY_MAP_READ_BIT_EXT : VK_ACCESS_FRAGMENT_SHADING_RATE_ATTACHMENT_READ_BIT_KHR;
        outBarrier->oldLayout = density ? VK_IMAGE_LAYOUT_FRAGMENT_DENSITY_MAP_OPTIMAL_EXT : VK_IMAGE_LAYOUT_FRAGMENT_SHADING_RATE_ATTACHMENT_OPTIMAL_KHR;
    } else if (sourceUsageMode == VULKAN_TEXTURE_USAGE_MODE_SAMPLER) {
        srcStages = texture->samplerSrcStages;
        if (srcStages == 0 || SDL_GetAtomicInt(&texture->resourceTableRefCount) > 0) {
            srcStages |= VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        }
        if (texture->container != NULL && texture->container->usedAsVertexSampler) {
            srcStages |= VK_PIPELINE_STAGE_VERTEX_SHADER_BIT;
        }
        outBarrier->srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
        outBarrier->oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    } else if (sourceUsageMode == VULKAN_TEXTURE_USAGE_MODE_GRAPHICS_STORAGE_READ) {
        srcStages = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        outBarrier->srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
        outBarrier->oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    } else if (sourceUsageMode == VULKAN_TEXTURE_USAGE_MODE_GRAPHICS_STORAGE_READ_WRITE) {
        srcStages = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        outBarrier->srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        outBarrier->oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    } else if (sourceUsageMode == VULKAN_TEXTURE_USAGE_MODE_COMPUTE_STORAGE_READ) {
        srcStages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        outBarrier->srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
        outBarrier->oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    } else if (sourceUsageMode == VULKAN_TEXTURE_USAGE_MODE_COMPUTE_STORAGE_READ_WRITE) {
        srcStages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        outBarrier->srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        outBarrier->oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    } else if (sourceUsageMode == VULKAN_TEXTURE_USAGE_MODE_COLOR_ATTACHMENT) {
        srcStages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        outBarrier->srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        outBarrier->oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    } else if (sourceUsageMode == VULKAN_TEXTURE_USAGE_MODE_DEPTH_STENCIL_ATTACHMENT) {
        srcStages = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        outBarrier->srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        outBarrier->oldLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    } else {
        SDL_LogError(SDL_LOG_CATEGORY_GPU, "Unrecognized texture source barrier type!");
        return false;
    }

    if (destinationUsageMode == VULKAN_TEXTURE_USAGE_MODE_COPY_SOURCE) {
        dstStages = VK_PIPELINE_STAGE_TRANSFER_BIT;
        outBarrier->dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        outBarrier->newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    } else if (destinationUsageMode == VULKAN_TEXTURE_USAGE_MODE_COPY_DESTINATION) {
        dstStages = VK_PIPELINE_STAGE_TRANSFER_BIT;
        outBarrier->dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        outBarrier->newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    } else if (destinationUsageMode == VULKAN_TEXTURE_USAGE_MODE_FOVEATION_MAP) {
        const bool density = (renderer->foveationState.caps.method == SDL_GPU_FOVEATIONMETHOD_FRAGMENT_DENSITY_MAP);
        dstStages = density ? VK_PIPELINE_STAGE_FRAGMENT_DENSITY_PROCESS_BIT_EXT : VK_PIPELINE_STAGE_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR;
        outBarrier->dstAccessMask = density ? VK_ACCESS_FRAGMENT_DENSITY_MAP_READ_BIT_EXT : VK_ACCESS_FRAGMENT_SHADING_RATE_ATTACHMENT_READ_BIT_KHR;
        outBarrier->newLayout = density ? VK_IMAGE_LAYOUT_FRAGMENT_DENSITY_MAP_OPTIMAL_EXT : VK_IMAGE_LAYOUT_FRAGMENT_SHADING_RATE_ATTACHMENT_OPTIMAL_KHR;
    } else if (destinationUsageMode == VULKAN_TEXTURE_USAGE_MODE_SAMPLER) {
        const bool fromAttachment =
            (sourceUsageMode == VULKAN_TEXTURE_USAGE_MODE_COLOR_ATTACHMENT ||
             sourceUsageMode == VULKAN_TEXTURE_USAGE_MODE_DEPTH_STENCIL_ATTACHMENT);
        const bool inResourceTable = (SDL_GetAtomicInt(&texture->resourceTableRefCount) > 0);
        const bool usedInVertex = (texture->container != NULL && texture->container->usedAsVertexSampler);
        if (fromAttachment && !inResourceTable) {
            // Keep attachment-to-sampler transitions fragment-only unless the texture
            // has been observed in a vertex sampler binding or registered in a bindless
            // table. Note: usedAsVertexSampler is latched lazily on first vertex bind
            // (so a texture rendered and vertex-sampled on frame 0 gets VERTEX_SHADER_BIT
            // on subsequent frames), trading that first-use case for TBDR vertex/fragment
            // overlap on the vast majority of fragment-only attachments. Compute sampling
            // chains a visibility barrier in BindComputeSamplers/BindComputeResourceTable.
            dstStages = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
            if (usedInVertex) {
                dstStages |= VK_PIPELINE_STAGE_VERTEX_SHADER_BIT;
            }
        } else {
            dstStages = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        }
        outBarrier->dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        outBarrier->newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

        const bool fullTexture =
            (baseLevel == 0 && (levelCount == texture->levelCount || levelCount == VK_REMAINING_MIP_LEVELS) &&
             baseLayer == 0 && (layerCount == texture->layerCount || layerCount == VK_REMAINING_ARRAY_LAYERS));
        if (fullTexture) {
            texture->samplerSrcStages = dstStages;
        } else {
            texture->samplerSrcStages |= dstStages;
        }
        if ((dstStages & VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT) == 0) {
            texture->samplerMissingCompute = true;
        } else if (fullTexture) {
            texture->samplerMissingCompute = false;
        }
    } else if (destinationUsageMode == VULKAN_TEXTURE_USAGE_MODE_GRAPHICS_STORAGE_READ) {
        dstStages = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        outBarrier->dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        outBarrier->newLayout = VK_IMAGE_LAYOUT_GENERAL;
    } else if (destinationUsageMode == VULKAN_TEXTURE_USAGE_MODE_GRAPHICS_STORAGE_READ_WRITE) {
        dstStages = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        outBarrier->dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        outBarrier->newLayout = VK_IMAGE_LAYOUT_GENERAL;
    } else if (destinationUsageMode == VULKAN_TEXTURE_USAGE_MODE_COMPUTE_STORAGE_READ) {
        dstStages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        outBarrier->dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        outBarrier->newLayout = VK_IMAGE_LAYOUT_GENERAL;
    } else if (destinationUsageMode == VULKAN_TEXTURE_USAGE_MODE_COMPUTE_STORAGE_READ_WRITE) {
        dstStages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        outBarrier->dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        outBarrier->newLayout = VK_IMAGE_LAYOUT_GENERAL;
    } else if (destinationUsageMode == VULKAN_TEXTURE_USAGE_MODE_COLOR_ATTACHMENT) {
        dstStages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        outBarrier->dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        outBarrier->newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    } else if (destinationUsageMode == VULKAN_TEXTURE_USAGE_MODE_DEPTH_STENCIL_ATTACHMENT) {
        dstStages = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        outBarrier->dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        outBarrier->newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    } else if (destinationUsageMode == VULKAN_TEXTURE_USAGE_MODE_PRESENT) {
        dstStages = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
        outBarrier->dstAccessMask = 0;
        outBarrier->newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    } else {
        SDL_LogError(SDL_LOG_CATEGORY_GPU, "Unrecognized texture destination barrier type!");
        return false;
    }

    *outSrcStages = srcStages;
    *outDstStages = dstStages;
    return true;
}

static void VULKAN_INTERNAL_FlushImageBarrierBatch(
    VulkanRenderer *renderer,
    VulkanCommandBuffer *commandBuffer,
    VulkanImageBarrierBatch *batch)
{
    if (batch->count == 0) {
        return;
    }

    renderer->vkCmdPipelineBarrier(
        commandBuffer->commandBuffer,
        batch->srcStages,
        batch->dstStages,
        0,
        0,
        NULL,
        0,
        NULL,
        batch->count,
        batch->barriers);

    batch->srcStages = 0;
    batch->dstStages = 0;
    batch->count = 0;
}

static void VULKAN_INTERNAL_QueueTextureLayerRangeMemoryBarrier(
    VulkanRenderer *renderer,
    VulkanCommandBuffer *commandBuffer,
    VulkanImageBarrierBatch *batch,
    VulkanTextureUsageMode sourceUsageMode,
    VulkanTextureUsageMode destinationUsageMode,
    VulkanTexture *texture,
    Uint32 mipLevel,
    Uint32 baseLayer,
    Uint32 layerCount)
{
    VkPipelineStageFlags srcStages = 0;
    VkPipelineStageFlags dstStages = 0;
    VkImageMemoryBarrier barrier;

    if (texture->type == SDL_GPU_TEXTURETYPE_3D) {
        layerCount = VK_REMAINING_ARRAY_LAYERS;
    }

    if (!VULKAN_INTERNAL_BuildTextureMemoryBarrier(
            renderer,
            sourceUsageMode,
            destinationUsageMode,
            mipLevel,
            1,
            baseLayer,
            layerCount,
            texture,
            &srcStages,
            &dstStages,
            &barrier)) {
        return;
    }

    const VkPipelineStageFlags nonFragMask =
        VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    if (batch->count > 0 &&
        (batch->count == SDL_arraysize(batch->barriers) ||
         (batch->srcStages & nonFragMask) != (srcStages & nonFragMask) ||
         (batch->dstStages & nonFragMask) != (dstStages & nonFragMask))) {
        VULKAN_INTERNAL_FlushImageBarrierBatch(renderer, commandBuffer, batch);
    }

    batch->srcStages |= srcStages;
    batch->dstStages |= dstStages;
    batch->barriers[batch->count] = barrier;
    batch->count += 1;
}

static void VULKAN_INTERNAL_TextureMemoryBarrier(
    VulkanRenderer *renderer,
    VulkanCommandBuffer *commandBuffer,
    VulkanTextureUsageMode sourceUsageMode,
    VulkanTextureUsageMode destinationUsageMode,
    Uint32 baseLevel,
    Uint32 levelCount,
    Uint32 baseLayer,
    Uint32 layerCount,
    VulkanTexture *texture)
{
    VkPipelineStageFlags srcStages = 0;
    VkPipelineStageFlags dstStages = 0;
    VkImageMemoryBarrier memoryBarrier;

    if (!VULKAN_INTERNAL_BuildTextureMemoryBarrier(
            renderer,
            sourceUsageMode,
            destinationUsageMode,
            baseLevel,
            levelCount,
            baseLayer,
            layerCount,
            texture,
            &srcStages,
            &dstStages,
            &memoryBarrier)) {
        return;
    }

    renderer->vkCmdPipelineBarrier(
        commandBuffer->commandBuffer,
        srcStages,
        dstStages,
        0,
        0,
        NULL,
        0,
        NULL,
        1,
        &memoryBarrier);
}

// Transitions the entire texture with a single barrier call.
static void VULKAN_INTERNAL_FullTextureMemoryBarrier(
    VulkanRenderer *renderer,
    VulkanCommandBuffer *commandBuffer,
    VulkanTextureUsageMode sourceUsageMode,
    VulkanTextureUsageMode destinationUsageMode,
    VulkanTexture *texture)
{
    VULKAN_INTERNAL_TextureMemoryBarrier(
        renderer,
        commandBuffer,
        sourceUsageMode,
        destinationUsageMode,
        0,
        VK_REMAINING_MIP_LEVELS,
        0,
        VK_REMAINING_ARRAY_LAYERS,
        texture);
}

static void VULKAN_INTERNAL_TextureLayerRangeMemoryBarrier(
    VulkanRenderer *renderer,
    VulkanCommandBuffer *commandBuffer,
    VulkanTextureUsageMode sourceUsageMode,
    VulkanTextureUsageMode destinationUsageMode,
    VulkanTexture *texture,
    Uint32 mipLevel,
    Uint32 baseLayer,
    Uint32 layerCount)
{
    // VK_KHR_maintenance9 adds the ability to independently transition arbitrary subsets of slices in a 3D texture
    // but otherwise it is not necessarily supported by the driver.
    // As a workaround we have to transition the whole texture instead of just the subresource.
    // If VK_KHR_maintenance9 becomes widely supported, this can be removed.
    // See https://docs.vulkan.org/features/latest/features/proposals/VK_KHR_maintenance9.html#_barriers_with_2d_array_compatible_3d_images
    if (texture->type == SDL_GPU_TEXTURETYPE_3D) {
        layerCount = VK_REMAINING_ARRAY_LAYERS;
    }

    VULKAN_INTERNAL_TextureMemoryBarrier(
        renderer,
        commandBuffer,
        sourceUsageMode,
        destinationUsageMode,
        mipLevel,
        1,
        baseLayer,
        layerCount,
        texture);
}

static void VULKAN_INTERNAL_TextureSubresourceMemoryBarrier(
    VulkanRenderer *renderer,
    VulkanCommandBuffer *commandBuffer,
    VulkanTextureUsageMode sourceUsageMode,
    VulkanTextureUsageMode destinationUsageMode,
    VulkanTextureSubresource *textureSubresource)
{
    VULKAN_INTERNAL_TextureLayerRangeMemoryBarrier(
        renderer,
        commandBuffer,
        sourceUsageMode,
        destinationUsageMode,
        textureSubresource->parent,
        textureSubresource->level,
        textureSubresource->layer,
        1);
}

static VulkanBufferUsageModeFlags VULKAN_INTERNAL_DefaultBufferUsageMode(
    VulkanBuffer *buffer)
{
    VulkanBufferUsageModeFlags flags = 0;

    if (buffer->usage & SDL_GPU_BUFFERUSAGE_VERTEX) {
        flags |= VULKAN_BUFFER_USAGE_MODE_VERTEX_READ;
    }
    if (buffer->usage & SDL_GPU_BUFFERUSAGE_INDEX) {
        flags |= VULKAN_BUFFER_USAGE_MODE_INDEX_READ;
    }
    if (buffer->usage & SDL_GPU_BUFFERUSAGE_INDIRECT) {
        flags |= VULKAN_BUFFER_USAGE_MODE_INDIRECT;
    }
    if (buffer->usage & SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ) {
        flags |= VULKAN_BUFFER_USAGE_MODE_GRAPHICS_STORAGE_READ;
    }
    if (buffer->usage & SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_READ) {
        flags |= VULKAN_BUFFER_USAGE_MODE_COMPUTE_STORAGE_READ;
    }
    if (buffer->usage & SDL_GPU_BUFFERUSAGE_QUERY) {
        flags |= VULKAN_BUFFER_USAGE_MODE_COPY_SOURCE;
    }

    // If no read flags are set, read-write can be the default.
    if (!flags && buffer->usage & SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_WRITE) {
        flags |= VULKAN_BUFFER_USAGE_MODE_GRAPHICS_STORAGE_READ_WRITE;
    }

    if (!flags && buffer->usage & SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_WRITE) {
        flags = VULKAN_BUFFER_USAGE_MODE_COMPUTE_STORAGE_READ_WRITE;
    }

    if (!flags) {
        SDL_LogError(SDL_LOG_CATEGORY_GPU, "Buffer has no default usage mode!");
        return VULKAN_BUFFER_USAGE_MODE_VERTEX_READ;
    }

    return flags;
}

static VulkanTextureUsageMode VULKAN_INTERNAL_DefaultTextureUsageMode(
    VulkanTexture *texture)
{
    // NOTE: order matters here!
    // NOTE: graphics storage bits and sampler bit are mutually exclusive!

    if (texture->foveationMap) {
        return VULKAN_TEXTURE_USAGE_MODE_FOVEATION_MAP;
    }

    if (texture->usage & SDL_GPU_TEXTUREUSAGE_SAMPLER) {
        return VULKAN_TEXTURE_USAGE_MODE_SAMPLER;
    } else if (texture->usage & SDL_GPU_TEXTUREUSAGE_GRAPHICS_STORAGE_READ) {
        return VULKAN_TEXTURE_USAGE_MODE_GRAPHICS_STORAGE_READ;
    } else if (texture->usage & SDL_GPU_TEXTUREUSAGE_GRAPHICS_STORAGE_WRITE) {
        return VULKAN_TEXTURE_USAGE_MODE_GRAPHICS_STORAGE_READ_WRITE;
    } else if (texture->usage & SDL_GPU_TEXTUREUSAGE_GRAPHICS_STORAGE_SIMULTANEOUS_READ_WRITE) {
        return VULKAN_TEXTURE_USAGE_MODE_GRAPHICS_STORAGE_READ_WRITE;
    } else if (texture->usage & SDL_GPU_TEXTUREUSAGE_COLOR_TARGET) {
        return VULKAN_TEXTURE_USAGE_MODE_COLOR_ATTACHMENT;
    } else if (texture->usage & SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET) {
        return VULKAN_TEXTURE_USAGE_MODE_DEPTH_STENCIL_ATTACHMENT;
    } else if (texture->usage & SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_READ) {
        return VULKAN_TEXTURE_USAGE_MODE_COMPUTE_STORAGE_READ;
    } else if (texture->usage & SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE) {
        return VULKAN_TEXTURE_USAGE_MODE_COMPUTE_STORAGE_READ_WRITE;
    } else if (texture->usage & SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_SIMULTANEOUS_READ_WRITE) {
        return VULKAN_TEXTURE_USAGE_MODE_COMPUTE_STORAGE_READ_WRITE;
    } else {
        SDL_LogError(SDL_LOG_CATEGORY_GPU, "Texture has no default usage mode!");
        return VULKAN_TEXTURE_USAGE_MODE_SAMPLER;
    }
}

static void VULKAN_INTERNAL_BufferTransitionFromDefaultUsage(
    VulkanRenderer *renderer,
    VulkanCommandBuffer *commandBuffer,
    VulkanBufferUsageModeFlags destinationUsageMode,
    VulkanBuffer *buffer)
{
    VULKAN_INTERNAL_BufferMemoryBarrier(
        renderer,
        commandBuffer,
        VULKAN_INTERNAL_DefaultBufferUsageMode(buffer),
        destinationUsageMode,
        buffer);
}

static void VULKAN_INTERNAL_BufferTransitionToDefaultUsage(
    VulkanRenderer *renderer,
    VulkanCommandBuffer *commandBuffer,
    VulkanBufferUsageModeFlags sourceUsageMode,
    VulkanBuffer *buffer)
{
    VULKAN_INTERNAL_BufferMemoryBarrier(
        renderer,
        commandBuffer,
        sourceUsageMode,
        VULKAN_INTERNAL_DefaultBufferUsageMode(buffer),
        buffer);
}

static void VULKAN_INTERNAL_TextureSubresourceTransitionFromDefaultUsage(
    VulkanRenderer *renderer,
    VulkanCommandBuffer *commandBuffer,
    VulkanTextureUsageMode destinationUsageMode,
    VulkanTextureSubresource *textureSubresource)
{
    VULKAN_INTERNAL_TextureSubresourceMemoryBarrier(
        renderer,
        commandBuffer,
        VULKAN_INTERNAL_DefaultTextureUsageMode(textureSubresource->parent),
        destinationUsageMode,
        textureSubresource);
}

static void VULKAN_INTERNAL_TextureTransitionFromDefaultUsage(
    VulkanRenderer *renderer,
    VulkanCommandBuffer *commandBuffer,
    VulkanTextureUsageMode destinationUsageMode,
    VulkanTexture *texture)
{
    VULKAN_INTERNAL_FullTextureMemoryBarrier(
        renderer,
        commandBuffer,
        VULKAN_INTERNAL_DefaultTextureUsageMode(texture),
        destinationUsageMode,
        texture);
}

static void VULKAN_INTERNAL_TextureSubresourceTransitionToDefaultUsage(
    VulkanRenderer *renderer,
    VulkanCommandBuffer *commandBuffer,
    VulkanTextureUsageMode sourceUsageMode,
    VulkanTextureSubresource *textureSubresource)
{
    VULKAN_INTERNAL_TextureSubresourceMemoryBarrier(
        renderer,
        commandBuffer,
        sourceUsageMode,
        VULKAN_INTERNAL_DefaultTextureUsageMode(textureSubresource->parent),
        textureSubresource);
}

static void VULKAN_INTERNAL_TextureTransitionToDefaultUsage(
    VulkanRenderer *renderer,
    VulkanCommandBuffer *commandBuffer,
    VulkanTextureUsageMode sourceUsageMode,
    VulkanTexture *texture)
{
    VULKAN_INTERNAL_FullTextureMemoryBarrier(
        renderer,
        commandBuffer,
        sourceUsageMode,
        VULKAN_INTERNAL_DefaultTextureUsageMode(texture),
        texture);
}

// Resource Disposal

static void VULKAN_INTERNAL_ReleaseFramebuffer(
    VulkanRenderer *renderer,
    VulkanFramebuffer *framebuffer)
{
    SDL_LockMutex(renderer->disposeLock);

    EXPAND_ARRAY_IF_NEEDED(
        renderer->framebuffersToDestroy,
        VulkanFramebuffer *,
        renderer->framebuffersToDestroyCount + 1,
        renderer->framebuffersToDestroyCapacity,
        renderer->framebuffersToDestroyCapacity * 2);

    renderer->framebuffersToDestroy[renderer->framebuffersToDestroyCount] = framebuffer;
    renderer->framebuffersToDestroyCount += 1;

    SDL_UnlockMutex(renderer->disposeLock);
}

static void VULKAN_INTERNAL_DestroyFramebuffer(
    VulkanRenderer *renderer,
    VulkanFramebuffer *framebuffer)
{
    renderer->vkDestroyFramebuffer(
        renderer->logicalDevice,
        framebuffer->framebuffer,
        NULL);

    SDL_free(framebuffer);
}

typedef struct CheckOneFramebufferForRemovalData
{
    Uint32 keysToRemoveCapacity;
    Uint32 keysToRemoveCount;
    FramebufferHashTableKey **keysToRemove;
    VkImageView view;
} CheckOneFramebufferForRemovalData;

static bool SDLCALL CheckOneFramebufferForRemoval(void *userdata, const SDL_HashTable *table, const void *vkey, const void *vvalue)
{
    CheckOneFramebufferForRemovalData *data = (CheckOneFramebufferForRemovalData *) userdata;
    FramebufferHashTableKey *key = (FramebufferHashTableKey *) vkey;
    VkImageView view = data->view;
    bool remove = false;

    for (Uint32 i = 0; i < key->numColorTargets; i += 1) {
        if (key->colorAttachmentViews[i] == view) {
            remove = true;
        }
    }
    for (Uint32 i = 0; i < key->numResolveAttachments; i += 1) {
        if (key->resolveAttachmentViews[i] == view) {
            remove = true;
        }
    }
    if (key->depthStencilAttachmentView == view || key->foveationView == view) {
        remove = true;
    }

    if (remove) {
        if (data->keysToRemoveCount == data->keysToRemoveCapacity) {
            data->keysToRemoveCapacity *= 2;
            void *ptr = SDL_realloc(data->keysToRemove, data->keysToRemoveCapacity * sizeof(FramebufferHashTableKey *));
            if (!ptr) {
                return false;  // ugh, stop iterating. We're in trouble.
            }
            data->keysToRemove = (FramebufferHashTableKey **) ptr;
        }
        data->keysToRemove[data->keysToRemoveCount] = key;
        data->keysToRemoveCount++;
    }

    return true;  // keep iterating.
}

static void VULKAN_INTERNAL_RemoveFramebuffersContainingView(
    VulkanRenderer *renderer,
    VkImageView view)
{
    // Can't remove while iterating!

    CheckOneFramebufferForRemovalData data = { 8, 0, NULL, view };
    data.keysToRemove = (FramebufferHashTableKey **) SDL_malloc(data.keysToRemoveCapacity * sizeof(FramebufferHashTableKey *));
    if (!data.keysToRemove) {
        return;  // uhoh.
    }

    SDL_LockMutex(renderer->framebufferFetchLock);

    SDL_IterateHashTable(renderer->framebufferHashTable, CheckOneFramebufferForRemoval, &data);

    for (Uint32 i = 0; i < data.keysToRemoveCount; i += 1) {
        SDL_RemoveFromHashTable(renderer->framebufferHashTable, (void *)data.keysToRemove[i]);
    }

    SDL_UnlockMutex(renderer->framebufferFetchLock);

    SDL_free(data.keysToRemove);
}

static void VULKAN_INTERNAL_DestroyTexture(
    VulkanRenderer *renderer,
    VulkanTexture *texture)
{
    // Clean up subresources
    for (Uint32 subresourceIndex = 0; subresourceIndex < texture->subresourceCount; subresourceIndex += 1) {
        if (texture->subresources[subresourceIndex].renderTargetViews != NULL) {
            for (Uint32 depthIndex = 0; depthIndex < texture->depth; depthIndex += 1) {
                VULKAN_INTERNAL_RemoveFramebuffersContainingView(
                    renderer,
                    texture->subresources[subresourceIndex].renderTargetViews[depthIndex]);
            }

            for (Uint32 depthIndex = 0; depthIndex < texture->depth; depthIndex += 1) {
                renderer->vkDestroyImageView(
                    renderer->logicalDevice,
                    texture->subresources[subresourceIndex].renderTargetViews[depthIndex],
                    NULL);
            }
            SDL_free(texture->subresources[subresourceIndex].renderTargetViews);
        }

        if (texture->subresources[subresourceIndex].computeWriteView != VK_NULL_HANDLE) {
            renderer->vkDestroyImageView(
                renderer->logicalDevice,
                texture->subresources[subresourceIndex].computeWriteView,
                NULL);
        }

        if (texture->subresources[subresourceIndex].depthStencilView != VK_NULL_HANDLE) {
            VULKAN_INTERNAL_RemoveFramebuffersContainingView(
                renderer,
                texture->subresources[subresourceIndex].depthStencilView);
            renderer->vkDestroyImageView(
                renderer->logicalDevice,
                texture->subresources[subresourceIndex].depthStencilView,
                NULL);
        }
    }

    SDL_free(texture->subresources);

    if (texture->computeWriteArrayViews != NULL) {
        for (Uint32 mip = 0; mip < texture->levelCount; mip += 1) {
            if (texture->computeWriteArrayViews[mip] != VK_NULL_HANDLE) {
                renderer->vkDestroyImageView(
                    renderer->logicalDevice,
                    texture->computeWriteArrayViews[mip],
                    NULL);
            }
        }
        SDL_free(texture->computeWriteArrayViews);
    }

    for (Uint32 i = 0; i < texture->layeredAttachmentViewCount; i += 1) {
        VULKAN_INTERNAL_RemoveFramebuffersContainingView(renderer, texture->layeredAttachmentViews[i].view);
        renderer->vkDestroyImageView(renderer->logicalDevice, texture->layeredAttachmentViews[i].view, NULL);
    }
    SDL_free(texture->layeredAttachmentViews);
    if (texture->fullView) {
        if (texture->foveationMap) {
            VULKAN_INTERNAL_RemoveFramebuffersContainingView(renderer, texture->fullView);
        }
        renderer->vkDestroyImageView(
            renderer->logicalDevice,
            texture->fullView,
            NULL);
    }

    /* Don't free an externally managed VkImage (e.g. XR swapchain images) */
    if (texture->image && !texture->externallyManaged) {
        renderer->vkDestroyImage(
            renderer->logicalDevice,
            texture->image,
            NULL);
    }

    if (texture->usedRegion) {
        VULKAN_INTERNAL_RemoveMemoryUsedRegion(
            renderer,
            texture->usedRegion);
    }

    SDL_free(texture);
}

static void VULKAN_INTERNAL_DestroyBuffer(
    VulkanRenderer *renderer,
    VulkanBuffer *buffer)
{
    renderer->vkDestroyBuffer(
        renderer->logicalDevice,
        buffer->buffer,
        NULL);

    VULKAN_INTERNAL_RemoveMemoryUsedRegion(
        renderer,
        buffer->usedRegion);

    SDL_free(buffer);
}

static void VULKAN_INTERNAL_DestroyCommandPool(
    VulkanRenderer *renderer,
    VulkanCommandPool *commandPool)
{
    Uint32 i;
    VulkanCommandBuffer *commandBuffer;

    renderer->vkDestroyCommandPool(
        renderer->logicalDevice,
        commandPool->commandPool,
        NULL);

    for (i = 0; i < commandPool->inactiveCommandBufferCount; i += 1) {
        commandBuffer = commandPool->inactiveCommandBuffers[i];

        SDL_free(commandBuffer->presentDatas);
        SDL_free(commandBuffer->waitSemaphores);
        SDL_free(commandBuffer->signalSemaphores);
        SDL_free(commandBuffer->usedBuffers);
        SDL_free(commandBuffer->buffersUsedInPendingTransfers);
        SDL_free(commandBuffer->usedTextures);
        SDL_free(commandBuffer->texturesUsedInPendingTransfers);
        SDL_free(commandBuffer->usedSamplers);
        SDL_free(commandBuffer->usedTimestampQueryPools);
        SDL_free(commandBuffer->usedResourceTables);
        SDL_free(commandBuffer->usedAccelerationStructures);
        SDL_free(commandBuffer->transientRTStagingBuffers);
        for (Uint32 j = 0; j < commandBuffer->asCompactionQueryPoolCount; j += 1) {
            if (commandBuffer->asCompactionQueryPools[j] != VK_NULL_HANDLE) {
                renderer->vkDestroyQueryPool(
                    renderer->logicalDevice,
                    commandBuffer->asCompactionQueryPools[j],
                    NULL);
            }
        }
        SDL_free(commandBuffer->asCompactionQueryPools);
        SDL_free(commandBuffer->asCompactionQueryPoolCapacities);
        SDL_free(commandBuffer->usedGraphicsPipelines);
        SDL_free(commandBuffer->usedComputePipelines);
        SDL_free(commandBuffer->usedFramebuffers);
        SDL_free(commandBuffer->usedUniformBuffers);
        SDL_GPU_FreePreSubmitCallbacks((SDL_GPUCommandBuffer *)commandBuffer);

        if (commandBuffer->occlusionQueryPool) {
            renderer->vkDestroyQueryPool(
                renderer->logicalDevice,
                commandBuffer->occlusionQueryPool,
                NULL);
        }

        if (commandBuffer->timestampQueryPool) {
            renderer->vkDestroyQueryPool(
                renderer->logicalDevice,
                commandBuffer->timestampQueryPool,
                NULL);
        }

        SDL_free(commandBuffer);
    }

    SDL_free(commandPool->inactiveCommandBuffers);
    SDL_free(commandPool);
}

static void VULKAN_INTERNAL_DestroyDescriptorSetLayout(
    VulkanRenderer *renderer,
    DescriptorSetLayout *layout)
{
    if (layout == NULL) {
        return;
    }

    if (layout->descriptorSetLayout != VK_NULL_HANDLE) {
        renderer->vkDestroyDescriptorSetLayout(
            renderer->logicalDevice,
            layout->descriptorSetLayout,
            NULL);
    }

    SDL_free(layout);
}

static void VULKAN_INTERNAL_DestroyGraphicsPipeline(
    VulkanRenderer *renderer,
    VulkanGraphicsPipeline *graphicsPipeline)
{
    renderer->vkDestroyPipeline(
        renderer->logicalDevice,
        graphicsPipeline->pipeline,
        NULL);

    (void)SDL_AtomicDecRef(&graphicsPipeline->vertexShader->referenceCount);
    (void)SDL_AtomicDecRef(&graphicsPipeline->fragmentShader->referenceCount);

    SDL_free(graphicsPipeline);
}

static void VULKAN_INTERNAL_DestroyComputePipeline(
    VulkanRenderer *renderer,
    VulkanComputePipeline *computePipeline)
{
    if (computePipeline->pipeline != VK_NULL_HANDLE) {
        renderer->vkDestroyPipeline(
            renderer->logicalDevice,
            computePipeline->pipeline,
            NULL);
    }

    if (computePipeline->shaderModule != VK_NULL_HANDLE) {
        renderer->vkDestroyShaderModule(
            renderer->logicalDevice,
            computePipeline->shaderModule,
            NULL);
    }

    SDL_free(computePipeline);
}

static void VULKAN_INTERNAL_DestroyShader(
    VulkanRenderer *renderer,
    VulkanShader *vulkanShader)
{
    renderer->vkDestroyShaderModule(
        renderer->logicalDevice,
        vulkanShader->shaderModule,
        NULL);

    SDL_free(vulkanShader->entrypointName);
    SDL_free(vulkanShader);
}

static void VULKAN_INTERNAL_DestroySampler(
    VulkanRenderer *renderer,
    VulkanSampler *vulkanSampler)
{
    renderer->vkDestroySampler(
        renderer->logicalDevice,
        vulkanSampler->sampler,
        NULL);

    SDL_free(vulkanSampler);
}

static void VULKAN_INTERNAL_DestroySwapchainImage(
    VulkanRenderer *renderer,
    WindowData *windowData)
{
    Uint32 i;

    if (windowData == NULL) {
        return;
    }

    for (i = 0; i < windowData->imageCount; i += 1) {
        VulkanTexture *swapchainTexture = windowData->textureContainers[i].activeTexture;
        for (Uint32 j = 0; j < swapchainTexture->layeredAttachmentViewCount; j += 1) {
            VULKAN_INTERNAL_RemoveFramebuffersContainingView(renderer, swapchainTexture->layeredAttachmentViews[j].view);
            renderer->vkDestroyImageView(renderer->logicalDevice, swapchainTexture->layeredAttachmentViews[j].view, NULL);
        }
        SDL_free(swapchainTexture->layeredAttachmentViews);
        VULKAN_INTERNAL_RemoveFramebuffersContainingView(
            renderer,
            swapchainTexture->subresources[0].renderTargetViews[0]);
        renderer->vkDestroyImageView(
            renderer->logicalDevice,
            swapchainTexture->subresources[0].renderTargetViews[0],
            NULL);
        SDL_free(swapchainTexture->subresources[0].renderTargetViews);
        SDL_free(swapchainTexture->subresources);
        SDL_free(swapchainTexture);
    }

    SDL_free(windowData->textureContainers);
    windowData->textureContainers = NULL;

    for (i = 0; i < MAX_FRAMES_IN_FLIGHT; i += 1) {
        if (windowData->imageAvailableSemaphore[i]) {
            renderer->vkDestroySemaphore(
                renderer->logicalDevice,
                windowData->imageAvailableSemaphore[i],
                NULL);
            windowData->imageAvailableSemaphore[i] = VK_NULL_HANDLE;
        }
    }
    for (i = 0; i < windowData->imageCount; i += 1) {
        if (windowData->renderFinishedSemaphore[i]) {
            renderer->vkDestroySemaphore(
                renderer->logicalDevice,
                windowData->renderFinishedSemaphore[i],
                NULL);
            windowData->renderFinishedSemaphore[i] = VK_NULL_HANDLE;
        }
    }
    SDL_free(windowData->renderFinishedSemaphore);
    windowData->renderFinishedSemaphore = NULL;

    windowData->imageCount = 0;
}

static void VULKAN_INTERNAL_DestroySwapchain(
    VulkanRenderer *renderer,
    WindowData *windowData)
{
    if (windowData == NULL) {
        return;
    }

    VULKAN_INTERNAL_DestroySwapchainImage(renderer, windowData);

    if (windowData->swapchain) {
        renderer->vkDestroySwapchainKHR(
            renderer->logicalDevice,
            windowData->swapchain,
            NULL);
        windowData->swapchain = VK_NULL_HANDLE;
    }
}

static void VULKAN_INTERNAL_DestroyGraphicsPipelineResourceLayout(
    VulkanRenderer *renderer,
    VulkanGraphicsPipelineResourceLayout *resourceLayout)
{
    if (resourceLayout->pipelineLayout != VK_NULL_HANDLE) {
        renderer->vkDestroyPipelineLayout(
            renderer->logicalDevice,
            resourceLayout->pipelineLayout,
            NULL);
    }

    SDL_free(resourceLayout);
}

static void VULKAN_INTERNAL_DestroyComputePipelineResourceLayout(
    VulkanRenderer *renderer,
    VulkanComputePipelineResourceLayout *resourceLayout)
{
    if (resourceLayout->pipelineLayout != VK_NULL_HANDLE) {
        renderer->vkDestroyPipelineLayout(
            renderer->logicalDevice,
            resourceLayout->pipelineLayout,
            NULL);
    }

    SDL_free(resourceLayout);
}

static void VULKAN_INTERNAL_DestroyDescriptorSetCache(
    VulkanRenderer *renderer,
    DescriptorSetCache *descriptorSetCache)
{
    for (Uint32 i = 0; i < descriptorSetCache->poolCount; i += 1) {
        for (Uint32 j = 0; j < descriptorSetCache->pools[i].poolCount; j += 1) {
            renderer->vkDestroyDescriptorPool(
                renderer->logicalDevice,
                descriptorSetCache->pools[i].descriptorPools[j],
                NULL);
        }
        SDL_free(descriptorSetCache->pools[i].descriptorSets);
        SDL_free(descriptorSetCache->pools[i].descriptorPools);
    }
    SDL_free(descriptorSetCache->pools);
    SDL_free(descriptorSetCache);
}

// Hashtable functions

static Uint32 SDLCALL VULKAN_INTERNAL_GraphicsPipelineResourceLayoutHashFunction(void *userdata, const void *key)
{
    GraphicsPipelineResourceLayoutHashTableKey *hashTableKey = (GraphicsPipelineResourceLayoutHashTableKey *)key;
    /* The algorithm for this hashing function
     * is taken from Josh Bloch's "Effective Java".
     * (https://stackoverflow.com/a/113600/12492383)
     */
    const Uint32 hashFactor = 31;
    Uint32 result = 1;
    result = result * hashFactor + hashTableKey->vertexSamplerCount;
    result = result * hashFactor + hashTableKey->vertexStorageBufferCount;
    result = result * hashFactor + hashTableKey->vertexStorageTextureCount;
    result = result * hashFactor + hashTableKey->vertexWriteStorageBufferCount;
    result = result * hashFactor + hashTableKey->vertexWriteStorageTextureCount;
    result = result * hashFactor + hashTableKey->vertexUniformBufferCount;
    result = result * hashFactor + hashTableKey->fragmentSamplerCount;
    result = result * hashFactor + hashTableKey->fragmentStorageBufferCount;
    result = result * hashFactor + hashTableKey->fragmentStorageTextureCount;
    result = result * hashFactor + hashTableKey->fragmentWriteStorageBufferCount;
    result = result * hashFactor + hashTableKey->fragmentWriteStorageTextureCount;
    result = result * hashFactor + hashTableKey->fragmentUniformBufferCount;
    result = result * hashFactor + hashTableKey->fragmentSubsampledSamplerMask;
    result = result * hashFactor + hashTableKey->fragmentSubsampledNearestMask;
    result = result * hashFactor + hashTableKey->fragmentSubsampledCoarseMask;
    return result;
}
static bool SDLCALL VULKAN_INTERNAL_GraphicsPipelineResourceLayoutHashKeyMatch(void *userdata, const void *aKey, const void *bKey)
{
    return SDL_memcmp(aKey, bKey, sizeof(GraphicsPipelineResourceLayoutHashTableKey)) == 0;
}
static void SDLCALL VULKAN_INTERNAL_GraphicsPipelineResourceLayoutHashDestroy(void *userdata, const void *key, const void *value)
{
    VulkanRenderer *renderer = (VulkanRenderer *)userdata;
    VulkanGraphicsPipelineResourceLayout *resourceLayout = (VulkanGraphicsPipelineResourceLayout *)value;
    VULKAN_INTERNAL_DestroyGraphicsPipelineResourceLayout(renderer, resourceLayout);
    SDL_free((void *)key);
}

static Uint32 SDLCALL VULKAN_INTERNAL_ComputePipelineResourceLayoutHashFunction(void *userdata, const void *key)
{
    ComputePipelineResourceLayoutHashTableKey *hashTableKey = (ComputePipelineResourceLayoutHashTableKey *)key;
    /* The algorithm for this hashing function
     * is taken from Josh Bloch's "Effective Java".
     * (https://stackoverflow.com/a/113600/12492383)
     */
    const Uint32 hashFactor = 31;
    Uint32 result = 1;
    result = result * hashFactor + hashTableKey->samplerCount;
    result = result * hashFactor + hashTableKey->readonlyStorageTextureCount;
    result = result * hashFactor + hashTableKey->readonlyStorageBufferCount;
    result = result * hashFactor + hashTableKey->readWriteStorageTextureCount;
    result = result * hashFactor + hashTableKey->readWriteStorageBufferCount;
    result = result * hashFactor + hashTableKey->uniformBufferCount;
    result = result * hashFactor + hashTableKey->subsampledSamplerMask;
    result = result * hashFactor + hashTableKey->subsampledNearestMask;
    result = result * hashFactor + hashTableKey->subsampledCoarseMask;
    return result;
}

static bool SDLCALL VULKAN_INTERNAL_ComputePipelineResourceLayoutHashKeyMatch(void *userdata, const void *aKey, const void *bKey)
{
    return SDL_memcmp(aKey, bKey, sizeof(ComputePipelineResourceLayoutHashTableKey)) == 0;
}

static void SDLCALL VULKAN_INTERNAL_ComputePipelineResourceLayoutHashDestroy(void *userdata, const void *key, const void *value)
{
    VulkanRenderer *renderer = (VulkanRenderer *)userdata;
    VulkanComputePipelineResourceLayout *resourceLayout = (VulkanComputePipelineResourceLayout *)value;
    VULKAN_INTERNAL_DestroyComputePipelineResourceLayout(renderer, resourceLayout);
    SDL_free((void *)key);
}

static Uint32 SDLCALL VULKAN_INTERNAL_DescriptorSetLayoutHashFunction(void *userdata, const void *key)
{
    DescriptorSetLayoutHashTableKey *hashTableKey = (DescriptorSetLayoutHashTableKey *)key;

    /* The algorithm for this hashing function
     * is taken from Josh Bloch's "Effective Java".
     * (https://stackoverflow.com/a/113600/12492383)
     */
    const Uint32 hashFactor = 31;
    Uint32 result = 1;
    result = result * hashFactor + hashTableKey->shaderStage;
    result = result * hashFactor + hashTableKey->samplerCount;
    result = result * hashFactor + hashTableKey->storageTextureCount;
    result = result * hashFactor + hashTableKey->storageBufferCount;
    result = result * hashFactor + hashTableKey->subsampledSamplerMask;
    result = result * hashFactor + hashTableKey->subsampledNearestMask;
    result = result * hashFactor + hashTableKey->subsampledCoarseMask;
    result = result * hashFactor + hashTableKey->writeStorageTextureCount;
    result = result * hashFactor + hashTableKey->writeStorageBufferCount;
    result = result * hashFactor + hashTableKey->uniformBufferCount;
    return result;
}

static bool SDLCALL VULKAN_INTERNAL_DescriptorSetLayoutHashKeyMatch(void *userdata, const void *aKey, const void *bKey)
{
    return SDL_memcmp(aKey, bKey, sizeof(DescriptorSetLayoutHashTableKey)) == 0;
}

static void SDLCALL VULKAN_INTERNAL_DescriptorSetLayoutHashDestroy(void *userdata, const void *key, const void *value)
{
    VulkanRenderer *renderer = (VulkanRenderer *)userdata;
    DescriptorSetLayout *layout = (DescriptorSetLayout *)value;
    VULKAN_INTERNAL_DestroyDescriptorSetLayout(renderer, layout);
    SDL_free((void *)key);
}

static Uint32 SDLCALL VULKAN_INTERNAL_CommandPoolHashFunction(void *userdata, const void *key)
{
    return (Uint32)((CommandPoolHashTableKey *)key)->threadID;
}

static bool SDLCALL VULKAN_INTERNAL_CommandPoolHashKeyMatch(void *userdata, const void *aKey, const void *bKey)
{
    CommandPoolHashTableKey *a = (CommandPoolHashTableKey *)aKey;
    CommandPoolHashTableKey *b = (CommandPoolHashTableKey *)bKey;
    return a->threadID == b->threadID;
}

static void SDLCALL VULKAN_INTERNAL_CommandPoolHashDestroy(void *userdata, const void *key, const void *value)
{
    VulkanRenderer *renderer = (VulkanRenderer *)userdata;
    VulkanCommandPool *pool = (VulkanCommandPool *)value;
    VULKAN_INTERNAL_DestroyCommandPool(renderer, pool);
    SDL_free((void *)key);
}

static Uint32 SDLCALL VULKAN_INTERNAL_RenderPassHashFunction(void *userdata, const void *key)
{
    RenderPassHashTableKey *hashTableKey = (RenderPassHashTableKey *)key;

    /* The algorithm for this hashing function
     * is taken from Josh Bloch's "Effective Java".
     * (https://stackoverflow.com/a/113600/12492383)
     */
    const Uint32 hashFactor = 31;
    Uint32 result = 1;

    for (Uint32 i = 0; i < hashTableKey->numColorTargets; i += 1) {
        result = result * hashFactor + hashTableKey->colorTargetDescriptions[i].loadOp;
        result = result * hashFactor + hashTableKey->colorTargetDescriptions[i].storeOp;
        result = result * hashFactor + hashTableKey->colorTargetDescriptions[i].format;
    }

    for (Uint32 i = 0; i < hashTableKey->numResolveTargets; i += 1) {
        result = result * hashFactor + hashTableKey->resolveTargetFormats[i];
    }

    result = result * hashFactor + hashTableKey->depthStencilTargetDescription.loadOp;
    result = result * hashFactor + hashTableKey->depthStencilTargetDescription.storeOp;
    result = result * hashFactor + hashTableKey->depthStencilTargetDescription.stencilLoadOp;
    result = result * hashFactor + hashTableKey->depthStencilTargetDescription.stencilStoreOp;
    result = result * hashFactor + hashTableKey->depthStencilTargetDescription.format;

    result = result * hashFactor + hashTableKey->sampleCount;
    result = result * hashFactor + hashTableKey->viewMask;
    result = result * hashFactor + hashTableKey->foveated;

    return result;
}

static bool SDLCALL VULKAN_INTERNAL_RenderPassHashKeyMatch(void *userdata, const void *aKey, const void *bKey)
{
    RenderPassHashTableKey *a = (RenderPassHashTableKey *)aKey;
    RenderPassHashTableKey *b = (RenderPassHashTableKey *)bKey;

    if (a->numColorTargets != b->numColorTargets) {
        return 0;
    }

    if (a->numResolveTargets != b->numResolveTargets) {
        return 0;
    }

    if (a->sampleCount != b->sampleCount || a->viewMask != b->viewMask || a->foveated != b->foveated) {
        return 0;
    }

    for (Uint32 i = 0; i < a->numColorTargets; i += 1) {
        if (a->colorTargetDescriptions[i].format != b->colorTargetDescriptions[i].format) {
            return 0;
        }

        if (a->colorTargetDescriptions[i].loadOp != b->colorTargetDescriptions[i].loadOp) {
            return 0;
        }

        if (a->colorTargetDescriptions[i].storeOp != b->colorTargetDescriptions[i].storeOp) {
            return 0;
        }
    }

    for (Uint32 i = 0; i < a->numResolveTargets; i += 1) {
        if (a->resolveTargetFormats[i] != b->resolveTargetFormats[i]) {
            return 0;
        }
    }

    if (a->depthStencilTargetDescription.format != b->depthStencilTargetDescription.format) {
        return 0;
    }

    if (a->depthStencilTargetDescription.loadOp != b->depthStencilTargetDescription.loadOp) {
        return 0;
    }

    if (a->depthStencilTargetDescription.storeOp != b->depthStencilTargetDescription.storeOp) {
        return 0;
    }

    if (a->depthStencilTargetDescription.stencilLoadOp != b->depthStencilTargetDescription.stencilLoadOp) {
        return 0;
    }

    if (a->depthStencilTargetDescription.stencilStoreOp != b->depthStencilTargetDescription.stencilStoreOp) {
        return 0;
    }

    return 1;
}

static void SDLCALL VULKAN_INTERNAL_RenderPassHashDestroy(void *userdata, const void *key, const void *value)
{
    VulkanRenderer *renderer = (VulkanRenderer *)userdata;
    VulkanRenderPassHashTableValue *renderPassWrapper = (VulkanRenderPassHashTableValue *)value;
    renderer->vkDestroyRenderPass(
        renderer->logicalDevice,
        renderPassWrapper->handle,
        NULL);
    SDL_free(renderPassWrapper);
    SDL_free((void *)key);
}

static Uint32 SDLCALL VULKAN_INTERNAL_FramebufferHashFunction(void *userdata, const void *key)
{
    FramebufferHashTableKey *hashTableKey = (FramebufferHashTableKey *)key;

    /* The algorithm for this hashing function
     * is taken from Josh Bloch's "Effective Java".
     * (https://stackoverflow.com/a/113600/12492383)
     */
    const Uint32 hashFactor = 31;
    Uint32 result = 1;

    for (Uint32 i = 0; i < hashTableKey->numColorTargets; i += 1) {
        result = result * hashFactor + (Uint32)(uintptr_t)hashTableKey->colorAttachmentViews[i];
    }
    for (Uint32 i = 0; i < hashTableKey->numResolveAttachments; i += 1) {
        result = result * hashFactor + (Uint32)(uintptr_t)hashTableKey->resolveAttachmentViews[i];
    }

    result = result * hashFactor + (Uint32)(uintptr_t)hashTableKey->depthStencilAttachmentView;
    result = result * hashFactor + (Uint32)(uintptr_t)hashTableKey->foveationView;
    result = result * hashFactor + hashTableKey->width;
    result = result * hashFactor + hashTableKey->height;

    return result;
}

static bool SDLCALL VULKAN_INTERNAL_FramebufferHashKeyMatch(void *userdata, const void *aKey, const void *bKey)
{
    FramebufferHashTableKey *a = (FramebufferHashTableKey *)aKey;
    FramebufferHashTableKey *b = (FramebufferHashTableKey *)bKey;

    if (a->numColorTargets != b->numColorTargets) {
        return 0;
    }

    if (a->numResolveAttachments != b->numResolveAttachments) {
        return 0;
    }

    for (Uint32 i = 0; i < a->numColorTargets; i += 1) {
        if (a->colorAttachmentViews[i] != b->colorAttachmentViews[i]) {
            return 0;
        }
    }

    for (Uint32 i = 0; i < a->numResolveAttachments; i += 1) {
        if (a->resolveAttachmentViews[i] != b->resolveAttachmentViews[i]) {
            return 0;
        }
    }

    if (a->depthStencilAttachmentView != b->depthStencilAttachmentView || a->foveationView != b->foveationView) {
        return 0;
    }

    if (a->width != b->width) {
        return 0;
    }

    if (a->height != b->height) {
        return 0;
    }

    return 1;
}

static void SDLCALL VULKAN_INTERNAL_FramebufferHashDestroy(void *userdata, const void *key, const void *value)
{
    VulkanRenderer *renderer = (VulkanRenderer *)userdata;
    VulkanFramebuffer *framebuffer = (VulkanFramebuffer *)value;
    VULKAN_INTERNAL_ReleaseFramebuffer(renderer, framebuffer);
    SDL_free((void *)key);
}

// Descriptor pools

static bool VULKAN_INTERNAL_AllocateDescriptorSets(
    VulkanRenderer *renderer,
    VkDescriptorPool descriptorPool,
    VkDescriptorSetLayout descriptorSetLayout,
    Uint32 descriptorSetCount,
    VkDescriptorSet *descriptorSetArray)
{
    VkDescriptorSetAllocateInfo descriptorSetAllocateInfo;
    VkDescriptorSetLayout *descriptorSetLayouts = SDL_stack_alloc(VkDescriptorSetLayout, descriptorSetCount);
    VkResult vulkanResult;
    Uint32 i;

    for (i = 0; i < descriptorSetCount; i += 1) {
        descriptorSetLayouts[i] = descriptorSetLayout;
    }

    descriptorSetAllocateInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    descriptorSetAllocateInfo.pNext = NULL;
    descriptorSetAllocateInfo.descriptorPool = descriptorPool;
    descriptorSetAllocateInfo.descriptorSetCount = descriptorSetCount;
    descriptorSetAllocateInfo.pSetLayouts = descriptorSetLayouts;

    vulkanResult = renderer->vkAllocateDescriptorSets(
        renderer->logicalDevice,
        &descriptorSetAllocateInfo,
        descriptorSetArray);

    SDL_stack_free(descriptorSetLayouts);

    CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkAllocateDescriptorSets, false);

    return true;
}

static bool VULKAN_INTERNAL_AllocateDescriptorsFromPool(
    VulkanRenderer *renderer,
    DescriptorSetLayout *descriptorSetLayout,
    DescriptorSetPool *descriptorSetPool)
{
    VkDescriptorPoolSize descriptorPoolSizes[
        MAX_TEXTURE_SAMPLERS_PER_STAGE +
        MAX_STORAGE_TEXTURES_PER_STAGE +
        MAX_STORAGE_BUFFERS_PER_STAGE +
        MAX_COMPUTE_ACCELERATION_STRUCTURES +
        MAX_STORAGE_WRITE_TEXTURES +
        MAX_STORAGE_WRITE_BUFFERS +
        MAX_UNIFORM_BUFFERS_PER_STAGE];
    VkDescriptorPoolCreateInfo descriptorPoolInfo;
    VkDescriptorPool pool;
    VkResult vulkanResult;

    // Category 1
    for (Uint32 i = 0; i < descriptorSetLayout->samplerCount; i += 1) {
        descriptorPoolSizes[i].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        descriptorPoolSizes[i].descriptorCount = DESCRIPTOR_POOL_SIZE;
    }

    for (Uint32 i = descriptorSetLayout->samplerCount; i < descriptorSetLayout->samplerCount + descriptorSetLayout->storageTextureCount; i += 1) {
        descriptorPoolSizes[i].type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; // Yes, we are declaring the storage image as a sampled image, because shaders are stupid.
        descriptorPoolSizes[i].descriptorCount = DESCRIPTOR_POOL_SIZE;
    }

    for (Uint32 i = descriptorSetLayout->samplerCount + descriptorSetLayout->storageTextureCount; i < descriptorSetLayout->samplerCount + descriptorSetLayout->storageTextureCount + descriptorSetLayout->storageBufferCount; i += 1) {
        descriptorPoolSizes[i].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        descriptorPoolSizes[i].descriptorCount = DESCRIPTOR_POOL_SIZE;
    }

    for (Uint32 i = descriptorSetLayout->samplerCount + descriptorSetLayout->storageTextureCount + descriptorSetLayout->storageBufferCount;
         i < descriptorSetLayout->samplerCount + descriptorSetLayout->storageTextureCount + descriptorSetLayout->storageBufferCount + descriptorSetLayout->accelerationStructureCount;
         i += 1) {
        descriptorPoolSizes[i].type = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
        descriptorPoolSizes[i].descriptorCount = DESCRIPTOR_POOL_SIZE;
    }

    // Graphics shaders share a descriptor set for read-only and writable resources.
    const Uint32 writeBase = descriptorSetLayout->samplerCount + descriptorSetLayout->storageTextureCount +
                             descriptorSetLayout->storageBufferCount + descriptorSetLayout->accelerationStructureCount;
    for (Uint32 i = writeBase; i < writeBase + descriptorSetLayout->writeStorageTextureCount; i += 1) {
        descriptorPoolSizes[i].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        descriptorPoolSizes[i].descriptorCount = DESCRIPTOR_POOL_SIZE;
    }

    for (Uint32 i = writeBase + descriptorSetLayout->writeStorageTextureCount; i < writeBase + descriptorSetLayout->writeStorageTextureCount + descriptorSetLayout->writeStorageBufferCount; i += 1) {
        descriptorPoolSizes[i].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        descriptorPoolSizes[i].descriptorCount = DESCRIPTOR_POOL_SIZE;
    }

    // Category 3
    for (Uint32 i = 0; i < descriptorSetLayout->uniformBufferCount; i += 1) {
        descriptorPoolSizes[i].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        descriptorPoolSizes[i].descriptorCount = DESCRIPTOR_POOL_SIZE;
    }

    descriptorPoolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    descriptorPoolInfo.pNext = NULL;
    descriptorPoolInfo.flags = 0;
    descriptorPoolInfo.maxSets = DESCRIPTOR_POOL_SIZE;
    descriptorPoolInfo.poolSizeCount =
        descriptorSetLayout->samplerCount +
        descriptorSetLayout->storageTextureCount +
        descriptorSetLayout->storageBufferCount +
        descriptorSetLayout->accelerationStructureCount +
        descriptorSetLayout->writeStorageTextureCount +
        descriptorSetLayout->writeStorageBufferCount +
        descriptorSetLayout->uniformBufferCount;
    descriptorPoolInfo.pPoolSizes = descriptorPoolSizes;

    vulkanResult = renderer->vkCreateDescriptorPool(
        renderer->logicalDevice,
        &descriptorPoolInfo,
        NULL,
        &pool);

    CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkCreateDescriptorPool, false);

    descriptorSetPool->poolCount += 1;
    descriptorSetPool->descriptorPools = SDL_realloc(
        descriptorSetPool->descriptorPools,
        sizeof(VkDescriptorPool) * descriptorSetPool->poolCount);

    descriptorSetPool->descriptorPools[descriptorSetPool->poolCount - 1] = pool;

    descriptorSetPool->descriptorSets = SDL_realloc(
        descriptorSetPool->descriptorSets,
        sizeof(VkDescriptorSet) * descriptorSetPool->poolCount * DESCRIPTOR_POOL_SIZE);

    if (!VULKAN_INTERNAL_AllocateDescriptorSets(
        renderer,
        pool,
        descriptorSetLayout->descriptorSetLayout,
        DESCRIPTOR_POOL_SIZE,
        &descriptorSetPool->descriptorSets[descriptorSetPool->descriptorSetCount])) {
        return false;
    }

    descriptorSetPool->descriptorSetCount += DESCRIPTOR_POOL_SIZE;

    return true;
}

static VkSampler VULKAN_INTERNAL_GetImmutableSubsampledSampler(
    VulkanRenderer *renderer,
    bool nearest,
    bool coarse)
{
    const Uint32 idx = (nearest ? 2u : 0u) | (coarse ? 1u : 0u);
    if (renderer->subsampledSamplers[idx] != VK_NULL_HANDLE) {
        return renderer->subsampledSamplers[idx];
    }

    VkSamplerCreateInfo samplerInfo;
    SDL_zero(samplerInfo);
    samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    samplerInfo.flags = VK_SAMPLER_CREATE_SUBSAMPLED_BIT_EXT |
        (coarse ? VK_SAMPLER_CREATE_SUBSAMPLED_COARSE_RECONSTRUCTION_BIT_EXT : 0);
    samplerInfo.magFilter = nearest ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    samplerInfo.minFilter = samplerInfo.magFilter;
    samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.mipLodBias = 0.0f;
    samplerInfo.anisotropyEnable = VK_FALSE;
    samplerInfo.maxAnisotropy = 1.0f;
    samplerInfo.compareEnable = VK_FALSE;
    samplerInfo.compareOp = VK_COMPARE_OP_NEVER;
    samplerInfo.minLod = 0.0f;
    samplerInfo.maxLod = 0.0f;
    samplerInfo.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    samplerInfo.unnormalizedCoordinates = VK_FALSE;

    VkSampler sampler = VK_NULL_HANDLE;
    VkResult res = renderer->vkCreateSampler(renderer->logicalDevice, &samplerInfo, NULL, &sampler);
    if (res != VK_SUCCESS) {
        CHECK_VULKAN_ERROR_AND_RETURN(res, vkCreateSampler, VK_NULL_HANDLE);
    }

    renderer->subsampledSamplers[idx] = sampler;
    return sampler;
}

static bool VULKAN_INTERNAL_ValidateSubsampledSamplerMasks(
    VulkanRenderer *renderer,
    Uint32 samplerCount,
    Uint32 subsampledMask,
    Uint32 nearestMask,
    Uint32 coarseMask)
{
    if (subsampledMask == 0 && nearestMask == 0 && coarseMask == 0) {
        return true;
    }
    if (!renderer->foveationState.caps.supports_subsampled_attachments) {
        SDL_SetError("Subsampled samplers are not supported on this Vulkan device");
        return false;
    }
    if ((nearestMask & ~subsampledMask) != 0 || (coarseMask & ~subsampledMask) != 0) {
        SDL_SetError("Subsampled nearest/coarse masks must be a subset of the subsampled sampler mask");
        return false;
    }
    const Uint32 validSlotsMask = (samplerCount >= 32u) ? 0xFFFFFFFFu : ((1u << samplerCount) - 1u);
    if ((subsampledMask & ~validSlotsMask) != 0) {
        SDL_SetError("Subsampled sampler mask references slot >= shader sampler count (%u)", samplerCount);
        return false;
    }
    const Uint32 count = SDL_GPU_ViewMaskViewCount(subsampledMask);
    if (renderer->foveationState.maxSubsampledSamplers > 0 &&
        count > renderer->foveationState.maxSubsampledSamplers) {
        SDL_SetError("Pipeline requests %u subsampled samplers, but device supports at most %u",
                     count, renderer->foveationState.maxSubsampledSamplers);
        return false;
    }
    return true;
}

// Graphics uses the same set for read-only and writable resources. Uniform buffers always use a separate set.
static DescriptorSetLayout *VULKAN_INTERNAL_FetchDescriptorSetLayout(
    VulkanRenderer *renderer,
    VkShaderStageFlagBits shaderStage,
    // Category 1: read resources
    Uint32 samplerCount,
    Uint32 storageTextureCount,
    Uint32 storageBufferCount,
    Uint32 accelerationStructureCount,
    Uint32 subsampledSamplerMask,
    Uint32 subsampledNearestMask,
    Uint32 subsampledCoarseMask,
    // Category 2: write resources
    Uint32 writeStorageTextureCount,
    Uint32 writeStorageBufferCount,
    // Category 3: uniform buffers
    Uint32 uniformBufferCount)
{
    DescriptorSetLayoutHashTableKey key;
    SDL_zero(key);
    DescriptorSetLayout *layout = NULL;

    key.shaderStage = shaderStage;
    key.samplerCount = samplerCount;
    key.storageTextureCount = storageTextureCount;
    key.storageBufferCount = storageBufferCount;
    key.accelerationStructureCount = accelerationStructureCount;
    key.subsampledSamplerMask = subsampledSamplerMask;
    key.subsampledNearestMask = subsampledNearestMask;
    key.subsampledCoarseMask = subsampledCoarseMask;
    key.writeStorageTextureCount = writeStorageTextureCount;
    key.writeStorageBufferCount = writeStorageBufferCount;
    key.uniformBufferCount = uniformBufferCount;

    SDL_LockMutex(renderer->descriptorSetLayoutFetchLock);

    if (SDL_FindInHashTable(
        renderer->descriptorSetLayoutHashTable,
        (const void *)&key,
        (const void **)&layout)) {
        SDL_UnlockMutex(renderer->descriptorSetLayoutFetchLock);
        return layout;
    }

    VkDescriptorSetLayout descriptorSetLayout;
    VkDescriptorSetLayoutBinding descriptorSetLayoutBindings[
        MAX_TEXTURE_SAMPLERS_PER_STAGE +
        MAX_STORAGE_TEXTURES_PER_STAGE +
        MAX_STORAGE_BUFFERS_PER_STAGE +
        MAX_COMPUTE_ACCELERATION_STRUCTURES +
        MAX_STORAGE_WRITE_TEXTURES +
        MAX_STORAGE_WRITE_BUFFERS];
    VkSampler immutableSamplers[MAX_TEXTURE_SAMPLERS_PER_STAGE];
    SDL_zeroa(immutableSamplers);

    VkDescriptorSetLayoutCreateInfo descriptorSetLayoutCreateInfo;
    descriptorSetLayoutCreateInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    descriptorSetLayoutCreateInfo.pNext = NULL;
    descriptorSetLayoutCreateInfo.flags = 0;

    // Category 1
    for (Uint32 i = 0; i < samplerCount; i += 1) {
        descriptorSetLayoutBindings[i].binding = i;
        descriptorSetLayoutBindings[i].descriptorCount = 1;
        descriptorSetLayoutBindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        descriptorSetLayoutBindings[i].stageFlags = shaderStage;
        if ((subsampledSamplerMask & (1u << i)) != 0) {
            immutableSamplers[i] = VULKAN_INTERNAL_GetImmutableSubsampledSampler(
                renderer,
                (subsampledNearestMask & (1u << i)) != 0,
                (subsampledCoarseMask & (1u << i)) != 0);
            if (immutableSamplers[i] == VK_NULL_HANDLE) {
                SDL_UnlockMutex(renderer->descriptorSetLayoutFetchLock);
                return NULL;
            }
            descriptorSetLayoutBindings[i].pImmutableSamplers = &immutableSamplers[i];
        } else {
            descriptorSetLayoutBindings[i].pImmutableSamplers = NULL;
        }
    }

    for (Uint32 i = samplerCount; i < samplerCount + storageTextureCount; i += 1) {
        descriptorSetLayoutBindings[i].binding = i;
        descriptorSetLayoutBindings[i].descriptorCount = 1;
        descriptorSetLayoutBindings[i].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; // Yes, we are declaring the storage image as a sampled image, because shaders are stupid.
        descriptorSetLayoutBindings[i].stageFlags = shaderStage;
        descriptorSetLayoutBindings[i].pImmutableSamplers = NULL;
    }

    for (Uint32 i = samplerCount + storageTextureCount; i < samplerCount + storageTextureCount + storageBufferCount; i += 1) {
        descriptorSetLayoutBindings[i].binding = i;
        descriptorSetLayoutBindings[i].descriptorCount = 1;
        descriptorSetLayoutBindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        descriptorSetLayoutBindings[i].stageFlags = shaderStage;
        descriptorSetLayoutBindings[i].pImmutableSamplers = NULL;
    }

    for (Uint32 i = samplerCount + storageTextureCount + storageBufferCount;
         i < samplerCount + storageTextureCount + storageBufferCount + accelerationStructureCount;
         i += 1) {
        descriptorSetLayoutBindings[i].binding = i;
        descriptorSetLayoutBindings[i].descriptorCount = 1;
        descriptorSetLayoutBindings[i].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
        descriptorSetLayoutBindings[i].stageFlags = shaderStage;
        descriptorSetLayoutBindings[i].pImmutableSamplers = NULL;
    }

    // Category 2
    const Uint32 writeBase = samplerCount + storageTextureCount + storageBufferCount + accelerationStructureCount;
    for (Uint32 i = writeBase; i < writeBase + writeStorageTextureCount; i += 1) {
        descriptorSetLayoutBindings[i].binding = i;
        descriptorSetLayoutBindings[i].descriptorCount = 1;
        descriptorSetLayoutBindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        descriptorSetLayoutBindings[i].stageFlags = shaderStage;
        descriptorSetLayoutBindings[i].pImmutableSamplers = NULL;
    }

    for (Uint32 i = writeBase + writeStorageTextureCount; i < writeBase + writeStorageTextureCount + writeStorageBufferCount; i += 1) {
        descriptorSetLayoutBindings[i].binding = i;
        descriptorSetLayoutBindings[i].descriptorCount = 1;
        descriptorSetLayoutBindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        descriptorSetLayoutBindings[i].stageFlags = shaderStage;
        descriptorSetLayoutBindings[i].pImmutableSamplers = NULL;
    }

    // Category 3
    for (Uint32 i = 0; i < uniformBufferCount; i += 1) {
        descriptorSetLayoutBindings[i].binding = i;
        descriptorSetLayoutBindings[i].descriptorCount = 1;
        descriptorSetLayoutBindings[i].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        descriptorSetLayoutBindings[i].stageFlags = shaderStage;
        descriptorSetLayoutBindings[i].pImmutableSamplers = NULL;
    }

    descriptorSetLayoutCreateInfo.pBindings = descriptorSetLayoutBindings;
    descriptorSetLayoutCreateInfo.bindingCount =
        samplerCount +
        storageTextureCount +
        storageBufferCount +
        accelerationStructureCount +
        writeStorageTextureCount +
        writeStorageBufferCount +
        uniformBufferCount;

    VkResult vulkanResult = renderer->vkCreateDescriptorSetLayout(
        renderer->logicalDevice,
        &descriptorSetLayoutCreateInfo,
        NULL,
        &descriptorSetLayout);

    if (vulkanResult != VK_SUCCESS) {
        SDL_UnlockMutex(renderer->descriptorSetLayoutFetchLock);
        CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkCreateDescriptorSetLayout, NULL);
    }

    layout = SDL_malloc(sizeof(DescriptorSetLayout));
    layout->descriptorSetLayout = descriptorSetLayout;

    layout->samplerCount = samplerCount;
    layout->storageBufferCount = storageBufferCount;
    layout->storageTextureCount = storageTextureCount;
    layout->accelerationStructureCount = accelerationStructureCount;
    layout->writeStorageBufferCount = writeStorageBufferCount;
    layout->writeStorageTextureCount = writeStorageTextureCount;
    layout->uniformBufferCount = uniformBufferCount;

    layout->ID = SDL_AtomicIncRef(&renderer->layoutResourceID);

    DescriptorSetLayoutHashTableKey *allocedKey = SDL_malloc(sizeof(DescriptorSetLayoutHashTableKey));
    SDL_memcpy(allocedKey, &key, sizeof(DescriptorSetLayoutHashTableKey));

    SDL_InsertIntoHashTable(
        renderer->descriptorSetLayoutHashTable,
        (const void *)allocedKey,
        (const void *)layout, true);

    SDL_UnlockMutex(renderer->descriptorSetLayoutFetchLock);
    return layout;
}

static bool VULKAN_INTERNAL_EnsureBindlessDescriptorSetLayout(
    VulkanRenderer *renderer,
    Uint32 requestedTextures,
    Uint32 requestedSamplers,
    Uint32 requestedBuffers)
{
    if (!renderer->supportsBindless) {
        return false;
    }

    SDL_LockMutex(renderer->descriptorSetLayoutFetchLock);

    if (renderer->bindlessDescriptorSetLayout == VK_NULL_HANDLE) {
        const Uint32 texCount = SDL_min(SDL_max(requestedTextures, 1u), renderer->bindlessMaxTextures);
        const Uint32 smpCount = SDL_min(SDL_max(requestedSamplers, 1u), renderer->bindlessMaxSamplers);
        const Uint32 bufCount = renderer->supportsBindlessVariableCount
                                    ? renderer->bindlessMaxBuffers
                                    : SDL_min(SDL_max(requestedBuffers, 1u), renderer->bindlessMaxBuffers);

        VkDescriptorSetLayoutBinding bindings[3];
        SDL_zeroa(bindings);
        const VkShaderStageFlags allStages =
            VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
        bindings[0].binding = 0;
        bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        bindings[0].descriptorCount = texCount;
        bindings[0].stageFlags = allStages;
        bindings[1].binding = 1;
        bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
        bindings[1].descriptorCount = smpCount;
        bindings[1].stageFlags = allStages;
        bindings[2].binding = 2;
        bindings[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[2].descriptorCount = bufCount;
        bindings[2].stageFlags = allStages;

        VkDescriptorBindingFlags bindingFlags[3] = {
            VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT,
            VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT,
            VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT |
                (renderer->supportsBindlessVariableCount ? VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT : 0)
        };
        VkDescriptorSetLayoutBindingFlagsCreateInfo flagsInfo;
        SDL_zero(flagsInfo);
        flagsInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
        flagsInfo.bindingCount = 3;
        flagsInfo.pBindingFlags = bindingFlags;

        VkDescriptorSetLayoutCreateInfo layoutInfo;
        SDL_zero(layoutInfo);
        layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        layoutInfo.pNext = &flagsInfo;
        layoutInfo.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
        layoutInfo.bindingCount = 3;
        layoutInfo.pBindings = bindings;

        if (renderer->vkCreateDescriptorSetLayout(
                renderer->logicalDevice,
                &layoutInfo,
                NULL,
                &renderer->bindlessDescriptorSetLayout) == VK_SUCCESS) {
            renderer->bindlessLayoutTextures = texCount;
            renderer->bindlessLayoutSamplers = smpCount;
            renderer->bindlessLayoutBuffers = bufCount;
        } else {
            renderer->bindlessDescriptorSetLayout = VK_NULL_HANDLE;
        }
    }

    const bool ready = (renderer->bindlessDescriptorSetLayout != VK_NULL_HANDLE);
    SDL_UnlockMutex(renderer->descriptorSetLayoutFetchLock);
    return ready;
}

static VulkanGraphicsPipelineResourceLayout *VULKAN_INTERNAL_FetchGraphicsPipelineResourceLayout(
    VulkanRenderer *renderer,
    VulkanShader *vertexShader,
    VulkanShader *fragmentShader,
    Uint32 fragmentSubsampledSamplerMask,
    Uint32 fragmentSubsampledNearestMask,
    Uint32 fragmentSubsampledCoarseMask)
{
    GraphicsPipelineResourceLayoutHashTableKey key;
    SDL_zero(key);
    VulkanGraphicsPipelineResourceLayout *pipelineResourceLayout = NULL;

    key.vertexSamplerCount = vertexShader->numSamplers;
    key.vertexStorageTextureCount = vertexShader->numReadonlyStorageTextures;
    key.vertexStorageBufferCount = vertexShader->numReadonlyStorageBuffers;
    key.vertexWriteStorageTextureCount = vertexShader->numReadWriteStorageTextures;
    key.vertexWriteStorageBufferCount = vertexShader->numReadWriteStorageBuffers;
    key.vertexUniformBufferCount = vertexShader->numUniformBuffers;
    key.fragmentSamplerCount = fragmentShader->numSamplers;
    key.fragmentStorageTextureCount = fragmentShader->numReadonlyStorageTextures;
    key.fragmentStorageBufferCount = fragmentShader->numReadonlyStorageBuffers;
    key.fragmentWriteStorageTextureCount = fragmentShader->numReadWriteStorageTextures;
    key.fragmentWriteStorageBufferCount = fragmentShader->numReadWriteStorageBuffers;
    key.fragmentUniformBufferCount = fragmentShader->numUniformBuffers;
    key.fragmentSubsampledSamplerMask = fragmentSubsampledSamplerMask;
    key.fragmentSubsampledNearestMask = fragmentSubsampledNearestMask;
    key.fragmentSubsampledCoarseMask = fragmentSubsampledCoarseMask;
    key.usesResourceTable = (vertexShader->usesResourceTable || fragmentShader->usesResourceTable);

    SDL_LockMutex(renderer->graphicsPipelineLayoutFetchLock);

    if (SDL_FindInHashTable(
        renderer->graphicsPipelineResourceLayoutHashTable,
        (const void *)&key,
        (const void **)&pipelineResourceLayout)) {
        SDL_UnlockMutex(renderer->graphicsPipelineLayoutFetchLock);
        return pipelineResourceLayout;
    }

    VkPipelineLayoutCreateInfo pipelineLayoutCreateInfo;
    VkDescriptorSetLayout descriptorSetLayouts[5];
    VkResult vulkanResult;

    pipelineResourceLayout = SDL_calloc(1, sizeof(VulkanGraphicsPipelineResourceLayout));

    pipelineResourceLayout->descriptorSetLayouts[0] = VULKAN_INTERNAL_FetchDescriptorSetLayout(
        renderer,
        VK_SHADER_STAGE_VERTEX_BIT,
        vertexShader->numSamplers,
        vertexShader->numReadonlyStorageTextures,
        vertexShader->numReadonlyStorageBuffers,
        0,
        0,
        0,
        0,
        vertexShader->numReadWriteStorageTextures,
        vertexShader->numReadWriteStorageBuffers,
        0);

    pipelineResourceLayout->descriptorSetLayouts[1] = VULKAN_INTERNAL_FetchDescriptorSetLayout(
        renderer,
        VK_SHADER_STAGE_VERTEX_BIT,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        vertexShader->numUniformBuffers);

    pipelineResourceLayout->descriptorSetLayouts[2] = VULKAN_INTERNAL_FetchDescriptorSetLayout(
        renderer,
        VK_SHADER_STAGE_FRAGMENT_BIT,
        fragmentShader->numSamplers,
        fragmentShader->numReadonlyStorageTextures,
        fragmentShader->numReadonlyStorageBuffers,
        0,
        fragmentSubsampledSamplerMask,
        fragmentSubsampledNearestMask,
        fragmentSubsampledCoarseMask,
        fragmentShader->numReadWriteStorageTextures,
        fragmentShader->numReadWriteStorageBuffers,
        0);

    pipelineResourceLayout->descriptorSetLayouts[3] = VULKAN_INTERNAL_FetchDescriptorSetLayout(
        renderer,
        VK_SHADER_STAGE_FRAGMENT_BIT,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        fragmentShader->numUniformBuffers);

    if (!pipelineResourceLayout->descriptorSetLayouts[0] ||
        !pipelineResourceLayout->descriptorSetLayouts[1] ||
        !pipelineResourceLayout->descriptorSetLayouts[2] ||
        !pipelineResourceLayout->descriptorSetLayouts[3]) {
        SDL_free(pipelineResourceLayout);
        SDL_UnlockMutex(renderer->graphicsPipelineLayoutFetchLock);
        return NULL;
    }

    descriptorSetLayouts[0] = pipelineResourceLayout->descriptorSetLayouts[0]->descriptorSetLayout;
    descriptorSetLayouts[1] = pipelineResourceLayout->descriptorSetLayouts[1]->descriptorSetLayout;
    descriptorSetLayouts[2] = pipelineResourceLayout->descriptorSetLayouts[2]->descriptorSetLayout;
    descriptorSetLayouts[3] = pipelineResourceLayout->descriptorSetLayouts[3]->descriptorSetLayout;
    pipelineResourceLayout->usesResourceTable = key.usesResourceTable;
    Uint32 setLayoutCount = 4;
    if (key.usesResourceTable) {
        if (!VULKAN_INTERNAL_EnsureBindlessDescriptorSetLayout(
                renderer,
                renderer->bindlessMaxTextures,
                renderer->bindlessMaxSamplers,
                renderer->bindlessMaxBuffers)) {
            SDL_free(pipelineResourceLayout);
            SDL_UnlockMutex(renderer->graphicsPipelineLayoutFetchLock);
            return NULL;
        }
        descriptorSetLayouts[4] = renderer->bindlessDescriptorSetLayout;
        setLayoutCount = 5;
    }

    pipelineResourceLayout->numVertexSamplers = vertexShader->numSamplers;
    pipelineResourceLayout->numReadonlyVertexStorageTextures = vertexShader->numReadonlyStorageTextures;
    pipelineResourceLayout->numReadonlyVertexStorageBuffers = vertexShader->numReadonlyStorageBuffers;
    pipelineResourceLayout->numReadWriteVertexStorageTextures = vertexShader->numReadWriteStorageTextures;
    pipelineResourceLayout->numReadWriteVertexStorageBuffers = vertexShader->numReadWriteStorageBuffers;
    pipelineResourceLayout->numVertexUniformBuffers = vertexShader->numUniformBuffers;

    pipelineResourceLayout->numFragmentSamplers = fragmentShader->numSamplers;
    pipelineResourceLayout->numReadonlyFragmentStorageTextures = fragmentShader->numReadonlyStorageTextures;
    pipelineResourceLayout->numReadonlyFragmentStorageBuffers = fragmentShader->numReadonlyStorageBuffers;
    pipelineResourceLayout->numReadWriteFragmentStorageTextures = fragmentShader->numReadWriteStorageTextures;
    pipelineResourceLayout->numReadWriteFragmentStorageBuffers = fragmentShader->numReadWriteStorageBuffers;
    pipelineResourceLayout->numFragmentUniformBuffers = fragmentShader->numUniformBuffers;

    // Create the pipeline layout

    pipelineLayoutCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pipelineLayoutCreateInfo.pNext = NULL;
    pipelineLayoutCreateInfo.flags = 0;
    pipelineLayoutCreateInfo.setLayoutCount = setLayoutCount;
    pipelineLayoutCreateInfo.pSetLayouts = descriptorSetLayouts;
    pipelineLayoutCreateInfo.pushConstantRangeCount = 0;
    pipelineLayoutCreateInfo.pPushConstantRanges = NULL;

    vulkanResult = renderer->vkCreatePipelineLayout(
        renderer->logicalDevice,
        &pipelineLayoutCreateInfo,
        NULL,
        &pipelineResourceLayout->pipelineLayout);

    if (vulkanResult != VK_SUCCESS) {
        VULKAN_INTERNAL_DestroyGraphicsPipelineResourceLayout(renderer, pipelineResourceLayout);
        SDL_UnlockMutex(renderer->graphicsPipelineLayoutFetchLock);
        CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkCreatePipelineLayout, NULL);
    }

    GraphicsPipelineResourceLayoutHashTableKey *allocedKey = SDL_malloc(sizeof(GraphicsPipelineResourceLayoutHashTableKey));
    SDL_memcpy(allocedKey, &key, sizeof(GraphicsPipelineResourceLayoutHashTableKey));

    SDL_InsertIntoHashTable(
        renderer->graphicsPipelineResourceLayoutHashTable,
        (const void *)allocedKey,
        (const void *)pipelineResourceLayout, true);

    SDL_UnlockMutex(renderer->graphicsPipelineLayoutFetchLock);
    return pipelineResourceLayout;
}

static VulkanComputePipelineResourceLayout *VULKAN_INTERNAL_FetchComputePipelineResourceLayout(
    VulkanRenderer *renderer,
    const SDL_GPUComputePipelineCreateInfo *createinfo,
    Uint32 subsampledSamplerMask,
    Uint32 subsampledNearestMask,
    Uint32 subsampledCoarseMask)
{
    ComputePipelineResourceLayoutHashTableKey key;
    SDL_zero(key);
    VulkanComputePipelineResourceLayout *pipelineResourceLayout = NULL;

    const Uint32 numAccelerationStructures = (Uint32)SDL_GetNumberProperty(
        createinfo->props,
        SDL_PROP_GPU_COMPUTEPIPELINE_CREATE_NUM_ACCELERATION_STRUCTURES_NUMBER,
        0);

    key.samplerCount = createinfo->num_samplers;
    key.readonlyStorageTextureCount = createinfo->num_readonly_storage_textures;
    key.readonlyStorageBufferCount = createinfo->num_readonly_storage_buffers;
    key.accelerationStructureCount = numAccelerationStructures;
    key.readWriteStorageTextureCount = createinfo->num_readwrite_storage_textures;
    key.readWriteStorageBufferCount = createinfo->num_readwrite_storage_buffers;
    key.uniformBufferCount = createinfo->num_uniform_buffers;
    key.subsampledSamplerMask = subsampledSamplerMask;
    key.subsampledNearestMask = subsampledNearestMask;
    key.subsampledCoarseMask = subsampledCoarseMask;
    key.usesResourceTable = SDL_GetBooleanProperty(
        createinfo->props,
        SDL_PROP_GPU_COMPUTEPIPELINE_CREATE_USE_RESOURCE_TABLE_BOOLEAN,
        false);

    SDL_LockMutex(renderer->computePipelineLayoutFetchLock);

    if (SDL_FindInHashTable(
        renderer->computePipelineResourceLayoutHashTable,
        (const void *)&key,
        (const void **)&pipelineResourceLayout)) {
        SDL_UnlockMutex(renderer->computePipelineLayoutFetchLock);
        return pipelineResourceLayout;
    }

    VkDescriptorSetLayout descriptorSetLayouts[5];
    VkPipelineLayoutCreateInfo pipelineLayoutCreateInfo;
    VkResult vulkanResult;

    pipelineResourceLayout = SDL_calloc(1, sizeof(VulkanComputePipelineResourceLayout));

    pipelineResourceLayout->descriptorSetLayouts[0] = VULKAN_INTERNAL_FetchDescriptorSetLayout(
        renderer,
        VK_SHADER_STAGE_COMPUTE_BIT,
        createinfo->num_samplers,
        createinfo->num_readonly_storage_textures,
        createinfo->num_readonly_storage_buffers,
        numAccelerationStructures,
        subsampledSamplerMask,
        subsampledNearestMask,
        subsampledCoarseMask,
        0,
        0,
        0);

    pipelineResourceLayout->descriptorSetLayouts[1] = VULKAN_INTERNAL_FetchDescriptorSetLayout(
        renderer,
        VK_SHADER_STAGE_COMPUTE_BIT,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        createinfo->num_readwrite_storage_textures,
        createinfo->num_readwrite_storage_buffers,
        0);

    pipelineResourceLayout->descriptorSetLayouts[2] = VULKAN_INTERNAL_FetchDescriptorSetLayout(
        renderer,
        VK_SHADER_STAGE_COMPUTE_BIT,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        createinfo->num_uniform_buffers);

    if (!pipelineResourceLayout->descriptorSetLayouts[0] ||
        !pipelineResourceLayout->descriptorSetLayouts[1] ||
        !pipelineResourceLayout->descriptorSetLayouts[2]) {
        SDL_free(pipelineResourceLayout);
        SDL_UnlockMutex(renderer->computePipelineLayoutFetchLock);
        return NULL;
    }

    descriptorSetLayouts[0] = pipelineResourceLayout->descriptorSetLayouts[0]->descriptorSetLayout;
    descriptorSetLayouts[1] = pipelineResourceLayout->descriptorSetLayouts[1]->descriptorSetLayout;
    descriptorSetLayouts[2] = pipelineResourceLayout->descriptorSetLayouts[2]->descriptorSetLayout;
    pipelineResourceLayout->usesResourceTable = key.usesResourceTable;
    Uint32 computeSetLayoutCount = 3;
    if (key.usesResourceTable) {
        if (!VULKAN_INTERNAL_EnsureBindlessDescriptorSetLayout(
                renderer,
                renderer->bindlessMaxTextures,
                renderer->bindlessMaxSamplers,
                renderer->bindlessMaxBuffers)) {
            SDL_free(pipelineResourceLayout);
            SDL_UnlockMutex(renderer->computePipelineLayoutFetchLock);
            return NULL;
        }
        DescriptorSetLayout *emptyLayout = VULKAN_INTERNAL_FetchDescriptorSetLayout(
            renderer,
            VK_SHADER_STAGE_COMPUTE_BIT,
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
        if (!emptyLayout) {
            SDL_free(pipelineResourceLayout);
            SDL_UnlockMutex(renderer->computePipelineLayoutFetchLock);
            return NULL;
        }
        descriptorSetLayouts[3] = emptyLayout->descriptorSetLayout;
        descriptorSetLayouts[4] = renderer->bindlessDescriptorSetLayout;
        computeSetLayoutCount = 5;
    }

    pipelineResourceLayout->numSamplers = createinfo->num_samplers;
    pipelineResourceLayout->numReadonlyStorageTextures = createinfo->num_readonly_storage_textures;
    pipelineResourceLayout->numReadonlyStorageBuffers = createinfo->num_readonly_storage_buffers;
    pipelineResourceLayout->numAccelerationStructures = numAccelerationStructures;
    pipelineResourceLayout->numReadWriteStorageTextures = createinfo->num_readwrite_storage_textures;
    pipelineResourceLayout->numReadWriteStorageBuffers = createinfo->num_readwrite_storage_buffers;
    pipelineResourceLayout->numUniformBuffers = createinfo->num_uniform_buffers;

    // Create the pipeline layout

    pipelineLayoutCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pipelineLayoutCreateInfo.pNext = NULL;
    pipelineLayoutCreateInfo.flags = 0;
    pipelineLayoutCreateInfo.setLayoutCount = computeSetLayoutCount;
    pipelineLayoutCreateInfo.pSetLayouts = descriptorSetLayouts;
    pipelineLayoutCreateInfo.pushConstantRangeCount = 0;
    pipelineLayoutCreateInfo.pPushConstantRanges = NULL;

    vulkanResult = renderer->vkCreatePipelineLayout(
        renderer->logicalDevice,
        &pipelineLayoutCreateInfo,
        NULL,
        &pipelineResourceLayout->pipelineLayout);

    if (vulkanResult != VK_SUCCESS) {
        VULKAN_INTERNAL_DestroyComputePipelineResourceLayout(renderer, pipelineResourceLayout);
        SDL_UnlockMutex(renderer->computePipelineLayoutFetchLock);
        CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkCreatePipelineLayout, NULL);
    }

    ComputePipelineResourceLayoutHashTableKey *allocedKey = SDL_malloc(sizeof(ComputePipelineResourceLayoutHashTableKey));
    SDL_memcpy(allocedKey, &key, sizeof(ComputePipelineResourceLayoutHashTableKey));

    SDL_InsertIntoHashTable(
        renderer->computePipelineResourceLayoutHashTable,
        (const void *)allocedKey,
        (const void *)pipelineResourceLayout, true);

    SDL_UnlockMutex(renderer->computePipelineLayoutFetchLock);
    return pipelineResourceLayout;
}

// Data Buffer

static VulkanBuffer *VULKAN_INTERNAL_CreateBuffer(
    VulkanRenderer *renderer,
    VkDeviceSize size,
    SDL_GPUBufferUsageFlags usageFlags,
    VulkanBufferType type,
    bool dedicated,
    const char *debugName)
{
    VulkanBuffer *buffer;
    VkResult vulkanResult;
    VkBufferCreateInfo createinfo;
    VkBufferUsageFlags vulkanUsageFlags = 0;
    Uint8 bindResult;

    if (usageFlags & SDL_GPU_BUFFERUSAGE_VERTEX) {
        vulkanUsageFlags |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    }

    if (usageFlags & SDL_GPU_BUFFERUSAGE_INDEX) {
        vulkanUsageFlags |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    }

    if (usageFlags & (SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ |
                      SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_WRITE |
                      SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_READ |
                      SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_WRITE)) {
        vulkanUsageFlags |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    }

    if (usageFlags & SDL_GPU_BUFFERUSAGE_INDIRECT) {
        vulkanUsageFlags |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    }

    bool forcePin = false;
    if (renderer->supportsRayTracing) {
        if (usageFlags & SDL_GPU_BUFFERUSAGE_ACCELERATION_STRUCTURE_BUILD_INPUT) {
            vulkanUsageFlags |= VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
                                VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
            forcePin = true;
        }
        if (usageFlags & SDL_GPU_BUFFERUSAGE_ACCELERATION_STRUCTURE_SCRATCH) {
            vulkanUsageFlags |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
            forcePin = true;
        }
    }

    if (type == VULKAN_BUFFER_TYPE_UNIFORM) {
        vulkanUsageFlags |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    } else {
        // GPU buffers need transfer bits for defrag, transfer buffers need them for transfers
        vulkanUsageFlags |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    }

    buffer = SDL_calloc(1, sizeof(VulkanBuffer));
    if (!buffer) {
        return NULL;
    }

    buffer->size = size;
    buffer->usage = usageFlags;
    buffer->type = type;
    buffer->markedForDestroy = false;
    buffer->transitioned = false;

    createinfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    createinfo.pNext = NULL;
    createinfo.flags = 0;
    createinfo.size = size;
    createinfo.usage = vulkanUsageFlags;
    createinfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    createinfo.queueFamilyIndexCount = 1;
    createinfo.pQueueFamilyIndices = &renderer->queueFamilyIndex;

    // Set transfer bits so we can defrag
    createinfo.usage |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;

    vulkanResult = renderer->vkCreateBuffer(
        renderer->logicalDevice,
        &createinfo,
        NULL,
        &buffer->buffer);

    if (vulkanResult != VK_SUCCESS) {
        SDL_free(buffer);
        CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkCreateBuffer, NULL);
    }

    bindResult = VULKAN_INTERNAL_BindMemoryForBuffer(
        renderer,
        buffer->buffer,
        buffer->size,
        buffer->type,
        dedicated,
        forcePin,
        &buffer->usedRegion);

    if (bindResult != 1) {
        renderer->vkDestroyBuffer(
            renderer->logicalDevice,
            buffer->buffer,
            NULL);
        SDL_free(buffer);
        SET_STRING_ERROR_AND_RETURN("Failed to bind memory for buffer!", NULL);
    }

    buffer->usedRegion->vulkanBuffer = buffer; // lol

    SDL_SetAtomicInt(&buffer->referenceCount, 0);
    SDL_SetAtomicInt(&buffer->resourceTableRefCount, 0);

    if (renderer->supportsDebugUtils && debugName != NULL) {
        VkDebugUtilsObjectNameInfoEXT nameInfo;
        nameInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT;
        nameInfo.pNext = NULL;
        nameInfo.pObjectName = debugName;
        nameInfo.objectType = VK_OBJECT_TYPE_BUFFER;
        nameInfo.objectHandle = (uint64_t)buffer->buffer;

        renderer->vkSetDebugUtilsObjectNameEXT(
            renderer->logicalDevice,
            &nameInfo);
    }

    return buffer;
}

static VulkanBufferContainer *VULKAN_INTERNAL_CreateBufferContainer(
    VulkanRenderer *renderer,
    VkDeviceSize size,
    SDL_GPUBufferUsageFlags usageFlags,
    VulkanBufferType type,
    bool dedicated,
    const char *debugName)
{
    VulkanBufferContainer *bufferContainer;
    VulkanBuffer *buffer;

    buffer = VULKAN_INTERNAL_CreateBuffer(
        renderer,
        size,
        usageFlags,
        type,
        dedicated,
        debugName);

    if (buffer == NULL) {
        return NULL;
    }

    bufferContainer = SDL_calloc(1, sizeof(VulkanBufferContainer));

    bufferContainer->header.size = (Uint32)size;
    bufferContainer->header.usage = usageFlags;
    bufferContainer->header.persistent_mapped = (type == VULKAN_BUFFER_TYPE_PERSISTENT_MAP);

    bufferContainer->activeBuffer = buffer;
    buffer->container = bufferContainer;
    buffer->containerIndex = 0;

    bufferContainer->bufferCapacity = 1;
    bufferContainer->bufferCount = 1;
    bufferContainer->buffers = SDL_calloc(bufferContainer->bufferCapacity, sizeof(VulkanBuffer *));
    bufferContainer->buffers[0] = bufferContainer->activeBuffer;
    bufferContainer->dedicated = dedicated;
    bufferContainer->debugName = NULL;

    if (debugName != NULL) {
        bufferContainer->debugName = SDL_strdup(debugName);
    }

    return bufferContainer;
}

// Texture Subresource Utilities

static Uint32 VULKAN_INTERNAL_GetTextureSubresourceIndex(
    Uint32 mipLevel,
    Uint32 layer,
    Uint32 numLevels)
{
    return mipLevel + (layer * numLevels);
}

static VulkanTextureSubresource *VULKAN_INTERNAL_FetchTextureSubresource(
    VulkanTextureContainer *textureContainer,
    Uint32 layer,
    Uint32 level)
{
    Uint32 index = VULKAN_INTERNAL_GetTextureSubresourceIndex(
        level,
        layer,
        textureContainer->header.info.num_levels);

    return &textureContainer->activeTexture->subresources[index];
}

static bool VULKAN_INTERNAL_CreateRenderTargetView(
    VulkanRenderer *renderer,
    VulkanTexture *texture,
    Uint32 layerOrDepth,
    Uint32 level,
    VkFormat format,
    VkComponentMapping swizzle,
    VkImageView *pView)
{
    VkResult vulkanResult;
    VkImageViewCreateInfo imageViewCreateInfo;

    // create framebuffer compatible views for RenderTarget
    imageViewCreateInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    imageViewCreateInfo.pNext = NULL;
    imageViewCreateInfo.flags = 0;
    imageViewCreateInfo.image = texture->image;
    imageViewCreateInfo.format = format;
    imageViewCreateInfo.components = swizzle;
    imageViewCreateInfo.subresourceRange.aspectMask = texture->aspectFlags;
    imageViewCreateInfo.subresourceRange.baseMipLevel = level;
    imageViewCreateInfo.subresourceRange.levelCount = 1;
    imageViewCreateInfo.subresourceRange.baseArrayLayer = layerOrDepth;
    imageViewCreateInfo.subresourceRange.layerCount = 1;
    imageViewCreateInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;

    vulkanResult = renderer->vkCreateImageView(
        renderer->logicalDevice,
        &imageViewCreateInfo,
        NULL,
        pView);

    if (vulkanResult != VK_SUCCESS) {
        *pView = (VkImageView)VK_NULL_HANDLE;
        CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkCreateImageView, false);
    }

    return true;
}

static VkImageView VULKAN_INTERNAL_FetchLayeredAttachmentView(
    VulkanRenderer *renderer,
    VulkanTexture *texture,
    Uint32 mipLevel,
    Uint32 baseLayer,
    Uint32 layerCount)
{
    if (texture == NULL || texture->type == SDL_GPU_TEXTURETYPE_3D ||
        mipLevel >= texture->levelCount || baseLayer > texture->layerCount ||
        layerCount == 0 || layerCount > texture->layerCount - baseLayer) {
        SDL_SetError("Invalid layered attachment subresource range");
        return VK_NULL_HANDLE;
    }

    SDL_LockMutex(renderer->framebufferFetchLock);

    for (Uint32 i = 0; i < texture->layeredAttachmentViewCount; i += 1) {
        const VulkanLayeredAttachmentView *entry = &texture->layeredAttachmentViews[i];
        if (entry->mipLevel == mipLevel &&
            entry->baseLayer == baseLayer &&
            entry->layerCount == layerCount) {
            VkImageView view = entry->view;
            SDL_UnlockMutex(renderer->framebufferFetchLock);
            return view;
        }
    }

    VkImageViewCreateInfo viewInfo;
    SDL_zero(viewInfo);
    viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    viewInfo.image = texture->image;
    viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    viewInfo.format = texture->imageFormat;
    // Framebuffer attachments require identity swizzle (VK_COMPONENT_SWIZZLE_IDENTITY == 0).
    viewInfo.subresourceRange.aspectMask = texture->aspectFlags;
    viewInfo.subresourceRange.baseMipLevel = mipLevel;
    viewInfo.subresourceRange.levelCount = 1;
    viewInfo.subresourceRange.baseArrayLayer = baseLayer;
    viewInfo.subresourceRange.layerCount = layerCount;

    VkImageView view = VK_NULL_HANDLE;
    VkResult vulkanResult = renderer->vkCreateImageView(
        renderer->logicalDevice,
        &viewInfo,
        NULL,
        &view);

    if (vulkanResult != VK_SUCCESS) {
        SDL_UnlockMutex(renderer->framebufferFetchLock);
        CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkCreateImageView, VK_NULL_HANDLE);
    }

    EXPAND_ARRAY_IF_NEEDED(
        texture->layeredAttachmentViews,
        VulkanLayeredAttachmentView,
        texture->layeredAttachmentViewCount + 1,
        texture->layeredAttachmentViewCapacity,
        texture->layeredAttachmentViewCapacity ? texture->layeredAttachmentViewCapacity * 2 : 4);

    texture->layeredAttachmentViews[texture->layeredAttachmentViewCount].mipLevel = mipLevel;
    texture->layeredAttachmentViews[texture->layeredAttachmentViewCount].baseLayer = baseLayer;
    texture->layeredAttachmentViews[texture->layeredAttachmentViewCount].layerCount = layerCount;
    texture->layeredAttachmentViews[texture->layeredAttachmentViewCount].view = view;
    texture->layeredAttachmentViewCount += 1;

    SDL_UnlockMutex(renderer->framebufferFetchLock);
    return view;
}

static bool VULKAN_INTERNAL_CreateSubresourceView(
    VulkanRenderer *renderer,
    const SDL_GPUTextureCreateInfo *createinfo,
    VulkanTexture *texture,
    Uint32 layer,
    Uint32 level,
    VkComponentMapping swizzle,
    VkImageView *pView)
{
    VkResult vulkanResult;
    VkImageViewCreateInfo imageViewCreateInfo;

    // create framebuffer compatible views for RenderTarget
    imageViewCreateInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    imageViewCreateInfo.pNext = NULL;
    imageViewCreateInfo.flags = 0;
    imageViewCreateInfo.image = texture->image;
    imageViewCreateInfo.format = SDLToVK_TextureFormat[createinfo->format];
    imageViewCreateInfo.components = swizzle;
    imageViewCreateInfo.subresourceRange.aspectMask = texture->aspectFlags;
    imageViewCreateInfo.subresourceRange.baseMipLevel = level;
    imageViewCreateInfo.subresourceRange.levelCount = 1;
    imageViewCreateInfo.subresourceRange.baseArrayLayer = layer;
    imageViewCreateInfo.subresourceRange.layerCount = 1;
    imageViewCreateInfo.viewType = (createinfo->type == SDL_GPU_TEXTURETYPE_3D) ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D;

    vulkanResult = renderer->vkCreateImageView(
        renderer->logicalDevice,
        &imageViewCreateInfo,
        NULL,
        pView);

    if (vulkanResult != VK_SUCCESS) {
        *pView = (VkImageView)VK_NULL_HANDLE;
        CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkCreateImageView, false);
    }

    return true;
}

// Swapchain

static bool VULKAN_INTERNAL_QuerySwapchainSupport(
    VulkanRenderer *renderer,
    VkPhysicalDevice physicalDevice,
    VkSurfaceKHR surface,
    SwapchainSupportDetails *outputDetails)
{
    VkResult result;
    VkBool32 supportsPresent;

    renderer->vkGetPhysicalDeviceSurfaceSupportKHR(
        physicalDevice,
        renderer->queueFamilyIndex,
        surface,
        &supportsPresent);

    // Initialize these in case anything fails
    outputDetails->formats = NULL;
    outputDetails->formatsLength = 0;
    outputDetails->presentModes = NULL;
    outputDetails->presentModesLength = 0;

    if (!supportsPresent) {
        SET_STRING_ERROR_AND_RETURN("This surface does not support presenting!", false);
    }

    // Run the device surface queries
    result = renderer->vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
        physicalDevice,
        surface,
        &outputDetails->capabilities);
    CHECK_VULKAN_ERROR_AND_RETURN(result, vkGetPhysicalDeviceSurfaceCapabilitiesKHR, false);

    if (!(outputDetails->capabilities.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)) {
        SDL_LogWarn(SDL_LOG_CATEGORY_GPU, "Opaque presentation unsupported! Expect weird transparency bugs!");
    }

    result = renderer->vkGetPhysicalDeviceSurfaceFormatsKHR(
        physicalDevice,
        surface,
        &outputDetails->formatsLength,
        NULL);
    if (result != VK_SUCCESS) {
        // Make sure the driver didn't mess up this value.
        outputDetails->formatsLength = 0;
        CHECK_VULKAN_ERROR_AND_RETURN(result, vkGetPhysicalDeviceSurfaceFormatsKHR, false);
    }
    result = renderer->vkGetPhysicalDeviceSurfacePresentModesKHR(
        physicalDevice,
        surface,
        &outputDetails->presentModesLength,
        NULL);
    if (result != VK_SUCCESS) {
        // Make sure the driver didn't mess up this value.
        outputDetails->presentModesLength = 0;
        // Reset this one, too.
        outputDetails->formatsLength = 0;
        CHECK_VULKAN_ERROR_AND_RETURN(result, vkGetPhysicalDeviceSurfacePresentModesKHR, false);
    }

    // Generate the arrays, if applicable

    if (outputDetails->formatsLength != 0) {
        outputDetails->formats = (VkSurfaceFormatKHR *)SDL_malloc(
            sizeof(VkSurfaceFormatKHR) * outputDetails->formatsLength);

        if (!outputDetails->formats) { // OOM
            outputDetails->formatsLength = 0;
            outputDetails->presentModesLength = 0;
            return false;
        }

        result = renderer->vkGetPhysicalDeviceSurfaceFormatsKHR(
            physicalDevice,
            surface,
            &outputDetails->formatsLength,
            outputDetails->formats);
        if (result != VK_SUCCESS) {
            SDL_free(outputDetails->formats);
            outputDetails->formats = NULL;
            outputDetails->formatsLength = 0;
            outputDetails->presentModesLength = 0;
            CHECK_VULKAN_ERROR_AND_RETURN(result, vkGetPhysicalDeviceSurfaceFormatsKHR, false);
        }
    }

    if (outputDetails->presentModesLength != 0) {
        outputDetails->presentModes = (VkPresentModeKHR *)SDL_malloc(
            sizeof(VkPresentModeKHR) * outputDetails->presentModesLength);

        if (!outputDetails->presentModes) { // OOM
            SDL_free(outputDetails->formats);
            outputDetails->formats = NULL;
            outputDetails->formatsLength = 0;
            outputDetails->presentModesLength = 0;
            return false;
        }

        result = renderer->vkGetPhysicalDeviceSurfacePresentModesKHR(
            physicalDevice,
            surface,
            &outputDetails->presentModesLength,
            outputDetails->presentModes);
        if (result != VK_SUCCESS) {
            SDL_free(outputDetails->formats);
            SDL_free(outputDetails->presentModes);
            outputDetails->formats = NULL;
            outputDetails->presentModes = NULL;
            outputDetails->formatsLength = 0;
            outputDetails->presentModesLength = 0;
            CHECK_VULKAN_ERROR_AND_RETURN(result, vkGetPhysicalDeviceSurfacePresentModesKHR, false);
        }
    }

    /* If we made it here, all the queries were successful. This does NOT
     * necessarily mean there are any supported formats or present modes!
     */
    return true;
}

static bool VULKAN_INTERNAL_VerifySwapSurfaceFormat(
    VkFormat desiredFormat,
    VkColorSpaceKHR desiredColorSpace,
    VkSurfaceFormatKHR *availableFormats,
    Uint32 availableFormatsLength)
{
    Uint32 i;
    for (i = 0; i < availableFormatsLength; i += 1) {
        if (availableFormats[i].format == desiredFormat &&
            availableFormats[i].colorSpace == desiredColorSpace) {
            return true;
        }
    }
    return false;
}

static bool VULKAN_INTERNAL_VerifySwapPresentMode(
    VkPresentModeKHR presentMode,
    const VkPresentModeKHR *availablePresentModes,
    Uint32 availablePresentModesLength)
{
    Uint32 i;
    for (i = 0; i < availablePresentModesLength; i += 1) {
        if (availablePresentModes[i] == presentMode) {
            return true;
        }
    }
    return false;
}

/* It would be nice if VULKAN_INTERNAL_CreateSwapchain could return a bool.
 * Unfortunately, some Win32 NVIDIA drivers are stupid
 * and will return surface extents of (0, 0)
 * in certain edge cases, and the swapchain extents are not allowed to be 0.
 * In this case, the client probably still wants to claim the window
 * or recreate the swapchain, so we should return 2 to indicate retry.
 * -cosmonaut
 */
#define VULKAN_INTERNAL_TRY_AGAIN 2

static Uint32 VULKAN_INTERNAL_CreateSwapchain(
    VulkanRenderer *renderer,
    WindowData *windowData)
{
    VkResult vulkanResult;
    VkSwapchainCreateInfoKHR swapchainCreateInfo;
    VkImage *swapchainImages;
    VkSemaphoreCreateInfo semaphoreCreateInfo;
    SwapchainSupportDetails swapchainSupportDetails;
    bool hasValidSwapchainComposition, hasValidPresentMode;
    VkCompositeAlphaFlagsKHR compositeAlphaFlag = 0;
    Uint32 i;

    windowData->frameCounter = 0;

    if (!VULKAN_INTERNAL_QuerySwapchainSupport(
            renderer,
            renderer->physicalDevice,
            windowData->surface,
            &swapchainSupportDetails)) {
        return false;
    }

    // Verify that we can use the requested composition and present mode
    windowData->format = SwapchainCompositionToFormat[windowData->swapchainComposition];
    windowData->colorSpace = SwapchainCompositionToColorSpace[windowData->swapchainComposition];
    windowData->swapchainSwizzle = SwapchainCompositionSwizzle[windowData->swapchainComposition];
    windowData->usingFallbackFormat = false;

    hasValidSwapchainComposition = VULKAN_INTERNAL_VerifySwapSurfaceFormat(
        windowData->format,
        windowData->colorSpace,
        swapchainSupportDetails.formats,
        swapchainSupportDetails.formatsLength);

    if (!hasValidSwapchainComposition) {
        // Let's try again with the fallback format...
        windowData->format = SwapchainCompositionToFallbackFormat[windowData->swapchainComposition];
        windowData->usingFallbackFormat = true;
        hasValidSwapchainComposition = VULKAN_INTERNAL_VerifySwapSurfaceFormat(
            windowData->format,
            windowData->colorSpace,
            swapchainSupportDetails.formats,
            swapchainSupportDetails.formatsLength);
    }

    hasValidPresentMode = VULKAN_INTERNAL_VerifySwapPresentMode(
        SDLToVK_PresentMode[windowData->presentMode],
        swapchainSupportDetails.presentModes,
        swapchainSupportDetails.presentModesLength);

    if (!hasValidSwapchainComposition || !hasValidPresentMode) {
        if (swapchainSupportDetails.formatsLength > 0) {
            SDL_free(swapchainSupportDetails.formats);
        }

        if (swapchainSupportDetails.presentModesLength > 0) {
            SDL_free(swapchainSupportDetails.presentModes);
        }

        if (!hasValidSwapchainComposition) {
            SET_STRING_ERROR_AND_RETURN("Device does not support requested swapchain composition!", false);
        }
        if (!hasValidPresentMode) {
            SET_STRING_ERROR_AND_RETURN("Device does not support requested present_mode!", false);
        }
        return false;
    }

    // NVIDIA + Win32 can return 0 extent when the window is minimized. Try again!
    if (swapchainSupportDetails.capabilities.currentExtent.width == 0 ||
        swapchainSupportDetails.capabilities.currentExtent.height == 0) {
        if (swapchainSupportDetails.formatsLength > 0) {
            SDL_free(swapchainSupportDetails.formats);
        }
        if (swapchainSupportDetails.presentModesLength > 0) {
            SDL_free(swapchainSupportDetails.presentModes);
        }
        return VULKAN_INTERNAL_TRY_AGAIN;
    }

    Uint32 requestedImageCount = renderer->allowedFramesInFlight;

    bool allowPreTransform = SDL_GetBooleanProperty(
        SDL_GetWindowProperties(windowData->window),
        SDL_PROP_GPU_SWAPCHAIN_ALLOW_PRETRANSFORM_BOOLEAN,
        false);
#ifdef SDL_PLATFORM_APPLE
    const bool isApple = true;
#else
    const bool isApple = false;
#endif
#if defined(SDL_PLATFORM_ANDROID) || defined(SDL_PLATFORM_OPENHARMONY)
    const bool isAndroidOrOpenHarmony = true;
#else
    const bool isAndroidOrOpenHarmony = false;
#endif
    VulkanSwapchainTransformSelection transformSelection = VULKAN_INTERNAL_SelectSwapchainTransformAndExtent(
        &swapchainSupportDetails.capabilities,
        windowData->swapchainCreateWidth,
        windowData->swapchainCreateHeight,
        allowPreTransform,
        isApple,
        isAndroidOrOpenHarmony);
    windowData->allowPreTransform = allowPreTransform;
    windowData->swapchainTransform = transformSelection.sdlTransform;
    windowData->preTransformMatchedSurface = transformSelection.matchedCurrentTransform;
    windowData->width = transformSelection.imageExtent.width;
    windowData->height = transformSelection.imageExtent.height;

    if (swapchainSupportDetails.capabilities.maxImageCount > 0 &&
        requestedImageCount > swapchainSupportDetails.capabilities.maxImageCount) {
        requestedImageCount = swapchainSupportDetails.capabilities.maxImageCount;
    }

    if (requestedImageCount < swapchainSupportDetails.capabilities.minImageCount) {
        requestedImageCount = swapchainSupportDetails.capabilities.minImageCount;
    }

    if (windowData->presentMode == SDL_GPU_PRESENTMODE_MAILBOX) {
        /* Required for proper triple-buffering.
         * Note that this is below the above maxImageCount check!
         * If the driver advertises MAILBOX but does not support 3 swap
         * images, it's not real mailbox support, so let it fail hard.
         * -flibit
         */
        requestedImageCount = SDL_max(requestedImageCount, 3);
    }

    // Default to opaque, if available, followed by inherit, and overwrite with a value that supports transparency, if necessary.
    if (swapchainSupportDetails.capabilities.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) {
        compositeAlphaFlag = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    } else if (swapchainSupportDetails.capabilities.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR) {
        compositeAlphaFlag = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    }

    if ((windowData->window->flags & SDL_WINDOW_TRANSPARENT) || !compositeAlphaFlag) {
        if (swapchainSupportDetails.capabilities.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR) {
            compositeAlphaFlag = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
        } else if (swapchainSupportDetails.capabilities.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR) {
            compositeAlphaFlag = VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR;
        } else if (swapchainSupportDetails.capabilities.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR) {
            compositeAlphaFlag = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
        } else {
            SDL_LogWarn(SDL_LOG_CATEGORY_GPU, "SDL_WINDOW_TRANSPARENT flag set, but no suitable swapchain composite alpha value supported!");
        }
    }

    swapchainCreateInfo.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    swapchainCreateInfo.pNext = NULL;
    swapchainCreateInfo.flags = 0;
    swapchainCreateInfo.surface = windowData->surface;
    swapchainCreateInfo.minImageCount = requestedImageCount;
    swapchainCreateInfo.imageFormat = windowData->format;
    swapchainCreateInfo.imageColorSpace = windowData->colorSpace;
    swapchainCreateInfo.imageExtent.width = windowData->width;
    swapchainCreateInfo.imageExtent.height = windowData->height;
    swapchainCreateInfo.imageArrayLayers = 1;
    swapchainCreateInfo.imageUsage =
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
        VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    swapchainCreateInfo.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    swapchainCreateInfo.queueFamilyIndexCount = 0;
    swapchainCreateInfo.pQueueFamilyIndices = NULL;
    swapchainCreateInfo.preTransform = transformSelection.preTransform;
    swapchainCreateInfo.compositeAlpha = compositeAlphaFlag;
    swapchainCreateInfo.presentMode = SDLToVK_PresentMode[windowData->presentMode];
    swapchainCreateInfo.clipped = VK_TRUE;
    // The old swapchain could belong to a surface that no longer exists due to app switching.
    swapchainCreateInfo.oldSwapchain = windowData->needsSurfaceRecreate ? (VkSwapchainKHR)0 : windowData->swapchain;
    vulkanResult = renderer->vkCreateSwapchainKHR(
        renderer->logicalDevice,
        &swapchainCreateInfo,
        NULL,
        &windowData->swapchain);

    if (swapchainCreateInfo.oldSwapchain != VK_NULL_HANDLE) {
        renderer->vkDestroySwapchainKHR(renderer->logicalDevice, swapchainCreateInfo.oldSwapchain, NULL);
    }

    if (swapchainSupportDetails.formatsLength > 0) {
        SDL_free(swapchainSupportDetails.formats);
    }
    if (swapchainSupportDetails.presentModesLength > 0) {
        SDL_free(swapchainSupportDetails.presentModes);
    }

    if (vulkanResult != VK_SUCCESS) {
        windowData->swapchain = VK_NULL_HANDLE;
        CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkCreateSwapchainKHR, false);
    }

    vulkanResult = renderer->vkGetSwapchainImagesKHR(
        renderer->logicalDevice,
        windowData->swapchain,
        &windowData->imageCount,
        NULL);
    CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkGetSwapchainImagesKHR, false);

    windowData->textureContainers = SDL_malloc(
        sizeof(VulkanTextureContainer) * windowData->imageCount);

    if (!windowData->textureContainers) { // OOM
        renderer->vkDestroySwapchainKHR(
            renderer->logicalDevice,
            windowData->swapchain,
            NULL);
        windowData->swapchain = VK_NULL_HANDLE;
        return false;
    }

    swapchainImages = SDL_stack_alloc(VkImage, windowData->imageCount);

    vulkanResult = renderer->vkGetSwapchainImagesKHR(
        renderer->logicalDevice,
        windowData->swapchain,
        &windowData->imageCount,
        swapchainImages);
    CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkGetSwapchainImagesKHR, false);

    for (i = 0; i < windowData->imageCount; i += 1) {

        // Initialize dummy container
        SDL_zero(windowData->textureContainers[i]);
        windowData->textureContainers[i].canBeCycled = false;
        SDL_GPU_InitTextureBacking(&windowData->textureContainers[i].header, false);
        windowData->textureContainers[i].textureCapacity = 1;
        windowData->textureContainers[i].textures = &windowData->textureContainers[i].activeTexture;
        windowData->textureContainers[i].header.info.width = windowData->width;
        windowData->textureContainers[i].header.info.height = windowData->height;
        windowData->textureContainers[i].header.info.layer_count_or_depth = 1;
        windowData->textureContainers[i].header.info.format = SwapchainCompositionToSDLFormat(
            windowData->swapchainComposition,
            windowData->usingFallbackFormat);
        windowData->textureContainers[i].header.info.type = SDL_GPU_TEXTURETYPE_2D;
        windowData->textureContainers[i].header.info.num_levels = 1;
        windowData->textureContainers[i].header.info.sample_count = SDL_GPU_SAMPLECOUNT_1;
        windowData->textureContainers[i].header.info.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;

        windowData->textureContainers[i].activeTexture = SDL_calloc(1, sizeof(VulkanTexture));
        windowData->textureContainers[i].activeTexture->image = swapchainImages[i];

        // Swapchain memory is managed by the driver
        windowData->textureContainers[i].activeTexture->usedRegion = NULL;

        windowData->textureContainers[i].activeTexture->imageFormat = windowData->format;
        windowData->textureContainers[i].activeTexture->swizzle = windowData->swapchainSwizzle;
        windowData->textureContainers[i].activeTexture->aspectFlags = VK_IMAGE_ASPECT_COLOR_BIT;
        windowData->textureContainers[i].activeTexture->depth = 1;
        windowData->textureContainers[i].activeTexture->usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
        windowData->textureContainers[i].activeTexture->levelCount = 1;
        windowData->textureContainers[i].activeTexture->layerCount = 1;
        windowData->textureContainers[i].activeTexture->type = SDL_GPU_TEXTURETYPE_2D;
        windowData->textureContainers[i].activeTexture->container = &windowData->textureContainers[i];
        SDL_SetAtomicInt(&windowData->textureContainers[i].activeTexture->referenceCount, 0);

        // Create slice
        windowData->textureContainers[i].activeTexture->subresourceCount = 1;
        windowData->textureContainers[i].activeTexture->subresources = SDL_malloc(sizeof(VulkanTextureSubresource));
        windowData->textureContainers[i].activeTexture->subresources[0].parent = windowData->textureContainers[i].activeTexture;
        windowData->textureContainers[i].activeTexture->subresources[0].layer = 0;
        windowData->textureContainers[i].activeTexture->subresources[0].level = 0;
        windowData->textureContainers[i].activeTexture->subresources[0].renderTargetViews = SDL_malloc(sizeof(VkImageView));
        if (!VULKAN_INTERNAL_CreateRenderTargetView(
            renderer,
            windowData->textureContainers[i].activeTexture,
            0,
            0,
            windowData->format,
            windowData->swapchainSwizzle,
            &windowData->textureContainers[i].activeTexture->subresources[0].renderTargetViews[0])) {
            renderer->vkDestroySwapchainKHR(
                renderer->logicalDevice,
                windowData->swapchain,
                NULL);
            windowData->swapchain = VK_NULL_HANDLE;
            return false;
        }
    }

    SDL_stack_free(swapchainImages);

    semaphoreCreateInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    semaphoreCreateInfo.pNext = NULL;
    semaphoreCreateInfo.flags = 0;

    for (i = 0; i < MAX_FRAMES_IN_FLIGHT; i += 1) {
        vulkanResult = renderer->vkCreateSemaphore(
            renderer->logicalDevice,
            &semaphoreCreateInfo,
            NULL,
            &windowData->imageAvailableSemaphore[i]);

        if (vulkanResult != VK_SUCCESS) {
            renderer->vkDestroySwapchainKHR(
                renderer->logicalDevice,
                windowData->swapchain,
                NULL);
            windowData->swapchain = VK_NULL_HANDLE;
            CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkCreateSemaphore, false);
        }

        windowData->inFlightFences[i] = NULL;
    }

    windowData->renderFinishedSemaphore = SDL_malloc(
        sizeof(VkSemaphore) * windowData->imageCount);
    for (i = 0; i < windowData->imageCount; i += 1) {
        vulkanResult = renderer->vkCreateSemaphore(
            renderer->logicalDevice,
            &semaphoreCreateInfo,
            NULL,
            &windowData->renderFinishedSemaphore[i]);

        if (vulkanResult != VK_SUCCESS) {
            renderer->vkDestroySwapchainKHR(
                renderer->logicalDevice,
                windowData->swapchain,
                NULL);
            windowData->swapchain = VK_NULL_HANDLE;
            CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkCreateSemaphore, false);
        }
    }

    windowData->needsSwapchainRecreate = false;
    return true;
}

// Command Buffers

static bool VULKAN_INTERNAL_BeginCommandBuffer(
    VulkanRenderer *renderer,
    VulkanCommandBuffer *commandBuffer)
{
    VkCommandBufferBeginInfo beginInfo;
    VkResult result;

    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.pNext = NULL;
    beginInfo.flags = 0;
    beginInfo.pInheritanceInfo = NULL;
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

    result = renderer->vkBeginCommandBuffer(
        commandBuffer->commandBuffer,
        &beginInfo);

    CHECK_VULKAN_ERROR_AND_RETURN(result, vkBeginCommandBuffer, false);

    return true;
}

static bool VULKAN_INTERNAL_EndCommandBuffer(
    VulkanRenderer *renderer,
    VulkanCommandBuffer *commandBuffer)
{
    VkResult result = renderer->vkEndCommandBuffer(
        commandBuffer->commandBuffer);

    CHECK_VULKAN_ERROR_AND_RETURN(result, vkEndCommandBuffer, false);

    return true;
}

static void VULKAN_DestroyDevice(
    SDL_GPUDevice *device)
{
    VulkanRenderer *renderer = (VulkanRenderer *)device->driverData;
    VulkanMemorySubAllocator *allocator;

    VULKAN_Wait(device->driverData);

    for (Sint32 i = renderer->claimedWindowCount - 1; i >= 0; i -= 1) {
        VULKAN_ReleaseWindow(device->driverData, renderer->claimedWindows[i]->window);
    }

    SDL_free(renderer->claimedWindows);

    VULKAN_Wait(device->driverData);

    VULKAN_INTERNAL_DrainRetiredBindlessResources(renderer, true);
    VULKAN_INTERNAL_PerformPendingDestroys(renderer);

    SDL_free(renderer->submittedCommandBuffers);
    SDL_free(renderer->activeCommandBuffers);

    for (Uint32 i = 0; i < renderer->uniformBufferPoolCount; i += 1) {
        VULKAN_INTERNAL_DestroyBuffer(
            renderer,
            renderer->uniformBufferPool[i]->buffer);
        SDL_free(renderer->uniformBufferPool[i]);
    }
    SDL_free(renderer->uniformBufferPool);

    for (Uint32 i = 0; i < renderer->rtStagingBufferPoolCount; i += 1) {
        VULKAN_INTERNAL_DestroyBuffer(
            renderer,
            renderer->rtStagingBufferPool[i]);
    }
    SDL_free(renderer->rtStagingBufferPool);

    for (Uint32 i = 0; i < renderer->descriptorSetCachePoolCount; i += 1) {
        VULKAN_INTERNAL_DestroyDescriptorSetCache(
            renderer,
            renderer->descriptorSetCachePool[i]);
    }
    SDL_free(renderer->descriptorSetCachePool);

    for (Uint32 i = 0; i < renderer->fencePool.availableFenceCount; i += 1) {
        if (renderer->fencePool.availableFences[i]->timingSlot != NULL) {
            renderer->vkDestroyQueryPool(
                renderer->logicalDevice,
                renderer->fencePool.availableFences[i]->timingSlot->pool,
                NULL);
            SDL_free(renderer->fencePool.availableFences[i]->timingSlot);
        }
        renderer->vkDestroyFence(
            renderer->logicalDevice,
            renderer->fencePool.availableFences[i]->fence,
            NULL);

        SDL_free(renderer->fencePool.availableFences[i]);
    }
    SDL_free(renderer->fencePool.availableFences);

    for (Uint32 i = 0; i < renderer->fencePool.availableTimingSlotCount; i += 1) {
        renderer->vkDestroyQueryPool(
            renderer->logicalDevice,
            renderer->fencePool.availableTimingSlots[i]->pool,
            NULL);
        SDL_free(renderer->fencePool.availableTimingSlots[i]);
    }
    SDL_free(renderer->fencePool.availableTimingSlots);
    SDL_DestroyMutex(renderer->fencePool.lock);

    SDL_DestroyHashTable(renderer->commandPoolHashTable);
    SDL_DestroyHashTable(renderer->renderPassHashTable);
    SDL_DestroyHashTable(renderer->framebufferHashTable);
    SDL_DestroyHashTable(renderer->graphicsPipelineResourceLayoutHashTable);
    SDL_DestroyHashTable(renderer->computePipelineResourceLayoutHashTable);
    SDL_DestroyHashTable(renderer->descriptorSetLayoutHashTable);

    if (renderer->bindlessDescriptorSetLayout != VK_NULL_HANDLE) {
        renderer->vkDestroyDescriptorSetLayout(renderer->logicalDevice, renderer->bindlessDescriptorSetLayout, NULL);
        renderer->bindlessDescriptorSetLayout = VK_NULL_HANDLE;
    }

    for (Uint32 i = 0; i < SDL_arraysize(renderer->subsampledSamplers); i += 1) {
        if (renderer->subsampledSamplers[i] != VK_NULL_HANDLE) {
            renderer->vkDestroySampler(renderer->logicalDevice, renderer->subsampledSamplers[i], NULL);
            renderer->subsampledSamplers[i] = VK_NULL_HANDLE;
        }
    }

    for (Uint32 i = 0; i < VK_MAX_MEMORY_TYPES; i += 1) {
        allocator = &renderer->memoryAllocator->subAllocators[i];

        for (Sint32 j = allocator->allocationCount - 1; j >= 0; j -= 1) {
            for (Sint32 k = allocator->allocations[j]->usedRegionCount - 1; k >= 0; k -= 1) {
                VULKAN_INTERNAL_RemoveMemoryUsedRegion(
                    renderer,
                    allocator->allocations[j]->usedRegions[k]);
            }

            VULKAN_INTERNAL_DeallocateMemory(
                renderer,
                allocator,
                j);
        }

        SDL_free(renderer->memoryAllocator->subAllocators[i].allocations);

        SDL_free(renderer->memoryAllocator->subAllocators[i].sortedFreeRegions);
    }

    SDL_free(renderer->memoryAllocator);

    SDL_free(renderer->texturesToDestroy);
    SDL_free(renderer->buffersToDestroy);
    SDL_free(renderer->graphicsPipelinesToDestroy);
    SDL_free(renderer->computePipelinesToDestroy);
    SDL_free(renderer->shadersToDestroy);
    SDL_free(renderer->samplersToDestroy);
    SDL_free(renderer->timestampQueryPoolsToDestroy);
    SDL_free(renderer->resourceTablesToDestroy);
    SDL_free(renderer->retiredBindlessTextures);
    SDL_free(renderer->retiredBindlessSamplers);
    SDL_free(renderer->retiredBindlessBuffers);
    SDL_free(renderer->accelerationStructuresToDestroy);
    SDL_free(renderer->framebuffersToDestroy);
    SDL_free(renderer->allocationsToDefrag);

    SDL_DestroyMutex(renderer->allocatorLock);
    SDL_DestroyMutex(renderer->disposeLock);
    SDL_DestroyMutex(renderer->submitLock);
    SDL_DestroyMutex(renderer->acquireCommandBufferLock);
    SDL_DestroyMutex(renderer->acquireUniformBufferLock);
    SDL_DestroyMutex(renderer->rtStagingBufferPoolLock);
    SDL_DestroyMutex(renderer->renderPassFetchLock);
    SDL_DestroyMutex(renderer->framebufferFetchLock);
    SDL_DestroyMutex(renderer->graphicsPipelineLayoutFetchLock);
    SDL_DestroyMutex(renderer->computePipelineLayoutFetchLock);
    SDL_DestroyMutex(renderer->descriptorSetLayoutFetchLock);
    SDL_DestroyMutex(renderer->windowLock);

    if (renderer->pipelineCache != VK_NULL_HANDLE) {
        renderer->vkDestroyPipelineCache(renderer->logicalDevice, renderer->pipelineCache, NULL);
        renderer->pipelineCache = VK_NULL_HANDLE;
    }

    renderer->vkDestroyDevice(renderer->logicalDevice, NULL);
    renderer->vkDestroyInstance(renderer->instance, NULL);

#ifdef HAVE_GPU_OPENXR
    if (renderer->xr) {
        renderer->xr->xrDestroyInstance(renderer->xrInstance);
        SDL_free(renderer->xr);
        SDL_OpenXR_UnloadLibrary();
    }
#endif
    SDL_DestroyProperties(renderer->props);

    SDL_free(renderer);
    SDL_free(device);
    SDL_Vulkan_UnloadLibrary();
}

static SDL_PropertiesID VULKAN_GetDeviceProperties(
    SDL_GPUDevice *device)
{
    VulkanRenderer *renderer = (VulkanRenderer *)device->driverData;
    return renderer->props;
}

static void *VULKAN_GetPipelineCacheData(
    SDL_GPURenderer *driverData,
    size_t *size)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    VkResult vulkanResult;
    size_t dataSize = 0;
    void *data = NULL;

    if (renderer->pipelineCache == VK_NULL_HANDLE) {
        SDL_SetError("Vulkan pipeline cache is not available");
        return NULL;
    }

    for (int attempt = 0; attempt < 4; attempt += 1) {
        vulkanResult = renderer->vkGetPipelineCacheData(
            renderer->logicalDevice,
            renderer->pipelineCache,
            &dataSize,
            NULL);
        if (vulkanResult != VK_SUCCESS) {
            SDL_free(data);
            CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkGetPipelineCacheData, NULL);
        }

        if (dataSize == 0) {
            SDL_free(data);
            *size = 0;
            SDL_SetError("Vulkan pipeline cache is empty");
            return NULL;
        }

        void *resized = SDL_realloc(data, dataSize);
        if (resized == NULL) {
            SDL_free(data);
            return NULL;
        }
        data = resized;

        vulkanResult = renderer->vkGetPipelineCacheData(
            renderer->logicalDevice,
            renderer->pipelineCache,
            &dataSize,
            data);
        if (vulkanResult == VK_SUCCESS) {
            *size = dataSize;
            return data;
        }
        if (vulkanResult != VK_INCOMPLETE) {
            SDL_free(data);
            CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkGetPipelineCacheData, NULL);
        }
    }

    SDL_free(data);
    SDL_SetError("Vulkan pipeline cache grew repeatedly while querying data");
    return NULL;
}

static DescriptorSetCache *VULKAN_INTERNAL_AcquireDescriptorSetCache(
    VulkanRenderer *renderer)
{
    DescriptorSetCache *cache;

    if (renderer->descriptorSetCachePoolCount == 0) {
        cache = SDL_malloc(sizeof(DescriptorSetCache));
        cache->poolCount = 0;
        cache->pools = NULL;
    } else {
        cache = renderer->descriptorSetCachePool[renderer->descriptorSetCachePoolCount - 1];
        renderer->descriptorSetCachePoolCount -= 1;
    }

    return cache;
}

static void VULKAN_INTERNAL_ReturnDescriptorSetCacheToPool(
    VulkanRenderer *renderer,
    DescriptorSetCache *descriptorSetCache)
{
    EXPAND_ARRAY_IF_NEEDED(
        renderer->descriptorSetCachePool,
        DescriptorSetCache *,
        renderer->descriptorSetCachePoolCount + 1,
        renderer->descriptorSetCachePoolCapacity,
        renderer->descriptorSetCachePoolCapacity * 2);

    renderer->descriptorSetCachePool[renderer->descriptorSetCachePoolCount] = descriptorSetCache;
    renderer->descriptorSetCachePoolCount += 1;

    for (Uint32 i = 0; i < descriptorSetCache->poolCount; i += 1) {
        descriptorSetCache->pools[i].descriptorSetIndex = 0;
    }
}

static VkDescriptorSet VULKAN_INTERNAL_FetchDescriptorSet(
    VulkanRenderer *renderer,
    VulkanCommandBuffer *vulkanCommandBuffer,
    DescriptorSetLayout *descriptorSetLayout)
{
    // Grow the pool to meet the descriptor set layout ID
    if (descriptorSetLayout->ID >= vulkanCommandBuffer->descriptorSetCache->poolCount) {
        vulkanCommandBuffer->descriptorSetCache->pools = SDL_realloc(
            vulkanCommandBuffer->descriptorSetCache->pools,
            sizeof(DescriptorSetPool) * (descriptorSetLayout->ID + 1));

        for (Uint32 i = vulkanCommandBuffer->descriptorSetCache->poolCount; i < descriptorSetLayout->ID + 1; i += 1) {
            SDL_zero(vulkanCommandBuffer->descriptorSetCache->pools[i]);
        }

        vulkanCommandBuffer->descriptorSetCache->poolCount = descriptorSetLayout->ID + 1;
    }

    DescriptorSetPool *pool =
        &vulkanCommandBuffer->descriptorSetCache->pools[descriptorSetLayout->ID];

    if (pool->descriptorSetIndex == pool->descriptorSetCount) {
        if (!VULKAN_INTERNAL_AllocateDescriptorsFromPool(
            renderer,
            descriptorSetLayout,
            pool)) {
            return VK_NULL_HANDLE;
        }
    }

    VkDescriptorSet descriptorSet = pool->descriptorSets[pool->descriptorSetIndex];
    pool->descriptorSetIndex += 1;

    return descriptorSet;
}

static void VULKAN_INTERNAL_BindGraphicsDescriptorSets(
    VulkanRenderer *renderer,
    VulkanCommandBuffer *commandBuffer)
{
    VulkanGraphicsPipelineResourceLayout *resourceLayout;
    DescriptorSetLayout *descriptorSetLayout;
    VkWriteDescriptorSet writeDescriptorSets[
        (MAX_TEXTURE_SAMPLERS_PER_STAGE +
        MAX_STORAGE_TEXTURES_PER_STAGE +
        MAX_STORAGE_BUFFERS_PER_STAGE +
        MAX_STORAGE_WRITE_TEXTURES +
        MAX_STORAGE_WRITE_BUFFERS +
        MAX_UNIFORM_BUFFERS_PER_STAGE) * 2];
    VkDescriptorBufferInfo bufferInfos[(MAX_STORAGE_BUFFERS_PER_STAGE + MAX_STORAGE_WRITE_BUFFERS + MAX_UNIFORM_BUFFERS_PER_STAGE) * 2];
    VkDescriptorImageInfo imageInfos[(MAX_TEXTURE_SAMPLERS_PER_STAGE + MAX_STORAGE_TEXTURES_PER_STAGE + MAX_STORAGE_WRITE_TEXTURES) * 2];
    Uint32 vertexDynamicOffsets[MAX_UNIFORM_BUFFERS_PER_STAGE];
    Uint32 fragmentDynamicOffsets[MAX_UNIFORM_BUFFERS_PER_STAGE];
    Uint32 dynamicOffsets[MAX_UNIFORM_BUFFERS_PER_STAGE * 2];
    Uint32 writeCount = 0;
    Uint32 bufferInfoCount = 0;
    Uint32 imageInfoCount = 0;
    Uint32 vertexDynamicOffsetCount = 0;
    Uint32 fragmentDynamicOffsetCount = 0;

    const bool needUpdate03 =
        commandBuffer->needNewVertexResourceDescriptorSet ||
        commandBuffer->needNewVertexUniformDescriptorSet ||
        commandBuffer->needNewVertexUniformOffsets ||
        commandBuffer->needNewFragmentResourceDescriptorSet ||
        commandBuffer->needNewFragmentUniformDescriptorSet ||
        commandBuffer->needNewFragmentUniformOffsets;

    if (
        !commandBuffer->needVertexBufferBind &&
        !needUpdate03 &&
        !commandBuffer->needBindRenderResourceTable
    ) {
        return;
    }

    if (commandBuffer->needVertexBufferBind && commandBuffer->vertexBufferCount > 0) {
        renderer->vkCmdBindVertexBuffers(
            commandBuffer->commandBuffer,
            0,
            commandBuffer->vertexBufferCount,
            commandBuffer->vertexBuffers,
            commandBuffer->vertexBufferOffsets);

        commandBuffer->needVertexBufferBind = false;
    }

    resourceLayout = commandBuffer->currentGraphicsPipeline->resourceLayout;

    const bool bindResourceTable =
        resourceLayout->usesResourceTable &&
        commandBuffer->boundRenderResourceTable != NULL;

    bool dirtySets[5];
    dirtySets[0] = commandBuffer->needNewVertexResourceDescriptorSet;
    dirtySets[1] =
        commandBuffer->needNewVertexUniformDescriptorSet ||
        (commandBuffer->needNewVertexUniformOffsets && resourceLayout->numVertexUniformBuffers > 0);
    dirtySets[2] = commandBuffer->needNewFragmentResourceDescriptorSet;
    dirtySets[3] =
        commandBuffer->needNewFragmentUniformDescriptorSet ||
        (commandBuffer->needNewFragmentUniformOffsets && resourceLayout->numFragmentUniformBuffers > 0);
    dirtySets[4] = bindResourceTable && commandBuffer->needBindRenderResourceTable;

    if (commandBuffer->needNewVertexResourceDescriptorSet) {
        descriptorSetLayout = resourceLayout->descriptorSetLayouts[0];

        commandBuffer->vertexResourceDescriptorSet = VULKAN_INTERNAL_FetchDescriptorSet(
            renderer,
            commandBuffer,
            descriptorSetLayout);

        Uint32 bindingIndex = 0;

        for (Uint32 i = 0; i < resourceLayout->numVertexSamplers; i += 1) {
            VkWriteDescriptorSet *currentWriteDescriptorSet = &writeDescriptorSets[writeCount];

            currentWriteDescriptorSet->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            currentWriteDescriptorSet->pNext = NULL;
            currentWriteDescriptorSet->descriptorCount = 1;
            currentWriteDescriptorSet->descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            currentWriteDescriptorSet->dstArrayElement = 0;
            currentWriteDescriptorSet->dstBinding = bindingIndex;
            currentWriteDescriptorSet->dstSet = commandBuffer->vertexResourceDescriptorSet;
            currentWriteDescriptorSet->pTexelBufferView = NULL;
            currentWriteDescriptorSet->pBufferInfo = NULL;

            imageInfos[imageInfoCount].sampler = commandBuffer->vertexSamplerBindings[i];
            imageInfos[imageInfoCount].imageView = commandBuffer->vertexSamplerTextureViewBindings[i];
            imageInfos[imageInfoCount].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

            currentWriteDescriptorSet->pImageInfo = &imageInfos[imageInfoCount];

            writeCount += 1;
            imageInfoCount += 1;
            bindingIndex += 1;
        }

        for (Uint32 i = 0; i < resourceLayout->numReadonlyVertexStorageTextures; i += 1) {
            VkWriteDescriptorSet *currentWriteDescriptorSet = &writeDescriptorSets[writeCount];

            currentWriteDescriptorSet->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            currentWriteDescriptorSet->pNext = NULL;
            currentWriteDescriptorSet->descriptorCount = 1;
            currentWriteDescriptorSet->descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; // Yes, we are declaring a storage image as a sampled image, because shaders are stupid.
            currentWriteDescriptorSet->dstArrayElement = 0;
            currentWriteDescriptorSet->dstBinding = bindingIndex;
            currentWriteDescriptorSet->dstSet = commandBuffer->vertexResourceDescriptorSet;
            currentWriteDescriptorSet->pTexelBufferView = NULL;
            currentWriteDescriptorSet->pBufferInfo = NULL;

            imageInfos[imageInfoCount].sampler = VK_NULL_HANDLE;
            imageInfos[imageInfoCount].imageView = commandBuffer->readOnlyVertexStorageTextureViewBindings[i];
            imageInfos[imageInfoCount].imageLayout = VK_IMAGE_LAYOUT_GENERAL;

            currentWriteDescriptorSet->pImageInfo = &imageInfos[imageInfoCount];

            writeCount += 1;
            imageInfoCount += 1;
            bindingIndex += 1;
        }

        for (Uint32 i = 0; i < resourceLayout->numReadonlyVertexStorageBuffers; i += 1) {
            VkWriteDescriptorSet *currentWriteDescriptorSet = &writeDescriptorSets[writeCount];

            currentWriteDescriptorSet->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            currentWriteDescriptorSet->pNext = NULL;
            currentWriteDescriptorSet->descriptorCount = 1;
            currentWriteDescriptorSet->descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            currentWriteDescriptorSet->dstArrayElement = 0;
            currentWriteDescriptorSet->dstBinding = bindingIndex;
            currentWriteDescriptorSet->dstSet = commandBuffer->vertexResourceDescriptorSet;
            currentWriteDescriptorSet->pTexelBufferView = NULL;
            currentWriteDescriptorSet->pImageInfo = NULL;

            bufferInfos[bufferInfoCount].buffer = commandBuffer->readOnlyVertexStorageBufferBindings[i];
            bufferInfos[bufferInfoCount].offset = 0;
            bufferInfos[bufferInfoCount].range = VK_WHOLE_SIZE;

            currentWriteDescriptorSet->pBufferInfo = &bufferInfos[bufferInfoCount];

            writeCount += 1;
            bufferInfoCount += 1;
            bindingIndex += 1;
        }

        for (Uint32 i = 0; i < resourceLayout->numReadWriteVertexStorageTextures; i += 1) {
            VkWriteDescriptorSet *currentWriteDescriptorSet = &writeDescriptorSets[writeCount];

            currentWriteDescriptorSet->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            currentWriteDescriptorSet->pNext = NULL;
            currentWriteDescriptorSet->descriptorCount = 1;
            currentWriteDescriptorSet->descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            currentWriteDescriptorSet->dstArrayElement = 0;
            currentWriteDescriptorSet->dstBinding = bindingIndex;
            currentWriteDescriptorSet->dstSet = commandBuffer->vertexResourceDescriptorSet;
            currentWriteDescriptorSet->pTexelBufferView = NULL;
            currentWriteDescriptorSet->pBufferInfo = NULL;

            imageInfos[imageInfoCount].sampler = VK_NULL_HANDLE;
            imageInfos[imageInfoCount].imageView = commandBuffer->readWriteVertexStorageTextureViewBindings[i];
            imageInfos[imageInfoCount].imageLayout = VK_IMAGE_LAYOUT_GENERAL;

            currentWriteDescriptorSet->pImageInfo = &imageInfos[imageInfoCount];

            writeCount += 1;
            imageInfoCount += 1;
            bindingIndex += 1;
        }

        for (Uint32 i = 0; i < resourceLayout->numReadWriteVertexStorageBuffers; i += 1) {
            VkWriteDescriptorSet *currentWriteDescriptorSet = &writeDescriptorSets[writeCount];

            currentWriteDescriptorSet->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            currentWriteDescriptorSet->pNext = NULL;
            currentWriteDescriptorSet->descriptorCount = 1;
            currentWriteDescriptorSet->descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            currentWriteDescriptorSet->dstArrayElement = 0;
            currentWriteDescriptorSet->dstBinding = bindingIndex;
            currentWriteDescriptorSet->dstSet = commandBuffer->vertexResourceDescriptorSet;
            currentWriteDescriptorSet->pTexelBufferView = NULL;
            currentWriteDescriptorSet->pImageInfo = NULL;

            bufferInfos[bufferInfoCount].buffer = commandBuffer->readWriteVertexStorageBufferBindings[i];
            bufferInfos[bufferInfoCount].offset = 0;
            bufferInfos[bufferInfoCount].range = VK_WHOLE_SIZE;

            currentWriteDescriptorSet->pBufferInfo = &bufferInfos[bufferInfoCount];

            writeCount += 1;
            bufferInfoCount += 1;
            bindingIndex += 1;
        }

        commandBuffer->needNewVertexResourceDescriptorSet = false;
    }

    if (commandBuffer->needNewVertexUniformDescriptorSet) {
        descriptorSetLayout = resourceLayout->descriptorSetLayouts[1];

        commandBuffer->vertexUniformDescriptorSet = VULKAN_INTERNAL_FetchDescriptorSet(
            renderer,
            commandBuffer,
            descriptorSetLayout);

        for (Uint32 i = 0; i < resourceLayout->numVertexUniformBuffers; i += 1) {
            VkWriteDescriptorSet *currentWriteDescriptorSet = &writeDescriptorSets[writeCount];

            currentWriteDescriptorSet->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            currentWriteDescriptorSet->pNext = NULL;
            currentWriteDescriptorSet->descriptorCount = 1;
            currentWriteDescriptorSet->descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
            currentWriteDescriptorSet->dstArrayElement = 0;
            currentWriteDescriptorSet->dstBinding = i;
            currentWriteDescriptorSet->dstSet = commandBuffer->vertexUniformDescriptorSet;
            currentWriteDescriptorSet->pTexelBufferView = NULL;
            currentWriteDescriptorSet->pImageInfo = NULL;

            bufferInfos[bufferInfoCount].buffer = commandBuffer->vertexUniformBuffers[i]->buffer->buffer;
            bufferInfos[bufferInfoCount].offset = 0;
            bufferInfos[bufferInfoCount].range = MAX_UBO_SECTION_SIZE;

            currentWriteDescriptorSet->pBufferInfo = &bufferInfos[bufferInfoCount];

            writeCount += 1;
            bufferInfoCount += 1;
        }

        commandBuffer->needNewVertexUniformDescriptorSet = false;
    }

    if (dirtySets[1]) {
        for (Uint32 i = 0; i < resourceLayout->numVertexUniformBuffers; i += 1) {
            vertexDynamicOffsets[vertexDynamicOffsetCount] = commandBuffer->vertexUniformBuffers[i]->drawOffset;
            vertexDynamicOffsetCount += 1;
        }
    }

    if (commandBuffer->needNewFragmentResourceDescriptorSet) {
        descriptorSetLayout = resourceLayout->descriptorSetLayouts[2];

        commandBuffer->fragmentResourceDescriptorSet = VULKAN_INTERNAL_FetchDescriptorSet(
            renderer,
            commandBuffer,
            descriptorSetLayout);

        Uint32 bindingIndex = 0;

        for (Uint32 i = 0; i < resourceLayout->numFragmentSamplers; i += 1) {
            VkWriteDescriptorSet *currentWriteDescriptorSet = &writeDescriptorSets[writeCount];

            currentWriteDescriptorSet->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            currentWriteDescriptorSet->pNext = NULL;
            currentWriteDescriptorSet->descriptorCount = 1;
            currentWriteDescriptorSet->descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            currentWriteDescriptorSet->dstArrayElement = 0;
            currentWriteDescriptorSet->dstBinding = bindingIndex;
            currentWriteDescriptorSet->dstSet = commandBuffer->fragmentResourceDescriptorSet;
            currentWriteDescriptorSet->pTexelBufferView = NULL;
            currentWriteDescriptorSet->pBufferInfo = NULL;

            imageInfos[imageInfoCount].sampler = commandBuffer->fragmentSamplerBindings[i];
            imageInfos[imageInfoCount].imageView = commandBuffer->fragmentSamplerTextureViewBindings[i];
            imageInfos[imageInfoCount].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

            currentWriteDescriptorSet->pImageInfo = &imageInfos[imageInfoCount];

            writeCount += 1;
            imageInfoCount += 1;
            bindingIndex += 1;
        }

        for (Uint32 i = 0; i < resourceLayout->numReadonlyFragmentStorageTextures; i += 1) {
            VkWriteDescriptorSet *currentWriteDescriptorSet = &writeDescriptorSets[writeCount];

            currentWriteDescriptorSet->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            currentWriteDescriptorSet->pNext = NULL;
            currentWriteDescriptorSet->descriptorCount = 1;
            currentWriteDescriptorSet->descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; // Yes, we are declaring a storage image as a sampled image, because shaders are stupid.
            currentWriteDescriptorSet->dstArrayElement = 0;
            currentWriteDescriptorSet->dstBinding = bindingIndex;
            currentWriteDescriptorSet->dstSet = commandBuffer->fragmentResourceDescriptorSet;
            currentWriteDescriptorSet->pTexelBufferView = NULL;
            currentWriteDescriptorSet->pBufferInfo = NULL;

            imageInfos[imageInfoCount].sampler = VK_NULL_HANDLE;
            imageInfos[imageInfoCount].imageView = commandBuffer->readOnlyFragmentStorageTextureViewBindings[i];
            imageInfos[imageInfoCount].imageLayout = VK_IMAGE_LAYOUT_GENERAL;

            currentWriteDescriptorSet->pImageInfo = &imageInfos[imageInfoCount];

            writeCount += 1;
            imageInfoCount += 1;
            bindingIndex += 1;
        }

        for (Uint32 i = 0; i < resourceLayout->numReadonlyFragmentStorageBuffers; i += 1) {
            VkWriteDescriptorSet *currentWriteDescriptorSet = &writeDescriptorSets[writeCount];

            currentWriteDescriptorSet->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            currentWriteDescriptorSet->pNext = NULL;
            currentWriteDescriptorSet->descriptorCount = 1;
            currentWriteDescriptorSet->descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            currentWriteDescriptorSet->dstArrayElement = 0;
            currentWriteDescriptorSet->dstBinding = bindingIndex;
            currentWriteDescriptorSet->dstSet = commandBuffer->fragmentResourceDescriptorSet;
            currentWriteDescriptorSet->pTexelBufferView = NULL;
            currentWriteDescriptorSet->pImageInfo = NULL;

            bufferInfos[bufferInfoCount].buffer = commandBuffer->readOnlyFragmentStorageBufferBindings[i];
            bufferInfos[bufferInfoCount].offset = 0;
            bufferInfos[bufferInfoCount].range = VK_WHOLE_SIZE;

            currentWriteDescriptorSet->pBufferInfo = &bufferInfos[bufferInfoCount];

            writeCount += 1;
            bufferInfoCount += 1;
            bindingIndex += 1;
        }

        for (Uint32 i = 0; i < resourceLayout->numReadWriteFragmentStorageTextures; i += 1) {
            VkWriteDescriptorSet *currentWriteDescriptorSet = &writeDescriptorSets[writeCount];

            currentWriteDescriptorSet->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            currentWriteDescriptorSet->pNext = NULL;
            currentWriteDescriptorSet->descriptorCount = 1;
            currentWriteDescriptorSet->descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            currentWriteDescriptorSet->dstArrayElement = 0;
            currentWriteDescriptorSet->dstBinding = bindingIndex;
            currentWriteDescriptorSet->dstSet = commandBuffer->fragmentResourceDescriptorSet;
            currentWriteDescriptorSet->pTexelBufferView = NULL;
            currentWriteDescriptorSet->pBufferInfo = NULL;

            imageInfos[imageInfoCount].sampler = VK_NULL_HANDLE;
            imageInfos[imageInfoCount].imageView = commandBuffer->readWriteFragmentStorageTextureViewBindings[i];
            imageInfos[imageInfoCount].imageLayout = VK_IMAGE_LAYOUT_GENERAL;

            currentWriteDescriptorSet->pImageInfo = &imageInfos[imageInfoCount];

            writeCount += 1;
            imageInfoCount += 1;
            bindingIndex += 1;
        }

        for (Uint32 i = 0; i < resourceLayout->numReadWriteFragmentStorageBuffers; i += 1) {
            VkWriteDescriptorSet *currentWriteDescriptorSet = &writeDescriptorSets[writeCount];

            currentWriteDescriptorSet->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            currentWriteDescriptorSet->pNext = NULL;
            currentWriteDescriptorSet->descriptorCount = 1;
            currentWriteDescriptorSet->descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            currentWriteDescriptorSet->dstArrayElement = 0;
            currentWriteDescriptorSet->dstBinding = bindingIndex;
            currentWriteDescriptorSet->dstSet = commandBuffer->fragmentResourceDescriptorSet;
            currentWriteDescriptorSet->pTexelBufferView = NULL;
            currentWriteDescriptorSet->pImageInfo = NULL;

            bufferInfos[bufferInfoCount].buffer = commandBuffer->readWriteFragmentStorageBufferBindings[i];
            bufferInfos[bufferInfoCount].offset = 0;
            bufferInfos[bufferInfoCount].range = VK_WHOLE_SIZE;

            currentWriteDescriptorSet->pBufferInfo = &bufferInfos[bufferInfoCount];

            writeCount += 1;
            bufferInfoCount += 1;
            bindingIndex += 1;
        }

        commandBuffer->needNewFragmentResourceDescriptorSet = false;
    }

    if (commandBuffer->needNewFragmentUniformDescriptorSet) {
        descriptorSetLayout = resourceLayout->descriptorSetLayouts[3];

        commandBuffer->fragmentUniformDescriptorSet = VULKAN_INTERNAL_FetchDescriptorSet(
            renderer,
            commandBuffer,
            descriptorSetLayout);

        for (Uint32 i = 0; i < resourceLayout->numFragmentUniformBuffers; i += 1) {
            VkWriteDescriptorSet *currentWriteDescriptorSet = &writeDescriptorSets[writeCount];

            currentWriteDescriptorSet->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            currentWriteDescriptorSet->pNext = NULL;
            currentWriteDescriptorSet->descriptorCount = 1;
            currentWriteDescriptorSet->descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
            currentWriteDescriptorSet->dstArrayElement = 0;
            currentWriteDescriptorSet->dstBinding = i;
            currentWriteDescriptorSet->dstSet = commandBuffer->fragmentUniformDescriptorSet;
            currentWriteDescriptorSet->pTexelBufferView = NULL;
            currentWriteDescriptorSet->pImageInfo = NULL;

            bufferInfos[bufferInfoCount].buffer = commandBuffer->fragmentUniformBuffers[i]->buffer->buffer;
            bufferInfos[bufferInfoCount].offset = 0;
            bufferInfos[bufferInfoCount].range = MAX_UBO_SECTION_SIZE;

            currentWriteDescriptorSet->pBufferInfo = &bufferInfos[bufferInfoCount];

            writeCount += 1;
            bufferInfoCount += 1;
        }

        commandBuffer->needNewFragmentUniformDescriptorSet = false;
    }

    if (dirtySets[3]) {
        for (Uint32 i = 0; i < resourceLayout->numFragmentUniformBuffers; i += 1) {
            fragmentDynamicOffsets[fragmentDynamicOffsetCount] = commandBuffer->fragmentUniformBuffers[i]->drawOffset;
            fragmentDynamicOffsetCount += 1;
        }
    }

    if (writeCount > 0) {
        renderer->vkUpdateDescriptorSets(
            renderer->logicalDevice,
            writeCount,
            writeDescriptorSets,
            0,
            NULL);
    }

    VkDescriptorSet sets[5];
    sets[0] = commandBuffer->vertexResourceDescriptorSet;
    sets[1] = commandBuffer->vertexUniformDescriptorSet;
    sets[2] = commandBuffer->fragmentResourceDescriptorSet;
    sets[3] = commandBuffer->fragmentUniformDescriptorSet;
    sets[4] = VK_NULL_HANDLE;

    if (dirtySets[4]) {
        VULKAN_INTERNAL_TrackResourceTable(commandBuffer, commandBuffer->boundRenderResourceTable);
        sets[4] = commandBuffer->boundRenderResourceTable->descriptorSet;
        commandBuffer->needBindRenderResourceTable = false;
        commandBuffer->activeRenderResourceTable = commandBuffer->boundRenderResourceTable;
        commandBuffer->activeRenderResourceTableLayout = resourceLayout->pipelineLayout;
    } else if ((dirtySets[0] || dirtySets[1] || dirtySets[2] || dirtySets[3]) &&
               commandBuffer->activeRenderResourceTableLayout != resourceLayout->pipelineLayout) {
        // Binding sets 0..3 with a different pipeline layout disturbs set 4 under Vulkan layout rules.
        commandBuffer->activeRenderResourceTable = NULL;
        commandBuffer->activeRenderResourceTableLayout = VK_NULL_HANDLE;
    }

    // Bind only contiguous dirty descriptor set ranges (e.g. firstSet=3, setCount=1 for
    // fragment dynamic UBO offset updates) so unchanged resource/bindless sets are not rebound.
    Uint32 firstSet = 0;
    while (firstSet < 5) {
        while (firstSet < 5 && !dirtySets[firstSet]) {
            firstSet += 1;
        }
        if (firstSet >= 5) {
            break;
        }
        Uint32 endSet = firstSet + 1;
        while (endSet < 5 && dirtySets[endSet]) {
            endSet += 1;
        }

        Uint32 runDynamicOffsetCount = 0;
        if (firstSet <= 1 && endSet > 1) {
            for (Uint32 i = 0; i < vertexDynamicOffsetCount; i += 1) {
                dynamicOffsets[runDynamicOffsetCount] = vertexDynamicOffsets[i];
                runDynamicOffsetCount += 1;
            }
        }
        if (firstSet <= 3 && endSet > 3) {
            for (Uint32 i = 0; i < fragmentDynamicOffsetCount; i += 1) {
                dynamicOffsets[runDynamicOffsetCount] = fragmentDynamicOffsets[i];
                runDynamicOffsetCount += 1;
            }
        }

        renderer->vkCmdBindDescriptorSets(
            commandBuffer->commandBuffer,
            VK_PIPELINE_BIND_POINT_GRAPHICS,
            resourceLayout->pipelineLayout,
            firstSet,
            endSet - firstSet,
            &sets[firstSet],
            runDynamicOffsetCount,
            runDynamicOffsetCount > 0 ? dynamicOffsets : NULL);

        firstSet = endSet;
    }

    commandBuffer->needNewVertexUniformOffsets = false;
    commandBuffer->needNewFragmentUniformOffsets = false;
}

static void VULKAN_DrawIndexedPrimitives(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 numIndices,
    Uint32 numInstances,
    Uint32 firstIndex,
    Sint32 vertexOffset,
    Uint32 firstInstance)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;

    VULKAN_INTERNAL_BindGraphicsDescriptorSets(renderer, vulkanCommandBuffer);

    renderer->vkCmdDrawIndexed(
        vulkanCommandBuffer->commandBuffer,
        numIndices,
        numInstances,
        firstIndex,
        vertexOffset,
        firstInstance);
}

static void VULKAN_DrawPrimitives(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 numVertices,
    Uint32 numInstances,
    Uint32 firstVertex,
    Uint32 firstInstance)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;

    VULKAN_INTERNAL_BindGraphicsDescriptorSets(renderer, vulkanCommandBuffer);

    renderer->vkCmdDraw(
        vulkanCommandBuffer->commandBuffer,
        numVertices,
        numInstances,
        firstVertex,
        firstInstance);
}

static void VULKAN_DrawPrimitivesIndirect(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUBuffer *buffer,
    Uint32 offset,
    Uint32 drawCount)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;
    VulkanBuffer *vulkanBuffer = ((VulkanBufferContainer *)buffer)->activeBuffer;
    Uint32 pitch = sizeof(SDL_GPUIndirectDrawCommand);
    Uint32 i;

    VULKAN_INTERNAL_BindGraphicsDescriptorSets(renderer, vulkanCommandBuffer);

    if (renderer->supportsMultiDrawIndirect) {
        // Real multi-draw!
        renderer->vkCmdDrawIndirect(
            vulkanCommandBuffer->commandBuffer,
            vulkanBuffer->buffer,
            offset,
            drawCount,
            pitch);
    } else {
        // Fake multi-draw...
        for (i = 0; i < drawCount; i += 1) {
            renderer->vkCmdDrawIndirect(
                vulkanCommandBuffer->commandBuffer,
                vulkanBuffer->buffer,
                offset + (pitch * i),
                1,
                pitch);
        }
    }

    VULKAN_INTERNAL_TrackBuffer(vulkanCommandBuffer, vulkanBuffer);
}

static void VULKAN_DrawIndexedPrimitivesIndirect(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUBuffer *buffer,
    Uint32 offset,
    Uint32 drawCount)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;
    VulkanBuffer *vulkanBuffer = ((VulkanBufferContainer *)buffer)->activeBuffer;
    Uint32 pitch = sizeof(SDL_GPUIndexedIndirectDrawCommand);
    Uint32 i;

    VULKAN_INTERNAL_BindGraphicsDescriptorSets(renderer, vulkanCommandBuffer);

    if (renderer->supportsMultiDrawIndirect) {
        // Real multi-draw!
        renderer->vkCmdDrawIndexedIndirect(
            vulkanCommandBuffer->commandBuffer,
            vulkanBuffer->buffer,
            offset,
            drawCount,
            pitch);
    } else {
        // Fake multi-draw...
        for (i = 0; i < drawCount; i += 1) {
            renderer->vkCmdDrawIndexedIndirect(
                vulkanCommandBuffer->commandBuffer,
                vulkanBuffer->buffer,
                offset + (pitch * i),
                1,
                pitch);
        }
    }

    VULKAN_INTERNAL_TrackBuffer(vulkanCommandBuffer, vulkanBuffer);
}

static void VULKAN_DrawPrimitivesIndirectCount(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUBuffer *buffer,
    Uint32 offset,
    SDL_GPUBuffer *countBuffer,
    Uint32 countOffset,
    Uint32 maxDrawCount)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;
    VulkanBuffer *vulkanBuffer = ((VulkanBufferContainer *)buffer)->activeBuffer;
    VulkanBuffer *vulkanCountBuffer = ((VulkanBufferContainer *)countBuffer)->activeBuffer;

    if (!renderer->supportsDrawIndirectCount || maxDrawCount == 0) {
        return;
    }

    VULKAN_INTERNAL_BindGraphicsDescriptorSets(renderer, vulkanCommandBuffer);

    renderer->drawIndirectCount(
        vulkanCommandBuffer->commandBuffer,
        vulkanBuffer->buffer,
        offset,
        vulkanCountBuffer->buffer,
        countOffset,
        maxDrawCount,
        sizeof(SDL_GPUIndirectDrawCommand));

    VULKAN_INTERNAL_TrackBuffer(vulkanCommandBuffer, vulkanBuffer);
    VULKAN_INTERNAL_TrackBuffer(vulkanCommandBuffer, vulkanCountBuffer);
}

static void VULKAN_DrawIndexedPrimitivesIndirectCount(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUBuffer *buffer,
    Uint32 offset,
    SDL_GPUBuffer *countBuffer,
    Uint32 countOffset,
    Uint32 maxDrawCount)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;
    VulkanBuffer *vulkanBuffer = ((VulkanBufferContainer *)buffer)->activeBuffer;
    VulkanBuffer *vulkanCountBuffer = ((VulkanBufferContainer *)countBuffer)->activeBuffer;

    if (!renderer->supportsDrawIndirectCount || maxDrawCount == 0) {
        return;
    }

    VULKAN_INTERNAL_BindGraphicsDescriptorSets(renderer, vulkanCommandBuffer);

    renderer->drawIndexedIndirectCount(
        vulkanCommandBuffer->commandBuffer,
        vulkanBuffer->buffer,
        offset,
        vulkanCountBuffer->buffer,
        countOffset,
        maxDrawCount,
        sizeof(SDL_GPUIndexedIndirectDrawCommand));

    VULKAN_INTERNAL_TrackBuffer(vulkanCommandBuffer, vulkanBuffer);
    VULKAN_INTERNAL_TrackBuffer(vulkanCommandBuffer, vulkanCountBuffer);
}

// Debug Naming

static void VULKAN_INTERNAL_SetBufferName(
    VulkanRenderer *renderer,
    VulkanBuffer *buffer,
    const char *text)
{
    VkDebugUtilsObjectNameInfoEXT nameInfo;

    if (renderer->supportsDebugUtils) {
        nameInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT;
        nameInfo.pNext = NULL;
        nameInfo.pObjectName = text;
        nameInfo.objectType = VK_OBJECT_TYPE_BUFFER;
        nameInfo.objectHandle = (uint64_t)buffer->buffer;

        renderer->vkSetDebugUtilsObjectNameEXT(
            renderer->logicalDevice,
            &nameInfo);
    }
}

static void VULKAN_SetBufferName(
    SDL_GPURenderer *driverData,
    SDL_GPUBuffer *buffer,
    const char *text)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    VulkanBufferContainer *container = (VulkanBufferContainer *)buffer;

    SDL_free(container->debugName);
    container->debugName = SDL_strdup(text);

    for (Uint32 i = 0; i < container->bufferCount; i += 1) {
        VULKAN_INTERNAL_SetBufferName(
            renderer,
            container->buffers[i],
            text);
    }
}

static void VULKAN_INTERNAL_SetTextureName(
    VulkanRenderer *renderer,
    VulkanTexture *texture,
    const char *text)
{
    VkDebugUtilsObjectNameInfoEXT nameInfo;

    if (renderer->supportsDebugUtils) {
        nameInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT;
        nameInfo.pNext = NULL;
        nameInfo.pObjectName = text;
        nameInfo.objectType = VK_OBJECT_TYPE_IMAGE;
        nameInfo.objectHandle = (uint64_t)texture->image;

        renderer->vkSetDebugUtilsObjectNameEXT(
            renderer->logicalDevice,
            &nameInfo);
    }
}

static void VULKAN_SetTextureName(
    SDL_GPURenderer *driverData,
    SDL_GPUTexture *texture,
    const char *text)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    VulkanTextureContainer *container = (VulkanTextureContainer *)texture;

    SDL_free(container->debugName);
    container->debugName = SDL_strdup(text);

    for (Uint32 i = 0; i < container->header.backing_count; i += 1) {
        VULKAN_INTERNAL_SetTextureName(
            renderer,
            container->textures[i],
            text);
    }
}

static void VULKAN_InsertDebugLabel(
    SDL_GPUCommandBuffer *commandBuffer,
    const char *text)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;
    VkDebugUtilsLabelEXT labelInfo;

    if (renderer->supportsDebugUtils) {
        SDL_zero(labelInfo);
        labelInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT;
        labelInfo.pLabelName = text;

        renderer->vkCmdInsertDebugUtilsLabelEXT(
            vulkanCommandBuffer->commandBuffer,
            &labelInfo);
    }
}

static void VULKAN_PushDebugGroup(
    SDL_GPUCommandBuffer *commandBuffer,
    const char *name)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;
    VkDebugUtilsLabelEXT labelInfo;

    if (renderer->supportsDebugUtils) {
        SDL_zero(labelInfo);
        labelInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT;
        labelInfo.pLabelName = name;

        renderer->vkCmdBeginDebugUtilsLabelEXT(
            vulkanCommandBuffer->commandBuffer,
            &labelInfo);
    }
}

static void VULKAN_PopDebugGroup(
    SDL_GPUCommandBuffer *commandBuffer)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;

    if (renderer->supportsDebugUtils) {
        renderer->vkCmdEndDebugUtilsLabelEXT(vulkanCommandBuffer->commandBuffer);
    }
}

static VulkanTexture *VULKAN_INTERNAL_CreateTexture(
    VulkanRenderer *renderer,
    const SDL_GPUTextureCreateInfo *createinfo,
    const char *debugName)
{
    VkResult vulkanResult;
    VkImageCreateInfo imageCreateInfo;
    VkImageCreateFlags imageCreateFlags = 0;
    VkImageViewCreateInfo imageViewCreateInfo;
    Uint8 bindResult;
    const bool transient = (createinfo->usage & SDL_GPU_TEXTUREUSAGE_TRANSIENT) != 0;
    const bool subsampled = (createinfo->usage & SDL_GPU_TEXTUREUSAGE_SUBSAMPLED) != 0;
    VkImageUsageFlags vkUsageFlags = transient
        ? VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT
        : (subsampled ? 0u : (VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT));
    Uint32 layerCount = (createinfo->type == SDL_GPU_TEXTURETYPE_3D) ? 1 : createinfo->layer_count_or_depth;
    Uint32 depth = (createinfo->type == SDL_GPU_TEXTURETYPE_3D) ? createinfo->layer_count_or_depth : 1;

    if (subsampled) {
        if (!renderer->foveationState.caps.supports_subsampled_attachments) {
            SDL_SetError("Subsampled fragment density map attachments are not supported on this Vulkan device");
            return NULL;
        }
        if (renderer->foveationState.maxSubsampledArrayLayers > 0 &&
            layerCount > renderer->foveationState.maxSubsampledArrayLayers) {
            SDL_SetError("Subsampled texture layer count (%u) exceeds device limit (%u)",
                         layerCount, renderer->foveationState.maxSubsampledArrayLayers);
            return NULL;
        }
        imageCreateFlags |= VK_IMAGE_CREATE_SUBSAMPLED_BIT_EXT;
    }

    VulkanTexture *texture = SDL_calloc(1, sizeof(VulkanTexture));
    texture->subsampled = subsampled;
    texture->imageFormat = SDLToVK_TextureFormat[createinfo->format];
    texture->swizzle = SwizzleForSDLFormat(createinfo->format);
    texture->depth = depth;
    texture->usage = createinfo->usage;
    texture->levelCount = createinfo->num_levels;
    texture->layerCount = (createinfo->type == SDL_GPU_TEXTURETYPE_3D) ? 1 : createinfo->layer_count_or_depth;
    texture->type = createinfo->type;
    SDL_SetAtomicInt(&texture->referenceCount, 0);
    SDL_SetAtomicInt(&texture->resourceTableRefCount, 0);

    if (IsDepthFormat(createinfo->format)) {
        texture->aspectFlags = VK_IMAGE_ASPECT_DEPTH_BIT;

        if (IsStencilFormat(createinfo->format)) {
            texture->aspectFlags |= VK_IMAGE_ASPECT_STENCIL_BIT;
        }
    } else {
        texture->aspectFlags = VK_IMAGE_ASPECT_COLOR_BIT;
    }

    if (createinfo->type == SDL_GPU_TEXTURETYPE_CUBE || createinfo->type == SDL_GPU_TEXTURETYPE_CUBE_ARRAY) {
        imageCreateFlags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    } else if (createinfo->type == SDL_GPU_TEXTURETYPE_3D) {
        imageCreateFlags |= VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
    }

    if (createinfo->usage & (SDL_GPU_TEXTUREUSAGE_SAMPLER |
                             SDL_GPU_TEXTUREUSAGE_GRAPHICS_STORAGE_READ |
                             SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_READ)) {
        vkUsageFlags |= VK_IMAGE_USAGE_SAMPLED_BIT;
    }
    if (createinfo->usage & SDL_GPU_TEXTUREUSAGE_COLOR_TARGET) {
        vkUsageFlags |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    }
    if (createinfo->usage & SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET) {
        vkUsageFlags |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    }
    if (createinfo->usage & (SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE |
                             SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_SIMULTANEOUS_READ_WRITE |
                             SDL_GPU_TEXTUREUSAGE_GRAPHICS_STORAGE_WRITE |
                             SDL_GPU_TEXTUREUSAGE_GRAPHICS_STORAGE_SIMULTANEOUS_READ_WRITE)) {
        vkUsageFlags |= VK_IMAGE_USAGE_STORAGE_BIT;
    }

    const bool requestPublicFoveationMap = (createinfo->usage & SDL_GPU_TEXTUREUSAGE_FOVEATION_MAP) != 0;
    const bool requestLegacyFoveationMap = SDL_GetBooleanProperty(createinfo->props, AF_GPU_FOVEATION_MAP_PROPERTY, false);
    if (requestPublicFoveationMap || requestLegacyFoveationMap) {
        const SDL_GPUFoveationCapabilities *fovCaps = &renderer->foveationState.caps;
        const bool density = (fovCaps->method == SDL_GPU_FOVEATIONMETHOD_FRAGMENT_DENSITY_MAP);
        const bool computeWrite = (createinfo->usage & SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE) != 0;
        const SDL_GPUTextureUsageFlags allowedUsage = requestPublicFoveationMap
            ? (SDL_GPU_TEXTUREUSAGE_FOVEATION_MAP |
               (fovCaps->supports_compute_write ? SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE : 0))
            : SDL_GPU_TEXTUREUSAGE_SAMPLER;
        if ((fovCaps->method != SDL_GPU_FOVEATIONMETHOD_FRAGMENT_DENSITY_MAP &&
             fovCaps->method != SDL_GPU_FOVEATIONMETHOD_SHADING_RATE_IMAGE) ||
            createinfo->num_levels != 1 ||
            createinfo->sample_count != SDL_GPU_SAMPLECOUNT_1 ||
            (createinfo->usage & ~allowedUsage) != 0 ||
            createinfo->format != fovCaps->map_format ||
            !((createinfo->type == SDL_GPU_TEXTURETYPE_2D && layerCount == 1) ||
              (fovCaps->supports_layered_map && createinfo->type == SDL_GPU_TEXTURETYPE_2D_ARRAY && layerCount >= 1))) {
            SDL_free(texture);
            SDL_SetError("Invalid foveation map format, usage or layers");
            return NULL;
        }
        texture->foveationMap = true;
        SDL_zero(texture->swizzle); // Vulkan framebuffer views use identity swizzle.
        vkUsageFlags = VK_IMAGE_USAGE_TRANSFER_DST_BIT |
            (density ? VK_IMAGE_USAGE_FRAGMENT_DENSITY_MAP_BIT_EXT
                     : VK_IMAGE_USAGE_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR) |
            (computeWrite ? VK_IMAGE_USAGE_STORAGE_BIT : 0);
        if (density && fovCaps->supports_offset) {
            VkImageFormatProperties offsetProps;
            if (renderer->vkGetPhysicalDeviceImageFormatProperties(
                    renderer->physicalDevice,
                    SDLToVK_TextureFormat[createinfo->format],
                    VK_IMAGE_TYPE_2D,
                    VK_IMAGE_TILING_OPTIMAL,
                    vkUsageFlags,
                    imageCreateFlags | VK_IMAGE_CREATE_FRAGMENT_DENSITY_MAP_OFFSET_BIT_EXT,
                    &offsetProps) == VK_SUCCESS &&
                layerCount <= offsetProps.maxArrayLayers &&
                createinfo->width <= offsetProps.maxExtent.width &&
                createinfo->height <= offsetProps.maxExtent.height) {
                imageCreateFlags |= VK_IMAGE_CREATE_FRAGMENT_DENSITY_MAP_OFFSET_BIT_EXT;
                texture->supportsFoveationOffset = true;
            }
        }
    } else if (renderer->foveationState.caps.supports_offset &&
               createinfo->type != SDL_GPU_TEXTURETYPE_3D &&
               (createinfo->usage & (SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET))) {
        VkImageFormatProperties offsetProps;
        if (renderer->vkGetPhysicalDeviceImageFormatProperties(
                renderer->physicalDevice,
                SDLToVK_TextureFormat[createinfo->format],
                VK_IMAGE_TYPE_2D,
                VK_IMAGE_TILING_OPTIMAL,
                vkUsageFlags,
                imageCreateFlags | VK_IMAGE_CREATE_FRAGMENT_DENSITY_MAP_OFFSET_BIT_EXT,
                &offsetProps) == VK_SUCCESS &&
            layerCount <= offsetProps.maxArrayLayers &&
            createinfo->width <= offsetProps.maxExtent.width &&
            createinfo->height <= offsetProps.maxExtent.height &&
            (offsetProps.sampleCounts & SDLToVK_SampleCount[createinfo->sample_count])) {
            imageCreateFlags |= VK_IMAGE_CREATE_FRAGMENT_DENSITY_MAP_OFFSET_BIT_EXT;
            texture->supportsFoveationOffset = true;
        }
    }
    imageCreateInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imageCreateInfo.pNext = NULL;
    imageCreateInfo.flags = imageCreateFlags;
    imageCreateInfo.imageType = createinfo->type == SDL_GPU_TEXTURETYPE_3D ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    imageCreateInfo.format = SDLToVK_TextureFormat[createinfo->format];
    imageCreateInfo.extent.width = createinfo->width;
    imageCreateInfo.extent.height = createinfo->height;
    imageCreateInfo.extent.depth = depth;
    imageCreateInfo.mipLevels = createinfo->num_levels;
    imageCreateInfo.arrayLayers = layerCount;
    imageCreateInfo.samples = SDLToVK_SampleCount[createinfo->sample_count];
    imageCreateInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imageCreateInfo.usage = vkUsageFlags;
    imageCreateInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    imageCreateInfo.queueFamilyIndexCount = 0;
    imageCreateInfo.pQueueFamilyIndices = NULL;
    imageCreateInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    if (subsampled) {
        VkImageFormatProperties supported;
        const VkResult query = renderer->vkGetPhysicalDeviceImageFormatProperties(
            renderer->physicalDevice,
            imageCreateInfo.format,
            imageCreateInfo.imageType,
            imageCreateInfo.tiling,
            imageCreateInfo.usage,
            imageCreateInfo.flags,
            &supported);
        if (query != VK_SUCCESS || imageCreateInfo.arrayLayers > supported.maxArrayLayers ||
            !(supported.sampleCounts & imageCreateInfo.samples) ||
            imageCreateInfo.extent.width > supported.maxExtent.width ||
            imageCreateInfo.extent.height > supported.maxExtent.height) {
            SDL_free(texture);
            SDL_SetError("Vulkan does not support the requested subsampled texture format, size, layers, or sample count");
            return NULL;
        }
    }

    if (texture->foveationMap) {
        VkImageFormatProperties supported;
        const VkResult query = renderer->vkGetPhysicalDeviceImageFormatProperties(renderer->physicalDevice,
            imageCreateInfo.format, imageCreateInfo.imageType, imageCreateInfo.tiling, imageCreateInfo.usage,
            imageCreateInfo.flags, &supported);
        if (query != VK_SUCCESS || imageCreateInfo.arrayLayers > supported.maxArrayLayers ||
            imageCreateInfo.extent.width > supported.maxExtent.width || imageCreateInfo.extent.height > supported.maxExtent.height) {
            SDL_free(texture);
            SDL_SetError("Vulkan foveation map exceeds the supported format extent or layers");
            return NULL;
        }
    }

    if (createinfo->type == SDL_GPU_TEXTURETYPE_2D_ARRAY &&
        layerCount > 1 && (createinfo->usage & (SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET))) {
        VkImageFormatProperties supported;
        VkResult query = renderer->vkGetPhysicalDeviceImageFormatProperties(renderer->physicalDevice, imageCreateInfo.format,
            imageCreateInfo.imageType, imageCreateInfo.tiling, imageCreateInfo.usage, imageCreateInfo.flags, &supported);
        if (query != VK_SUCCESS || supported.maxArrayLayers < layerCount || !(supported.sampleCounts & imageCreateInfo.samples) ||
            imageCreateInfo.extent.width > supported.maxExtent.width || imageCreateInfo.extent.height > supported.maxExtent.height) {
            SDL_free(texture);
            SDL_SetError("Vulkan does not support the requested layered attachment format, size, layer count or sample count");
            return NULL;
        }
    }

    vulkanResult = renderer->vkCreateImage(
        renderer->logicalDevice,
        &imageCreateInfo,
        NULL,
        &texture->image);

    if (vulkanResult != VK_SUCCESS) {
        VULKAN_INTERNAL_DestroyTexture(renderer, texture);
        CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkCreateImage, NULL);
    }

    // Foveation maps, transient attachments, and subsampled attachments have no transfer-source usage and cannot be relocated by defrag.
    bindResult = VULKAN_INTERNAL_BindMemoryForImage(
        renderer,
        texture->image,
        texture->foveationMap || transient || subsampled,
        transient,
        &texture->usedRegion);

    if (bindResult != 1) {
        VULKAN_INTERNAL_DestroyTexture(renderer, texture);
        SET_STRING_ERROR_AND_RETURN("Unable to bind memory for texture!", NULL);
    }

    texture->usedRegion->vulkanTexture = texture; // lol

    if (texture->foveationMap ||
        (createinfo->usage & (SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_GRAPHICS_STORAGE_READ | SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_READ))) {

        imageViewCreateInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        imageViewCreateInfo.pNext = NULL;
        imageViewCreateInfo.flags = 0;
        if (texture->foveationMap &&
            renderer->foveationState.caps.method == SDL_GPU_FOVEATIONMETHOD_FRAGMENT_DENSITY_MAP) {
            if (renderer->foveationState.supportsDynamic) {
                imageViewCreateInfo.flags |= VK_IMAGE_VIEW_CREATE_FRAGMENT_DENSITY_MAP_DYNAMIC_BIT_EXT;
            } else if (renderer->foveationState.supportsDeferred) {
                imageViewCreateInfo.flags |= VK_IMAGE_VIEW_CREATE_FRAGMENT_DENSITY_MAP_DEFERRED_BIT_EXT;
            }
        }
        imageViewCreateInfo.image = texture->image;
        imageViewCreateInfo.format = SDLToVK_TextureFormat[createinfo->format];
        imageViewCreateInfo.components = texture->swizzle;
        imageViewCreateInfo.subresourceRange.aspectMask = texture->aspectFlags & ~VK_IMAGE_ASPECT_STENCIL_BIT; // Can't sample stencil values
        imageViewCreateInfo.subresourceRange.baseMipLevel = 0;
        imageViewCreateInfo.subresourceRange.levelCount = createinfo->num_levels;
        imageViewCreateInfo.subresourceRange.baseArrayLayer = 0;
        imageViewCreateInfo.subresourceRange.layerCount = layerCount;

        if (createinfo->type == SDL_GPU_TEXTURETYPE_CUBE) {
            imageViewCreateInfo.viewType = VK_IMAGE_VIEW_TYPE_CUBE;
        } else if (createinfo->type == SDL_GPU_TEXTURETYPE_CUBE_ARRAY) {
            imageViewCreateInfo.viewType = VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
        } else if (createinfo->type == SDL_GPU_TEXTURETYPE_3D) {
            imageViewCreateInfo.viewType = VK_IMAGE_VIEW_TYPE_3D;
        } else if (createinfo->type == SDL_GPU_TEXTURETYPE_2D_ARRAY) {
            imageViewCreateInfo.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        } else {
            imageViewCreateInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        }

        vulkanResult = renderer->vkCreateImageView(
            renderer->logicalDevice,
            &imageViewCreateInfo,
            NULL,
            &texture->fullView);

        if (vulkanResult != VK_SUCCESS) {
            VULKAN_INTERNAL_DestroyTexture(renderer, texture);
            CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, "vkCreateImageView", NULL);
        }
    }

    // Define slices
    texture->subresourceCount = layerCount * createinfo->num_levels;
    texture->subresources = SDL_calloc(
        texture->subresourceCount,
        sizeof(VulkanTextureSubresource));

    for (Uint32 i = 0; i < layerCount; i += 1) {
        for (Uint32 j = 0; j < createinfo->num_levels; j += 1) {
            Uint32 subresourceIndex = VULKAN_INTERNAL_GetTextureSubresourceIndex(
                j,
                i,
                createinfo->num_levels);

            if (createinfo->usage & SDL_GPU_TEXTUREUSAGE_COLOR_TARGET) {
                texture->subresources[subresourceIndex].renderTargetViews = SDL_malloc(
                    depth * sizeof(VkImageView));

                if (depth > 1) {
                    for (Uint32 k = 0; k < depth; k += 1) {
                        if (!VULKAN_INTERNAL_CreateRenderTargetView(
                            renderer,
                            texture,
                            k,
                            j,
                            SDLToVK_TextureFormat[createinfo->format],
                            texture->swizzle,
                            &texture->subresources[subresourceIndex].renderTargetViews[k])) {
                            VULKAN_INTERNAL_DestroyTexture(renderer, texture);
                            return NULL;
                        }
                    }
                } else {
                    if (!VULKAN_INTERNAL_CreateRenderTargetView(
                        renderer,
                        texture,
                        i,
                        j,
                        SDLToVK_TextureFormat[createinfo->format],
                        texture->swizzle,
                        &texture->subresources[subresourceIndex].renderTargetViews[0])) {
                        VULKAN_INTERNAL_DestroyTexture(renderer, texture);
                        return NULL;
                    }
                }
            }

            if (
                (createinfo->usage & SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE) ||
                (createinfo->usage & SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_SIMULTANEOUS_READ_WRITE) ||
                (createinfo->usage & SDL_GPU_TEXTUREUSAGE_GRAPHICS_STORAGE_WRITE) ||
                (createinfo->usage & SDL_GPU_TEXTUREUSAGE_GRAPHICS_STORAGE_SIMULTANEOUS_READ_WRITE)
            ) {
                if (!VULKAN_INTERNAL_CreateSubresourceView(
                    renderer,
                    createinfo,
                    texture,
                    i,
                    j,
                    texture->swizzle,
                    &texture->subresources[subresourceIndex].computeWriteView)) {
                    VULKAN_INTERNAL_DestroyTexture(renderer, texture);
                    return NULL;
                }
            }

            if (createinfo->usage & SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET) {
                if (!VULKAN_INTERNAL_CreateSubresourceView(
                    renderer,
                    createinfo,
                    texture,
                    i,
                    j,
                    texture->swizzle,
                    &texture->subresources[subresourceIndex].depthStencilView)) {
                    VULKAN_INTERNAL_DestroyTexture(renderer, texture);
                    return NULL;
                }
            }

            texture->subresources[subresourceIndex].parent = texture;
            texture->subresources[subresourceIndex].layer = i;
            texture->subresources[subresourceIndex].level = j;
        }
    }

    if ((createinfo->usage & (SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE | SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_SIMULTANEOUS_READ_WRITE)) &&
        (createinfo->type == SDL_GPU_TEXTURETYPE_2D_ARRAY ||
         createinfo->type == SDL_GPU_TEXTURETYPE_CUBE ||
         createinfo->type == SDL_GPU_TEXTURETYPE_CUBE_ARRAY)) {
        texture->computeWriteArrayViews = SDL_calloc(createinfo->num_levels, sizeof(VkImageView));
        if (texture->computeWriteArrayViews == NULL) {
            VULKAN_INTERNAL_DestroyTexture(renderer, texture);
            return NULL;
        }
        for (Uint32 mip = 0; mip < createinfo->num_levels; mip += 1) {
            VkImageViewCreateInfo arrayViewCreateInfo;
            arrayViewCreateInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            arrayViewCreateInfo.pNext = NULL;
            arrayViewCreateInfo.flags = 0;
            arrayViewCreateInfo.image = texture->image;
            arrayViewCreateInfo.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
            arrayViewCreateInfo.format = SDLToVK_TextureFormat[createinfo->format];
            arrayViewCreateInfo.components = texture->swizzle;
            arrayViewCreateInfo.subresourceRange.aspectMask = texture->aspectFlags & ~VK_IMAGE_ASPECT_STENCIL_BIT;
            arrayViewCreateInfo.subresourceRange.baseMipLevel = mip;
            arrayViewCreateInfo.subresourceRange.levelCount = 1;
            arrayViewCreateInfo.subresourceRange.baseArrayLayer = 0;
            arrayViewCreateInfo.subresourceRange.layerCount = layerCount;

            vulkanResult = renderer->vkCreateImageView(
                renderer->logicalDevice,
                &arrayViewCreateInfo,
                NULL,
                &texture->computeWriteArrayViews[mip]);
            if (vulkanResult != VK_SUCCESS) {
                VULKAN_INTERNAL_DestroyTexture(renderer, texture);
                CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, "vkCreateImageView", NULL);
            }
        }
    }

    // Set debug name if applicable
    if (debugName != NULL) {
        VULKAN_INTERNAL_SetTextureName(renderer, texture, debugName);
    }

    return texture;
}

static void VULKAN_INTERNAL_CycleActiveBuffer(
    VulkanRenderer *renderer,
    VulkanBufferContainer *container)
{
    VulkanBuffer *buffer;

    // If a previously-cycled buffer is available, we can use that.
    for (Uint32 i = 0; i < container->bufferCount; i += 1) {
        buffer = container->buffers[i];
        if (SDL_GetAtomicInt(&buffer->referenceCount) == 0) {
            container->activeBuffer = buffer;
            return;
        }
    }

    // No buffer handle is available, create a new one.
    buffer = VULKAN_INTERNAL_CreateBuffer(
        renderer,
        container->activeBuffer->size,
        container->activeBuffer->usage,
        container->activeBuffer->type,
        container->dedicated,
        container->debugName);

    if (!buffer) {
        return;
    }

    EXPAND_ARRAY_IF_NEEDED(
        container->buffers,
        VulkanBuffer *,
        container->bufferCount + 1,
        container->bufferCapacity,
        container->bufferCapacity * 2);

    container->buffers[container->bufferCount] = buffer;
    buffer->container = container;
    buffer->containerIndex = container->bufferCount;
    container->bufferCount += 1;

    container->activeBuffer = buffer;
}

static bool VULKAN_INTERNAL_UsesLazyMemory(
    const VulkanRenderer *renderer,
    const VulkanTexture *texture)
{
    if (!(texture->usage & SDL_GPU_TEXTUREUSAGE_TRANSIENT)) {
        return false;
    }
    // A cycled attachment can fall back to ordinary memory independently.
    const Uint32 index = texture->usedRegion->allocation->allocator->memoryTypeIndex;
    return (renderer->memoryProperties.memoryTypes[index].propertyFlags & VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT) != 0;
}

static void VULKAN_INTERNAL_CycleActiveTexture(
    VulkanRenderer *renderer,
    VulkanCommandBuffer *commandBuffer,
    VulkanTextureContainer *container)
{
    VulkanTexture *texture;

    // If a previously-cycled texture is available, we can use that.
    for (Uint32 i = 0; i < container->header.backing_count; i += 1) {
        texture = container->textures[i];

        if (SDL_GetAtomicInt(&texture->referenceCount) == 0) {
            container->activeTexture = texture;
            return;
        }
    }

    // No texture is available, generate a new one.
    texture = VULKAN_INTERNAL_CreateTexture(
        renderer,
        &container->header.info,
        container->debugName);

    if (!texture) {
        return;
    }

    EXPAND_ARRAY_IF_NEEDED(
        container->textures,
        VulkanTexture *,
        container->header.backing_count + 1,
        container->textureCapacity,
        container->textureCapacity * 2);

    container->textures[container->header.backing_count] = texture;
    texture->container = container;
    texture->containerIndex = container->header.backing_count;
    SDL_GPU_AddTextureBacking(&container->header, VULKAN_INTERNAL_UsesLazyMemory(renderer, texture));

    container->activeTexture = texture;

    // Transition texture after storing it as the memory barrier might need to read the texture's container info
    VULKAN_INTERNAL_TextureTransitionToDefaultUsage(
        renderer,
        commandBuffer,
        VULKAN_TEXTURE_USAGE_MODE_UNINITIALIZED,
        texture);
}

static VulkanBuffer *VULKAN_INTERNAL_PrepareBufferForWrite(
    VulkanRenderer *renderer,
    VulkanCommandBuffer *commandBuffer,
    VulkanBufferContainer *bufferContainer,
    bool cycle,
    VulkanBufferUsageModeFlags destinationUsageMode)
{
    if (
        cycle &&
        !bufferContainer->header.persistent_mapped &&
        SDL_GetAtomicInt(&bufferContainer->activeBuffer->referenceCount) > 0) {
        VULKAN_INTERNAL_CycleActiveBuffer(
            renderer,
            bufferContainer);
    }

    VULKAN_INTERNAL_BufferTransitionFromDefaultUsage(
        renderer,
        commandBuffer,
        destinationUsageMode,
        bufferContainer->activeBuffer);

    return bufferContainer->activeBuffer;
}

static VulkanTextureSubresource *VULKAN_INTERNAL_PrepareTextureSubresourceRangeForWriteBatched(
    VulkanRenderer *renderer,
    VulkanCommandBuffer *commandBuffer,
    VulkanImageBarrierBatch *barrierBatch,
    VulkanTextureContainer *textureContainer,
    Uint32 baseLayer,
    Uint32 layerCount,
    Uint32 level,
    bool cycle,
    VulkanTextureUsageMode destinationUsageMode)
{
    VulkanTextureSubresource *textureSubresource = VULKAN_INTERNAL_FetchTextureSubresource(
        textureContainer,
        baseLayer,
        level);

    if (
        cycle &&
        textureContainer->canBeCycled &&
        SDL_GetAtomicInt(&textureContainer->activeTexture->referenceCount) > 0) {
        VULKAN_INTERNAL_CycleActiveTexture(
            renderer,
            commandBuffer,
            textureContainer);

        textureSubresource = VULKAN_INTERNAL_FetchTextureSubresource(
            textureContainer,
            baseLayer,
            level);
    }

    const VulkanTextureUsageMode defaultUsageMode =
        VULKAN_INTERNAL_DefaultTextureUsageMode(textureSubresource->parent);

    // Transient attachments stay permanently in their attachment layout and never
    // use LOAD/STORE; skip no-op self-barriers whenever no in-flight pass is using
    // this backing. If the same backing is still referenced in-flight, emit the
    // single WAW barrier here.
    if ((textureSubresource->parent->usage & SDL_GPU_TEXTUREUSAGE_TRANSIENT) &&
        defaultUsageMode == destinationUsageMode &&
        SDL_GetAtomicInt(&textureSubresource->parent->referenceCount) == 0) {
        return textureSubresource;
    }

    if (barrierBatch != NULL) {
        VULKAN_INTERNAL_QueueTextureLayerRangeMemoryBarrier(
            renderer,
            commandBuffer,
            barrierBatch,
            defaultUsageMode,
            destinationUsageMode,
            textureSubresource->parent,
            level,
            baseLayer,
            layerCount);
    } else {
        VULKAN_INTERNAL_TextureLayerRangeMemoryBarrier(
            renderer,
            commandBuffer,
            defaultUsageMode,
            destinationUsageMode,
            textureSubresource->parent,
            level,
            baseLayer,
            layerCount);
    }

    return textureSubresource;
}

static VulkanTextureSubresource *VULKAN_INTERNAL_PrepareTextureSubresourceRangeForWrite(
    VulkanRenderer *renderer,
    VulkanCommandBuffer *commandBuffer,
    VulkanTextureContainer *textureContainer,
    Uint32 baseLayer,
    Uint32 layerCount,
    Uint32 level,
    bool cycle,
    VulkanTextureUsageMode destinationUsageMode)
{
    return VULKAN_INTERNAL_PrepareTextureSubresourceRangeForWriteBatched(
        renderer,
        commandBuffer,
        NULL,
        textureContainer,
        baseLayer,
        layerCount,
        level,
        cycle,
        destinationUsageMode);
}

static VulkanTextureSubresource *VULKAN_INTERNAL_PrepareTextureSubresourceForWrite(
    VulkanRenderer *renderer,
    VulkanCommandBuffer *commandBuffer,
    VulkanTextureContainer *textureContainer,
    Uint32 layer,
    Uint32 level,
    bool cycle,
    VulkanTextureUsageMode destinationUsageMode)
{
    return VULKAN_INTERNAL_PrepareTextureSubresourceRangeForWrite(
        renderer,
        commandBuffer,
        textureContainer,
        layer,
        1,
        level,
        cycle,
        destinationUsageMode);
}

#include "sdl_vulkan_foveation_pass.h"

static VkRenderPass VULKAN_INTERNAL_CreateRenderPass(
    VulkanRenderer *renderer,
    Uint32 viewMask,
    bool foveated,
    const SDL_GPUColorTargetInfo *colorTargetInfos,
    Uint32 numColorTargets,
    const SDL_GPUDepthStencilTargetInfo2 *depthStencilTargetInfo)
{
    VkResult vulkanResult;
    VkAttachmentDescription attachmentDescriptions[2 * MAX_COLOR_TARGET_BINDINGS + 1 /* depth */];
    VkAttachmentReference colorAttachmentReferences[MAX_COLOR_TARGET_BINDINGS];
    VkAttachmentReference resolveReferences[MAX_COLOR_TARGET_BINDINGS];
    VkAttachmentReference depthStencilAttachmentReference;
    VkRenderPassCreateInfo renderPassCreateInfo;
    VkSubpassDescription subpass;
    VkRenderPass renderPass;
    Uint32 i;

    Uint32 attachmentDescriptionCount = 0;
    Uint32 colorAttachmentReferenceCount = 0;
    Uint32 resolveReferenceCount = 0;

    for (i = 0; i < numColorTargets; i += 1) {
        VulkanTextureContainer *container = (VulkanTextureContainer *)colorTargetInfos[i].texture;
        attachmentDescriptions[attachmentDescriptionCount].flags = 0;
        attachmentDescriptions[attachmentDescriptionCount].format = SDLToVK_TextureFormat[container->header.info.format];
        attachmentDescriptions[attachmentDescriptionCount].samples = SDLToVK_SampleCount[container->header.info.sample_count];
        attachmentDescriptions[attachmentDescriptionCount].loadOp = SDLToVK_LoadOp[colorTargetInfos[i].load_op];
        attachmentDescriptions[attachmentDescriptionCount].storeOp = SDLToVK_StoreOp[colorTargetInfos[i].store_op];
        attachmentDescriptions[attachmentDescriptionCount].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachmentDescriptions[attachmentDescriptionCount].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachmentDescriptions[attachmentDescriptionCount].initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        attachmentDescriptions[attachmentDescriptionCount].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

        colorAttachmentReferences[colorAttachmentReferenceCount].attachment = attachmentDescriptionCount;
        colorAttachmentReferences[colorAttachmentReferenceCount].layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

        resolveReferences[colorAttachmentReferenceCount].layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

        attachmentDescriptionCount += 1;

        if (colorTargetInfos[i].store_op == SDL_GPU_STOREOP_RESOLVE || colorTargetInfos[i].store_op == SDL_GPU_STOREOP_RESOLVE_AND_STORE) {
            VulkanTextureContainer *resolveContainer = (VulkanTextureContainer *)colorTargetInfos[i].resolve_texture;

            attachmentDescriptions[attachmentDescriptionCount].flags = 0;
            attachmentDescriptions[attachmentDescriptionCount].format = SDLToVK_TextureFormat[resolveContainer->header.info.format];
            attachmentDescriptions[attachmentDescriptionCount].samples = SDLToVK_SampleCount[resolveContainer->header.info.sample_count];
            attachmentDescriptions[attachmentDescriptionCount].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; // The texture will be overwritten anyway
            attachmentDescriptions[attachmentDescriptionCount].storeOp = VK_ATTACHMENT_STORE_OP_STORE; // Always store the resolve texture
            attachmentDescriptions[attachmentDescriptionCount].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            attachmentDescriptions[attachmentDescriptionCount].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            attachmentDescriptions[attachmentDescriptionCount].initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            attachmentDescriptions[attachmentDescriptionCount].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

            resolveReferences[colorAttachmentReferenceCount].attachment = attachmentDescriptionCount;

            attachmentDescriptionCount += 1;
            resolveReferenceCount += 1;
        } else {
            resolveReferences[colorAttachmentReferenceCount].attachment = VK_ATTACHMENT_UNUSED;
        }

        colorAttachmentReferenceCount += 1;
    }

    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.flags = 0;
    subpass.inputAttachmentCount = 0;
    subpass.pInputAttachments = NULL;
    subpass.colorAttachmentCount = numColorTargets;
    subpass.pColorAttachments = colorAttachmentReferences;
    subpass.preserveAttachmentCount = 0;
    subpass.pPreserveAttachments = NULL;

    if (depthStencilTargetInfo == NULL) {
        subpass.pDepthStencilAttachment = NULL;
    } else {
        VulkanTextureContainer *container = (VulkanTextureContainer *)depthStencilTargetInfo->texture;

        attachmentDescriptions[attachmentDescriptionCount].flags = 0;
        attachmentDescriptions[attachmentDescriptionCount].format = SDLToVK_TextureFormat[container->header.info.format];
        attachmentDescriptions[attachmentDescriptionCount].samples = SDLToVK_SampleCount[container->header.info.sample_count];
        attachmentDescriptions[attachmentDescriptionCount].loadOp = SDLToVK_LoadOp[depthStencilTargetInfo->load_op];
        attachmentDescriptions[attachmentDescriptionCount].storeOp = SDLToVK_StoreOp[depthStencilTargetInfo->store_op];
        attachmentDescriptions[attachmentDescriptionCount].stencilLoadOp = SDLToVK_LoadOp[depthStencilTargetInfo->stencil_load_op];
        attachmentDescriptions[attachmentDescriptionCount].stencilStoreOp = SDLToVK_StoreOp[depthStencilTargetInfo->stencil_store_op];
        attachmentDescriptions[attachmentDescriptionCount].initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        attachmentDescriptions[attachmentDescriptionCount].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

        depthStencilAttachmentReference.attachment = attachmentDescriptionCount;
        depthStencilAttachmentReference.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

        subpass.pDepthStencilAttachment = &depthStencilAttachmentReference;

        attachmentDescriptionCount += 1;
    }

    if (resolveReferenceCount > 0) {
        subpass.pResolveAttachments = resolveReferences;
    } else {
        subpass.pResolveAttachments = NULL;
    }

    VkRenderPassMultiviewCreateInfo multiviewCreateInfo;
    SDL_zero(multiviewCreateInfo);
    if (viewMask != 0) {
        multiviewCreateInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_MULTIVIEW_CREATE_INFO;
        multiviewCreateInfo.subpassCount = 1;
        multiviewCreateInfo.pViewMasks = &viewMask;
        if (SDL_GPU_ViewMaskViewCount(viewMask) > 1) {
            multiviewCreateInfo.correlationMaskCount = 1;
            multiviewCreateInfo.pCorrelationMasks = &viewMask;
        }
    }

    renderPassCreateInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    renderPassCreateInfo.pNext = (viewMask != 0) ? &multiviewCreateInfo : NULL;
    renderPassCreateInfo.flags = 0;
    renderPassCreateInfo.pAttachments = attachmentDescriptions;
    renderPassCreateInfo.attachmentCount = attachmentDescriptionCount;
    renderPassCreateInfo.subpassCount = 1;
    renderPassCreateInfo.pSubpasses = &subpass;
    renderPassCreateInfo.dependencyCount = 0;
    renderPassCreateInfo.pDependencies = NULL;

    vulkanResult = VULKAN_INTERNAL_CreateFoveatedScenePass(renderer, &renderPassCreateInfo, foveated, viewMask, &renderPass);

    CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkCreateRenderPass, VK_NULL_HANDLE);

    return renderPass;
}

static VkRenderPass VULKAN_INTERNAL_CreateTransientRenderPass(
    VulkanRenderer *renderer,
    Uint32 viewMask,
    bool foveated,
    SDL_GPUGraphicsPipelineTargetInfo targetInfo,
    VkSampleCountFlagBits sampleCount)
{
    VkAttachmentDescription attachmentDescriptions[MAX_COLOR_TARGET_BINDINGS + 1 /* depth */];
    VkAttachmentReference colorAttachmentReferences[MAX_COLOR_TARGET_BINDINGS];
    VkAttachmentReference depthStencilAttachmentReference;
    SDL_GPUColorTargetDescription attachmentDescription;
    VkSubpassDescription subpass;
    VkRenderPassCreateInfo renderPassCreateInfo;
    VkRenderPass renderPass;
    VkResult result;

    Uint32 attachmentDescriptionCount = 0;
    Uint32 colorAttachmentReferenceCount = 0;
    Uint32 i;

    for (i = 0; i < targetInfo.num_color_targets; i += 1) {
        attachmentDescription = targetInfo.color_target_descriptions[i];

        attachmentDescriptions[attachmentDescriptionCount].flags = 0;
        attachmentDescriptions[attachmentDescriptionCount].format = SDLToVK_TextureFormat[attachmentDescription.format];
        attachmentDescriptions[attachmentDescriptionCount].samples = sampleCount;
        attachmentDescriptions[attachmentDescriptionCount].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachmentDescriptions[attachmentDescriptionCount].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachmentDescriptions[attachmentDescriptionCount].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachmentDescriptions[attachmentDescriptionCount].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachmentDescriptions[attachmentDescriptionCount].initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        attachmentDescriptions[attachmentDescriptionCount].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

        colorAttachmentReferences[colorAttachmentReferenceCount].attachment = attachmentDescriptionCount;
        colorAttachmentReferences[colorAttachmentReferenceCount].layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

        attachmentDescriptionCount += 1;
        colorAttachmentReferenceCount += 1;
    }

    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.flags = 0;
    subpass.inputAttachmentCount = 0;
    subpass.pInputAttachments = NULL;
    subpass.colorAttachmentCount = targetInfo.num_color_targets;
    subpass.pColorAttachments = colorAttachmentReferences;
    subpass.preserveAttachmentCount = 0;
    subpass.pPreserveAttachments = NULL;

    if (targetInfo.has_depth_stencil_target) {
        attachmentDescriptions[attachmentDescriptionCount].flags = 0;
        attachmentDescriptions[attachmentDescriptionCount].format = SDLToVK_TextureFormat[targetInfo.depth_stencil_format];
        attachmentDescriptions[attachmentDescriptionCount].samples = sampleCount;
        attachmentDescriptions[attachmentDescriptionCount].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachmentDescriptions[attachmentDescriptionCount].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachmentDescriptions[attachmentDescriptionCount].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachmentDescriptions[attachmentDescriptionCount].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachmentDescriptions[attachmentDescriptionCount].initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        attachmentDescriptions[attachmentDescriptionCount].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

        depthStencilAttachmentReference.attachment = attachmentDescriptionCount;
        depthStencilAttachmentReference.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

        subpass.pDepthStencilAttachment = &depthStencilAttachmentReference;

        attachmentDescriptionCount += 1;
    } else {
        subpass.pDepthStencilAttachment = NULL;
    }

    // Resolve attachments aren't needed for transient passes
    subpass.pResolveAttachments = NULL;

    VkRenderPassMultiviewCreateInfo multiviewCreateInfo;
    SDL_zero(multiviewCreateInfo);
    if (viewMask != 0) {
        multiviewCreateInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_MULTIVIEW_CREATE_INFO;
        multiviewCreateInfo.subpassCount = 1;
        multiviewCreateInfo.pViewMasks = &viewMask;
        if (SDL_GPU_ViewMaskViewCount(viewMask) > 1) {
            multiviewCreateInfo.correlationMaskCount = 1;
            multiviewCreateInfo.pCorrelationMasks = &viewMask;
        }
    }

    renderPassCreateInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    renderPassCreateInfo.pNext = (viewMask != 0) ? &multiviewCreateInfo : NULL;
    renderPassCreateInfo.flags = 0;
    renderPassCreateInfo.pAttachments = attachmentDescriptions;
    renderPassCreateInfo.attachmentCount = attachmentDescriptionCount;
    renderPassCreateInfo.subpassCount = 1;
    renderPassCreateInfo.pSubpasses = &subpass;
    renderPassCreateInfo.dependencyCount = 0;
    renderPassCreateInfo.pDependencies = NULL;

    result = VULKAN_INTERNAL_CreateFoveatedScenePass(renderer, &renderPassCreateInfo, foveated, viewMask, &renderPass);

    CHECK_VULKAN_ERROR_AND_RETURN(result, vkCreateRenderPass, VK_NULL_HANDLE);

    return renderPass;
}

static SDL_GPUGraphicsPipeline *VULKAN_CreateGraphicsPipeline(
    SDL_GPURenderer *driverData,
    const SDL_GPUGraphicsPipelineCreateInfo *createinfo)
{
    VkResult vulkanResult;
    Uint32 i;
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;

    const bool foveated =
        createinfo->target_info.enable_foveation ||
        SDL_GetBooleanProperty(createinfo->props, AF_GPU_FOVEATION_PIPELINE_PROPERTY, false);
    if (foveated && renderer->foveationState.caps.method == SDL_GPU_FOVEATIONMETHOD_NONE) {
        SDL_SetError("Foveation is not supported or not enabled on this Vulkan device");
        return NULL;
    }
    Uint32 viewMask = createinfo->target_info.view_mask;
    if (viewMask == 0 && SDL_GetBooleanProperty(createinfo->props, AF_GPU_MULTIVIEW_PIPELINE_PROPERTY, false)) {
        viewMask = 0x3u;
    }
    if (viewMask != 0) {
        const Uint32 requiredLayers = SDL_GPU_ViewMaskRequiredLayers(viewMask);
        if (!renderer->supportsMultiview || requiredLayers > renderer->maxMultiviewViews) {
            SDL_SetError("Multiview view_mask is not supported on this Vulkan device");
            return NULL;
        }
        if (createinfo->multisample_state.sample_count > SDL_GPU_SAMPLECOUNT_1 && !renderer->supportsMultiviewMSAA) {
            SDL_SetError("Multisampled multiview is not supported on this Vulkan device");
            return NULL;
        }
    }

    VulkanGraphicsPipeline *graphicsPipeline = (VulkanGraphicsPipeline *)SDL_malloc(sizeof(VulkanGraphicsPipeline));
    VkGraphicsPipelineCreateInfo vkPipelineCreateInfo;

    VkPipelineShaderStageCreateInfo shaderStageCreateInfos[2];

    VkPipelineVertexInputStateCreateInfo vertexInputStateCreateInfo;
    VkVertexInputBindingDescription *vertexInputBindingDescriptions = SDL_stack_alloc(VkVertexInputBindingDescription, createinfo->vertex_input_state.num_vertex_buffers);
    VkVertexInputAttributeDescription *vertexInputAttributeDescriptions = SDL_stack_alloc(VkVertexInputAttributeDescription, createinfo->vertex_input_state.num_vertex_attributes);

    VkPipelineInputAssemblyStateCreateInfo inputAssemblyStateCreateInfo;

    VkPipelineViewportStateCreateInfo viewportStateCreateInfo;

    VkPipelineRasterizationStateCreateInfo rasterizationStateCreateInfo;

    VkPipelineMultisampleStateCreateInfo multisampleStateCreateInfo;

    VkPipelineDepthStencilStateCreateInfo depthStencilStateCreateInfo;
    VkStencilOpState frontStencilState;
    VkStencilOpState backStencilState;

    VkPipelineColorBlendStateCreateInfo colorBlendStateCreateInfo;
    VkPipelineColorBlendAttachmentState *colorBlendAttachmentStates = SDL_stack_alloc(
        VkPipelineColorBlendAttachmentState,
        createinfo->target_info.num_color_targets);

    static const VkDynamicState dynamicStates[] = {
        VK_DYNAMIC_STATE_VIEWPORT,
        VK_DYNAMIC_STATE_SCISSOR,
        VK_DYNAMIC_STATE_BLEND_CONSTANTS,
        VK_DYNAMIC_STATE_STENCIL_REFERENCE
    };
    VkPipelineDynamicStateCreateInfo dynamicStateCreateInfo;

    // Create a "compatible" render pass

    VkRenderPass transientRenderPass = VULKAN_INTERNAL_CreateTransientRenderPass(
        renderer,
        viewMask, foveated,
        createinfo->target_info,
        SDLToVK_SampleCount[createinfo->multisample_state.sample_count]);

    if (!transientRenderPass) {
        SDL_stack_free(vertexInputBindingDescriptions);
        SDL_stack_free(vertexInputAttributeDescriptions);
        SDL_stack_free(colorBlendAttachmentStates);
        SDL_free(graphicsPipeline);
        return NULL;
    }

    // Dynamic state

    dynamicStateCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamicStateCreateInfo.pNext = NULL;
    dynamicStateCreateInfo.flags = 0;
    dynamicStateCreateInfo.dynamicStateCount = SDL_arraysize(dynamicStates);
    dynamicStateCreateInfo.pDynamicStates = dynamicStates;

    // Shader stages

    graphicsPipeline->vertexShader = (VulkanShader *)createinfo->vertex_shader;
    SDL_AtomicIncRef(&graphicsPipeline->vertexShader->referenceCount);

    shaderStageCreateInfos[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    shaderStageCreateInfos[0].pNext = NULL;
    shaderStageCreateInfos[0].flags = 0;
    shaderStageCreateInfos[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    shaderStageCreateInfos[0].module = graphicsPipeline->vertexShader->shaderModule;
    shaderStageCreateInfos[0].pName = graphicsPipeline->vertexShader->entrypointName;
    shaderStageCreateInfos[0].pSpecializationInfo = NULL;

    graphicsPipeline->fragmentShader = (VulkanShader *)createinfo->fragment_shader;
    SDL_AtomicIncRef(&graphicsPipeline->fragmentShader->referenceCount);

    shaderStageCreateInfos[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    shaderStageCreateInfos[1].pNext = NULL;
    shaderStageCreateInfos[1].flags = 0;
    shaderStageCreateInfos[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    shaderStageCreateInfos[1].module = graphicsPipeline->fragmentShader->shaderModule;
    shaderStageCreateInfos[1].pName = graphicsPipeline->fragmentShader->entrypointName;
    shaderStageCreateInfos[1].pSpecializationInfo = NULL;

    if (renderer->debugMode) {
        if (graphicsPipeline->vertexShader->stage != SDL_GPU_SHADERSTAGE_VERTEX) {
            SDL_assert_release(!"CreateGraphicsPipeline was passed a fragment shader for the vertex stage");
        }
        if (graphicsPipeline->fragmentShader->stage != SDL_GPU_SHADERSTAGE_FRAGMENT) {
            SDL_assert_release(!"CreateGraphicsPipeline was passed a vertex shader for the fragment stage");
        }
    }

    // Vertex input

    for (i = 0; i < createinfo->vertex_input_state.num_vertex_buffers; i += 1) {
        vertexInputBindingDescriptions[i].binding = createinfo->vertex_input_state.vertex_buffer_descriptions[i].slot;
        vertexInputBindingDescriptions[i].inputRate = SDLToVK_VertexInputRate[createinfo->vertex_input_state.vertex_buffer_descriptions[i].input_rate];
        vertexInputBindingDescriptions[i].stride = createinfo->vertex_input_state.vertex_buffer_descriptions[i].pitch;
    }

    for (i = 0; i < createinfo->vertex_input_state.num_vertex_attributes; i += 1) {
        vertexInputAttributeDescriptions[i].binding = createinfo->vertex_input_state.vertex_attributes[i].buffer_slot;
        vertexInputAttributeDescriptions[i].format = SDLToVK_VertexFormat[createinfo->vertex_input_state.vertex_attributes[i].format];
        vertexInputAttributeDescriptions[i].location = createinfo->vertex_input_state.vertex_attributes[i].location;
        vertexInputAttributeDescriptions[i].offset = createinfo->vertex_input_state.vertex_attributes[i].offset;
    }

    vertexInputStateCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vertexInputStateCreateInfo.pNext = NULL;
    vertexInputStateCreateInfo.flags = 0;
    vertexInputStateCreateInfo.vertexBindingDescriptionCount = createinfo->vertex_input_state.num_vertex_buffers;
    vertexInputStateCreateInfo.pVertexBindingDescriptions = vertexInputBindingDescriptions;
    vertexInputStateCreateInfo.vertexAttributeDescriptionCount = createinfo->vertex_input_state.num_vertex_attributes;
    vertexInputStateCreateInfo.pVertexAttributeDescriptions = vertexInputAttributeDescriptions;

    // Topology

    inputAssemblyStateCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    inputAssemblyStateCreateInfo.pNext = NULL;
    inputAssemblyStateCreateInfo.flags = 0;
    inputAssemblyStateCreateInfo.primitiveRestartEnable = VK_FALSE;
    inputAssemblyStateCreateInfo.topology = SDLToVK_PrimitiveType[createinfo->primitive_type];

    graphicsPipeline->primitiveType = createinfo->primitive_type;

    // Viewport

    // NOTE: viewport and scissor are dynamic, and must be set using the command buffer

    // VK_EXT_fragment_density_map tile scaling on mobile TBDR GPUs (e.g. Qualcomm Adreno)
    // falls back to 1x1 full-rate shading when graphics pipelines declare viewportCount > 1.
    // Multiview passes without per-view viewport indexing only require viewport 0.
    const bool densityMapFoveation =
        foveated && renderer->foveationState.caps.method == SDL_GPU_FOVEATIONMETHOD_FRAGMENT_DENSITY_MAP;
    const Uint32 viewportCount = (viewMask != 0 && !densityMapFoveation && renderer->supportsMultiViewport)
        ? SDL_min(SDL_GPU_ViewMaskRequiredLayers(viewMask), renderer->maxViewports)
        : 1;
    viewportStateCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewportStateCreateInfo.pNext = NULL;
    viewportStateCreateInfo.flags = 0;
    viewportStateCreateInfo.viewportCount = viewportCount;
    viewportStateCreateInfo.pViewports = NULL;
    viewportStateCreateInfo.scissorCount = viewportCount;
    viewportStateCreateInfo.pScissors = NULL;

    // Rasterization

    rasterizationStateCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rasterizationStateCreateInfo.pNext = NULL;
    rasterizationStateCreateInfo.flags = 0;
    rasterizationStateCreateInfo.depthClampEnable = !createinfo->rasterizer_state.enable_depth_clip;
    rasterizationStateCreateInfo.rasterizerDiscardEnable = VK_FALSE;
    rasterizationStateCreateInfo.polygonMode = SDLToVK_PolygonMode(
        renderer,
        createinfo->rasterizer_state.fill_mode);
    rasterizationStateCreateInfo.cullMode = SDLToVK_CullMode[createinfo->rasterizer_state.cull_mode];
    rasterizationStateCreateInfo.frontFace = SDLToVK_FrontFace[createinfo->rasterizer_state.front_face];
    rasterizationStateCreateInfo.depthBiasEnable =
        createinfo->rasterizer_state.enable_depth_bias;
    rasterizationStateCreateInfo.depthBiasConstantFactor =
        createinfo->rasterizer_state.depth_bias_constant_factor;
    rasterizationStateCreateInfo.depthBiasClamp =
        createinfo->rasterizer_state.depth_bias_clamp;
    rasterizationStateCreateInfo.depthBiasSlopeFactor =
        createinfo->rasterizer_state.depth_bias_slope_factor;
    rasterizationStateCreateInfo.lineWidth = 1.0f;

    // Multisample

    Uint32 sampleMask = 0xFFFFFFFF;

    multisampleStateCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisampleStateCreateInfo.pNext = NULL;
    multisampleStateCreateInfo.flags = 0;
    multisampleStateCreateInfo.rasterizationSamples = SDLToVK_SampleCount[createinfo->multisample_state.sample_count];
    multisampleStateCreateInfo.sampleShadingEnable = VK_FALSE;
    multisampleStateCreateInfo.minSampleShading = 1.0f;
    multisampleStateCreateInfo.pSampleMask = &sampleMask;
    multisampleStateCreateInfo.alphaToCoverageEnable = createinfo->multisample_state.enable_alpha_to_coverage;
    multisampleStateCreateInfo.alphaToOneEnable = VK_FALSE;

    // Depth Stencil State

    frontStencilState.failOp = SDLToVK_StencilOp[createinfo->depth_stencil_state.front_stencil_state.fail_op];
    frontStencilState.passOp = SDLToVK_StencilOp[createinfo->depth_stencil_state.front_stencil_state.pass_op];
    frontStencilState.depthFailOp = SDLToVK_StencilOp[createinfo->depth_stencil_state.front_stencil_state.depth_fail_op];
    frontStencilState.compareOp = SDLToVK_CompareOp[createinfo->depth_stencil_state.front_stencil_state.compare_op];
    frontStencilState.compareMask =
        createinfo->depth_stencil_state.compare_mask;
    frontStencilState.writeMask =
        createinfo->depth_stencil_state.write_mask;
    frontStencilState.reference = 0;

    backStencilState.failOp = SDLToVK_StencilOp[createinfo->depth_stencil_state.back_stencil_state.fail_op];
    backStencilState.passOp = SDLToVK_StencilOp[createinfo->depth_stencil_state.back_stencil_state.pass_op];
    backStencilState.depthFailOp = SDLToVK_StencilOp[createinfo->depth_stencil_state.back_stencil_state.depth_fail_op];
    backStencilState.compareOp = SDLToVK_CompareOp[createinfo->depth_stencil_state.back_stencil_state.compare_op];
    backStencilState.compareMask =
        createinfo->depth_stencil_state.compare_mask;
    backStencilState.writeMask =
        createinfo->depth_stencil_state.write_mask;
    backStencilState.reference = 0;

    depthStencilStateCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depthStencilStateCreateInfo.pNext = NULL;
    depthStencilStateCreateInfo.flags = 0;
    depthStencilStateCreateInfo.depthTestEnable =
        createinfo->depth_stencil_state.enable_depth_test;
    depthStencilStateCreateInfo.depthWriteEnable =
        createinfo->depth_stencil_state.enable_depth_write;
    depthStencilStateCreateInfo.depthCompareOp = SDLToVK_CompareOp[createinfo->depth_stencil_state.compare_op];
    depthStencilStateCreateInfo.depthBoundsTestEnable = VK_FALSE;
    depthStencilStateCreateInfo.stencilTestEnable =
        createinfo->depth_stencil_state.enable_stencil_test;
    depthStencilStateCreateInfo.front = frontStencilState;
    depthStencilStateCreateInfo.back = backStencilState;
    depthStencilStateCreateInfo.minDepthBounds = 0; // unused
    depthStencilStateCreateInfo.maxDepthBounds = 0; // unused

    // Color Blend

    for (i = 0; i < createinfo->target_info.num_color_targets; i += 1) {
        SDL_GPUColorTargetBlendState blendState = createinfo->target_info.color_target_descriptions[i].blend_state;
        SDL_GPUColorComponentFlags colorWriteMask = blendState.enable_color_write_mask ?
            blendState.color_write_mask :
            0xF;

        colorBlendAttachmentStates[i].blendEnable =
            blendState.enable_blend;
        colorBlendAttachmentStates[i].srcColorBlendFactor = SDLToVK_BlendFactor[blendState.src_color_blendfactor];
        colorBlendAttachmentStates[i].dstColorBlendFactor = SDLToVK_BlendFactor[blendState.dst_color_blendfactor];
        colorBlendAttachmentStates[i].colorBlendOp = SDLToVK_BlendOp[blendState.color_blend_op];
        colorBlendAttachmentStates[i].srcAlphaBlendFactor = SDLToVK_BlendFactor[blendState.src_alpha_blendfactor];
        colorBlendAttachmentStates[i].dstAlphaBlendFactor = SDLToVK_BlendFactor[blendState.dst_alpha_blendfactor];
        colorBlendAttachmentStates[i].alphaBlendOp = SDLToVK_BlendOp[blendState.alpha_blend_op];
        colorBlendAttachmentStates[i].colorWriteMask =
            colorWriteMask;
    }

    colorBlendStateCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    colorBlendStateCreateInfo.pNext = NULL;
    colorBlendStateCreateInfo.flags = 0;
    colorBlendStateCreateInfo.attachmentCount =
        createinfo->target_info.num_color_targets;
    colorBlendStateCreateInfo.pAttachments =
        colorBlendAttachmentStates;
    colorBlendStateCreateInfo.blendConstants[0] = 1.0f;
    colorBlendStateCreateInfo.blendConstants[1] = 1.0f;
    colorBlendStateCreateInfo.blendConstants[2] = 1.0f;
    colorBlendStateCreateInfo.blendConstants[3] = 1.0f;

    // We don't support LogicOp, so this is easy.
    colorBlendStateCreateInfo.logicOpEnable = VK_FALSE;
    colorBlendStateCreateInfo.logicOp = 0;

    // Pipeline Layout

    const Uint32 fragmentSubsampledSamplerMask = (Uint32)SDL_GetNumberProperty(
        createinfo->props,
        SDL_PROP_GPU_GRAPHICSPIPELINE_CREATE_FRAGMENT_SUBSAMPLED_SAMPLER_MASK_NUMBER,
        0);
    const Uint32 fragmentSubsampledNearestMask = (Uint32)SDL_GetNumberProperty(
        createinfo->props,
        SDL_PROP_GPU_GRAPHICSPIPELINE_CREATE_FRAGMENT_SUBSAMPLED_NEAREST_MASK_NUMBER,
        0);
    const Uint32 fragmentSubsampledCoarseMask = (Uint32)SDL_GetNumberProperty(
        createinfo->props,
        SDL_PROP_GPU_GRAPHICSPIPELINE_CREATE_FRAGMENT_SUBSAMPLED_COARSE_MASK_NUMBER,
        0);
    if (!VULKAN_INTERNAL_ValidateSubsampledSamplerMasks(
            renderer,
            graphicsPipeline->fragmentShader->numSamplers,
            fragmentSubsampledSamplerMask,
            fragmentSubsampledNearestMask,
            fragmentSubsampledCoarseMask)) {
        SDL_stack_free(vertexInputBindingDescriptions);
        SDL_stack_free(vertexInputAttributeDescriptions);
        SDL_stack_free(colorBlendAttachmentStates);
        renderer->vkDestroyRenderPass(renderer->logicalDevice, transientRenderPass, NULL);
        SDL_free(graphicsPipeline);
        return NULL;
    }

    graphicsPipeline->resourceLayout =
        VULKAN_INTERNAL_FetchGraphicsPipelineResourceLayout(
            renderer,
            graphicsPipeline->vertexShader,
            graphicsPipeline->fragmentShader,
            fragmentSubsampledSamplerMask,
            fragmentSubsampledNearestMask,
            fragmentSubsampledCoarseMask);

    if (graphicsPipeline->resourceLayout == NULL) {
        SDL_stack_free(vertexInputBindingDescriptions);
        SDL_stack_free(vertexInputAttributeDescriptions);
        SDL_stack_free(colorBlendAttachmentStates);
        renderer->vkDestroyRenderPass(renderer->logicalDevice, transientRenderPass, NULL);
        SDL_free(graphicsPipeline);
        SET_STRING_ERROR_AND_RETURN("Failed to initialize pipeline resource layout!", NULL);
    }

    // Pipeline

    vkPipelineCreateInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    VkPipelineFragmentShadingRateStateCreateInfoKHR rateState = { 0 };
    rateState.sType = VK_STRUCTURE_TYPE_PIPELINE_FRAGMENT_SHADING_RATE_STATE_CREATE_INFO_KHR;
    rateState.fragmentSize.width = rateState.fragmentSize.height = 1;
    rateState.combinerOps[0] = VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR;
    rateState.combinerOps[1] = VK_FRAGMENT_SHADING_RATE_COMBINER_OP_REPLACE_KHR;
    vkPipelineCreateInfo.pNext =
        (foveated && renderer->foveationState.caps.method == SDL_GPU_FOVEATIONMETHOD_SHADING_RATE_IMAGE)
            ? &rateState
            : NULL;
    vkPipelineCreateInfo.flags = 0;
    vkPipelineCreateInfo.stageCount = 2;
    vkPipelineCreateInfo.pStages = shaderStageCreateInfos;
    vkPipelineCreateInfo.pVertexInputState = &vertexInputStateCreateInfo;
    vkPipelineCreateInfo.pInputAssemblyState = &inputAssemblyStateCreateInfo;
    vkPipelineCreateInfo.pTessellationState = VK_NULL_HANDLE;
    vkPipelineCreateInfo.pViewportState = &viewportStateCreateInfo;
    vkPipelineCreateInfo.pRasterizationState = &rasterizationStateCreateInfo;
    vkPipelineCreateInfo.pMultisampleState = &multisampleStateCreateInfo;
    vkPipelineCreateInfo.pDepthStencilState = &depthStencilStateCreateInfo;
    vkPipelineCreateInfo.pColorBlendState = &colorBlendStateCreateInfo;
    vkPipelineCreateInfo.pDynamicState = &dynamicStateCreateInfo;
    vkPipelineCreateInfo.layout = graphicsPipeline->resourceLayout->pipelineLayout;
    vkPipelineCreateInfo.renderPass = transientRenderPass;
    vkPipelineCreateInfo.subpass = 0;
    vkPipelineCreateInfo.basePipelineHandle = VK_NULL_HANDLE;
    vkPipelineCreateInfo.basePipelineIndex = 0;

    vulkanResult = renderer->vkCreateGraphicsPipelines(
        renderer->logicalDevice,
        renderer->pipelineCache,
        1,
        &vkPipelineCreateInfo,
        NULL,
        &graphicsPipeline->pipeline);

    SDL_stack_free(vertexInputBindingDescriptions);
    SDL_stack_free(vertexInputAttributeDescriptions);
    SDL_stack_free(colorBlendAttachmentStates);

    renderer->vkDestroyRenderPass(
        renderer->logicalDevice,
        transientRenderPass,
        NULL);

    if (vulkanResult != VK_SUCCESS) {
        SDL_free(graphicsPipeline);
        CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkCreateGraphicsPipelines, NULL);
    }

    SDL_SetAtomicInt(&graphicsPipeline->referenceCount, 0);

    if (renderer->supportsDebugUtils && SDL_HasProperty(createinfo->props, SDL_PROP_GPU_GRAPHICSPIPELINE_CREATE_NAME_STRING)) {
        VkDebugUtilsObjectNameInfoEXT nameInfo;
        nameInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT;
        nameInfo.pNext = NULL;
        nameInfo.pObjectName = SDL_GetStringProperty(createinfo->props, SDL_PROP_GPU_GRAPHICSPIPELINE_CREATE_NAME_STRING, NULL);
        nameInfo.objectType = VK_OBJECT_TYPE_PIPELINE;
        nameInfo.objectHandle = (uint64_t)graphicsPipeline->pipeline;

        renderer->vkSetDebugUtilsObjectNameEXT(
            renderer->logicalDevice,
            &nameInfo);
    }

    // Put this data in the pipeline we can do validation in gpu.c
    graphicsPipeline->header.num_vertex_samplers = graphicsPipeline->resourceLayout->numVertexSamplers;
    graphicsPipeline->header.num_vertex_readonly_storage_buffers = graphicsPipeline->resourceLayout->numReadonlyVertexStorageBuffers;
    graphicsPipeline->header.num_vertex_readonly_storage_textures = graphicsPipeline->resourceLayout->numReadonlyVertexStorageTextures;
    graphicsPipeline->header.num_vertex_readwrite_storage_buffers = graphicsPipeline->resourceLayout->numReadWriteVertexStorageBuffers;
    graphicsPipeline->header.num_vertex_readwrite_storage_textures = graphicsPipeline->resourceLayout->numReadWriteVertexStorageTextures;
    graphicsPipeline->header.num_vertex_uniform_buffers = graphicsPipeline->resourceLayout->numVertexUniformBuffers;
    graphicsPipeline->header.num_fragment_samplers = graphicsPipeline->resourceLayout->numFragmentSamplers;
    graphicsPipeline->header.num_fragment_readonly_storage_buffers = graphicsPipeline->resourceLayout->numReadonlyFragmentStorageBuffers;
    graphicsPipeline->header.num_fragment_readonly_storage_textures = graphicsPipeline->resourceLayout->numReadonlyFragmentStorageTextures;
    graphicsPipeline->header.num_fragment_readwrite_storage_buffers = graphicsPipeline->resourceLayout->numReadWriteFragmentStorageBuffers;
    graphicsPipeline->header.num_fragment_readwrite_storage_textures = graphicsPipeline->resourceLayout->numReadWriteFragmentStorageTextures;
    graphicsPipeline->header.num_fragment_uniform_buffers = graphicsPipeline->resourceLayout->numFragmentUniformBuffers;
    graphicsPipeline->header.view_mask = viewMask;
    graphicsPipeline->header.enable_foveation = foveated;
    graphicsPipeline->header.fragment_subsampled_sampler_mask = fragmentSubsampledSamplerMask;

    return (SDL_GPUGraphicsPipeline *)graphicsPipeline;
}

static bool VULKAN_INTERNAL_IsValidShaderBytecode(
    const Uint8 *code,
    size_t codeSize)
{
    // SPIR-V bytecode has a 4 byte header containing 0x07230203. SPIR-V is
    // defined as a stream of words and not a stream of bytes so both byte
    // orders need to be considered.
    //
    // FIXME: It is uncertain if drivers are able to load both byte orders. If
    // needed we may need to do an optional swizzle internally so apps can
    // continue to treat shader code as an opaque blob.
    if (codeSize < 4 || code == NULL) {
        return false;
    }
    const Uint32 magic = 0x07230203;
    const Uint32 magicInv = 0x03022307;
    return SDL_memcmp(code, &magic, 4) == 0 || SDL_memcmp(code, &magicInv, 4) == 0;
}

static SDL_GPUComputePipeline *VULKAN_CreateComputePipeline(
    SDL_GPURenderer *driverData,
    const SDL_GPUComputePipelineCreateInfo *createinfo)
{
    VkShaderModuleCreateInfo shaderModuleCreateInfo;
    VkComputePipelineCreateInfo vkShaderCreateInfo;
    VkPipelineShaderStageCreateInfo pipelineShaderStageCreateInfo;
    VkResult vulkanResult;
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    VulkanComputePipeline *vulkanComputePipeline;

    if (createinfo->format != SDL_GPU_SHADERFORMAT_SPIRV) {
        SET_STRING_ERROR_AND_RETURN("Incompatible shader format for Vulkan!", NULL);
    }

    if (!VULKAN_INTERNAL_IsValidShaderBytecode(createinfo->code, createinfo->code_size)) {
        SET_STRING_ERROR_AND_RETURN("The provided shader code is not valid SPIR-V!", NULL);
    }

    vulkanComputePipeline = SDL_malloc(sizeof(VulkanComputePipeline));
    shaderModuleCreateInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    shaderModuleCreateInfo.pNext = NULL;
    shaderModuleCreateInfo.flags = 0;
    shaderModuleCreateInfo.codeSize = createinfo->code_size;
    shaderModuleCreateInfo.pCode = (Uint32 *)createinfo->code;

    vulkanResult = renderer->vkCreateShaderModule(
        renderer->logicalDevice,
        &shaderModuleCreateInfo,
        NULL,
        &vulkanComputePipeline->shaderModule);

    if (vulkanResult != VK_SUCCESS) {
        SDL_free(vulkanComputePipeline);
        CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkCreateShaderModule, NULL);
    }

    pipelineShaderStageCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    pipelineShaderStageCreateInfo.pNext = NULL;
    pipelineShaderStageCreateInfo.flags = 0;
    pipelineShaderStageCreateInfo.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pipelineShaderStageCreateInfo.module = vulkanComputePipeline->shaderModule;
    pipelineShaderStageCreateInfo.pName = createinfo->entrypoint;
    pipelineShaderStageCreateInfo.pSpecializationInfo = NULL;

    const Uint32 computeSubsampledSamplerMask = (Uint32)SDL_GetNumberProperty(
        createinfo->props,
        SDL_PROP_GPU_COMPUTEPIPELINE_CREATE_SUBSAMPLED_SAMPLER_MASK_NUMBER,
        0);
    const Uint32 computeSubsampledNearestMask = (Uint32)SDL_GetNumberProperty(
        createinfo->props,
        SDL_PROP_GPU_COMPUTEPIPELINE_CREATE_SUBSAMPLED_NEAREST_MASK_NUMBER,
        0);
    const Uint32 computeSubsampledCoarseMask = (Uint32)SDL_GetNumberProperty(
        createinfo->props,
        SDL_PROP_GPU_COMPUTEPIPELINE_CREATE_SUBSAMPLED_COARSE_MASK_NUMBER,
        0);
    if (!VULKAN_INTERNAL_ValidateSubsampledSamplerMasks(
            renderer,
            createinfo->num_samplers,
            computeSubsampledSamplerMask,
            computeSubsampledNearestMask,
            computeSubsampledCoarseMask)) {
        renderer->vkDestroyShaderModule(
            renderer->logicalDevice,
            vulkanComputePipeline->shaderModule,
            NULL);
        SDL_free(vulkanComputePipeline);
        return NULL;
    }

    vulkanComputePipeline->resourceLayout = VULKAN_INTERNAL_FetchComputePipelineResourceLayout(
        renderer,
        createinfo,
        computeSubsampledSamplerMask,
        computeSubsampledNearestMask,
        computeSubsampledCoarseMask);

    if (vulkanComputePipeline->resourceLayout == NULL) {
        renderer->vkDestroyShaderModule(
            renderer->logicalDevice,
            vulkanComputePipeline->shaderModule,
            NULL);
        SDL_free(vulkanComputePipeline);
        return NULL;
    }

    vkShaderCreateInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    vkShaderCreateInfo.pNext = NULL;
    vkShaderCreateInfo.flags = 0;
    vkShaderCreateInfo.stage = pipelineShaderStageCreateInfo;
    vkShaderCreateInfo.layout = vulkanComputePipeline->resourceLayout->pipelineLayout;
    vkShaderCreateInfo.basePipelineHandle = (VkPipeline)VK_NULL_HANDLE;
    vkShaderCreateInfo.basePipelineIndex = 0;

    vulkanResult = renderer->vkCreateComputePipelines(
        renderer->logicalDevice,
        renderer->pipelineCache,
        1,
        &vkShaderCreateInfo,
        NULL,
        &vulkanComputePipeline->pipeline);

    if (vulkanResult != VK_SUCCESS) {
        VULKAN_INTERNAL_DestroyComputePipeline(renderer, vulkanComputePipeline);
        CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkCreateComputePipeline, NULL);
        return NULL;
    }

    SDL_SetAtomicInt(&vulkanComputePipeline->referenceCount, 0);

    if (renderer->supportsDebugUtils && SDL_HasProperty(createinfo->props, SDL_PROP_GPU_COMPUTEPIPELINE_CREATE_NAME_STRING)) {
        VkDebugUtilsObjectNameInfoEXT nameInfo;
        nameInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT;
        nameInfo.pNext = NULL;
        nameInfo.pObjectName = SDL_GetStringProperty(createinfo->props, SDL_PROP_GPU_COMPUTEPIPELINE_CREATE_NAME_STRING, NULL);
        nameInfo.objectType = VK_OBJECT_TYPE_PIPELINE;
        nameInfo.objectHandle = (uint64_t)vulkanComputePipeline->pipeline;

        renderer->vkSetDebugUtilsObjectNameEXT(
            renderer->logicalDevice,
            &nameInfo);
    }

    // Track these here for debug layer
    vulkanComputePipeline->header.numSamplers = vulkanComputePipeline->resourceLayout->numSamplers;
    vulkanComputePipeline->header.numReadonlyStorageTextures = vulkanComputePipeline->resourceLayout->numReadonlyStorageTextures;
    vulkanComputePipeline->header.numReadonlyStorageBuffers = vulkanComputePipeline->resourceLayout->numReadonlyStorageBuffers;
    vulkanComputePipeline->header.numAccelerationStructures = vulkanComputePipeline->resourceLayout->numAccelerationStructures;
    vulkanComputePipeline->header.numReadWriteStorageTextures = vulkanComputePipeline->resourceLayout->numReadWriteStorageTextures;
    vulkanComputePipeline->header.numReadWriteStorageBuffers = vulkanComputePipeline->resourceLayout->numReadWriteStorageBuffers;
    vulkanComputePipeline->header.numUniformBuffers = vulkanComputePipeline->resourceLayout->numUniformBuffers;
    vulkanComputePipeline->header.subsampled_sampler_mask = computeSubsampledSamplerMask;

    return (SDL_GPUComputePipeline *)vulkanComputePipeline;
}

static SDL_GPUSampler *VULKAN_CreateSampler(
    SDL_GPURenderer *driverData,
    const SDL_GPUSamplerCreateInfo *createinfo)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    VulkanSampler *vulkanSampler = SDL_malloc(sizeof(VulkanSampler));
    VkResult vulkanResult;

    VkSamplerCreateInfo vkSamplerCreateInfo;
    vkSamplerCreateInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    vkSamplerCreateInfo.pNext = NULL;
    vkSamplerCreateInfo.flags = 0;
    if (SDL_GetBooleanProperty(createinfo->props, SDL_PROP_GPU_SAMPLER_CREATE_SUBSAMPLED_BOOLEAN, false)) {
        vkSamplerCreateInfo.flags |= VK_SAMPLER_CREATE_SUBSAMPLED_BIT_EXT;
        if (SDL_GetBooleanProperty(createinfo->props, SDL_PROP_GPU_SAMPLER_CREATE_SUBSAMPLED_COARSE_RECONSTRUCTION_BOOLEAN, false)) {
            vkSamplerCreateInfo.flags |= VK_SAMPLER_CREATE_SUBSAMPLED_COARSE_RECONSTRUCTION_BIT_EXT;
        }
    }
    vkSamplerCreateInfo.magFilter = SDLToVK_Filter[createinfo->mag_filter];
    vkSamplerCreateInfo.minFilter = SDLToVK_Filter[createinfo->min_filter];
    vkSamplerCreateInfo.mipmapMode = SDLToVK_SamplerMipmapMode[createinfo->mipmap_mode];
    vkSamplerCreateInfo.addressModeU = SDLToVK_SamplerAddressMode[createinfo->address_mode_u];
    vkSamplerCreateInfo.addressModeV = SDLToVK_SamplerAddressMode[createinfo->address_mode_v];
    vkSamplerCreateInfo.addressModeW = SDLToVK_SamplerAddressMode[createinfo->address_mode_w];
    vkSamplerCreateInfo.mipLodBias = createinfo->mip_lod_bias;
    vkSamplerCreateInfo.anisotropyEnable = createinfo->enable_anisotropy;
    vkSamplerCreateInfo.maxAnisotropy = createinfo->max_anisotropy;
    vkSamplerCreateInfo.compareEnable = createinfo->enable_compare;
    vkSamplerCreateInfo.compareOp = SDLToVK_CompareOp[createinfo->compare_op];
    vkSamplerCreateInfo.minLod = createinfo->min_lod;
    vkSamplerCreateInfo.maxLod = createinfo->max_lod;
    vkSamplerCreateInfo.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK; // arbitrary, unused
    vkSamplerCreateInfo.unnormalizedCoordinates = VK_FALSE;

    vulkanResult = renderer->vkCreateSampler(
        renderer->logicalDevice,
        &vkSamplerCreateInfo,
        NULL,
        &vulkanSampler->sampler);

    if (vulkanResult != VK_SUCCESS) {
        SDL_free(vulkanSampler);
        CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkCreateSampler, NULL);
    }

    SDL_SetAtomicInt(&vulkanSampler->referenceCount, 0);
    SDL_SetAtomicInt(&vulkanSampler->resourceTableRefCount, 0);

    if (renderer->supportsDebugUtils && SDL_HasProperty(createinfo->props, SDL_PROP_GPU_SAMPLER_CREATE_NAME_STRING)) {
        VkDebugUtilsObjectNameInfoEXT nameInfo;
        nameInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT;
        nameInfo.pNext = NULL;
        nameInfo.pObjectName = SDL_GetStringProperty(createinfo->props, SDL_PROP_GPU_SAMPLER_CREATE_NAME_STRING, NULL);
        nameInfo.objectType = VK_OBJECT_TYPE_SAMPLER;
        nameInfo.objectHandle = (uint64_t)vulkanSampler->sampler;

        renderer->vkSetDebugUtilsObjectNameEXT(
            renderer->logicalDevice,
            &nameInfo);
    }

    return (SDL_GPUSampler *)vulkanSampler;
}

static SDL_GPUShader *VULKAN_CreateShader(
    SDL_GPURenderer *driverData,
    const SDL_GPUShaderCreateInfo2 *createinfo)
{
    VulkanShader *vulkanShader;
    VkResult vulkanResult;
    VkShaderModuleCreateInfo vkShaderModuleCreateInfo;
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;

    if (!VULKAN_INTERNAL_IsValidShaderBytecode(createinfo->code, createinfo->code_size)) {
        SET_STRING_ERROR_AND_RETURN("The provided shader code is not valid SPIR-V!", NULL);
    }

    vulkanShader = SDL_malloc(sizeof(VulkanShader));
    vkShaderModuleCreateInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    vkShaderModuleCreateInfo.pNext = NULL;
    vkShaderModuleCreateInfo.flags = 0;
    vkShaderModuleCreateInfo.codeSize = createinfo->code_size;
    vkShaderModuleCreateInfo.pCode = (Uint32 *)createinfo->code;

    vulkanResult = renderer->vkCreateShaderModule(
        renderer->logicalDevice,
        &vkShaderModuleCreateInfo,
        NULL,
        &vulkanShader->shaderModule);

    if (vulkanResult != VK_SUCCESS) {
        SDL_free(vulkanShader);
        CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkCreateShaderModule, NULL);
    }

    const char *entrypoint = createinfo->entrypoint;
    if (!entrypoint) {
        entrypoint = "main";
    }
    vulkanShader->entrypointName = SDL_strdup(entrypoint);
    vulkanShader->stage = createinfo->stage;
    vulkanShader->numSamplers = createinfo->num_samplers;
    vulkanShader->numReadonlyStorageTextures = createinfo->num_readonly_storage_textures;
    vulkanShader->numReadonlyStorageBuffers = createinfo->num_readonly_storage_buffers;
    vulkanShader->numReadWriteStorageTextures = createinfo->num_readwrite_storage_textures;
    vulkanShader->numReadWriteStorageBuffers = createinfo->num_readwrite_storage_buffers;
    vulkanShader->numUniformBuffers = createinfo->num_uniform_buffers;
    vulkanShader->usesResourceTable = SDL_GetBooleanProperty(
        createinfo->props,
        SDL_PROP_GPU_SHADER_CREATE_USE_RESOURCE_TABLE_BOOLEAN,
        false);

    SDL_SetAtomicInt(&vulkanShader->referenceCount, 0);

    if (renderer->supportsDebugUtils && SDL_HasProperty(createinfo->props, SDL_PROP_GPU_SHADER_CREATE_NAME_STRING)) {
        VkDebugUtilsObjectNameInfoEXT nameInfo;
        nameInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT;
        nameInfo.pNext = NULL;
        nameInfo.pObjectName = createinfo->debug_name;
        nameInfo.objectType = VK_OBJECT_TYPE_SHADER_MODULE;
        nameInfo.objectHandle = (uint64_t)vulkanShader->shaderModule;

        renderer->vkSetDebugUtilsObjectNameEXT(
            renderer->logicalDevice,
            &nameInfo);
    }

    return (SDL_GPUShader *)vulkanShader;
}

static bool VULKAN_SupportsSampleCount(
    SDL_GPURenderer *driverData,
    SDL_GPUTextureFormat format,
    SDL_GPUSampleCount sampleCount)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    VkSampleCountFlags bits = IsDepthFormat(format) ? renderer->physicalDeviceProperties.properties.limits.framebufferDepthSampleCounts : renderer->physicalDeviceProperties.properties.limits.framebufferColorSampleCounts;
    VkSampleCountFlagBits vkSampleCount = SDLToVK_SampleCount[sampleCount];
    return !!(bits & vkSampleCount);
}

static bool VULKAN_GetFoveationCapabilities(
    SDL_GPURenderer *driverData,
    SDL_GPUFoveationCapabilities *capabilities)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    *capabilities = renderer->foveationState.caps;
    return true;
}

static SDL_GPURasterizationRateMap *VULKAN_CreateRasterizationRateMap(
    SDL_GPURenderer *driverData,
    const SDL_GPURasterizationRateMapCreateInfo *createinfo)
{
    (void)driverData;
    (void)createinfo;
    SDL_SetError("Parametric rasterization rate maps are not supported on Vulkan");
    return NULL;
}

static void VULKAN_ReleaseRasterizationRateMap(
    SDL_GPURenderer *driverData,
    SDL_GPURasterizationRateMap *map)
{
    (void)driverData;
    (void)map;
}

static bool VULKAN_GetRasterizationRateMapPhysicalSize(
    SDL_GPURenderer *driverData,
    SDL_GPURasterizationRateMap *map,
    Uint32 layer,
    Uint32 *width,
    Uint32 *height)
{
    (void)driverData;
    (void)map;
    (void)layer;
    (void)width;
    (void)height;
    SDL_SetError("Parametric rasterization rate maps are not supported on Vulkan");
    return false;
}

static bool VULKAN_GetRasterizationRateMapParameterData(
    SDL_GPURenderer *driverData,
    SDL_GPURasterizationRateMap *map,
    void *data,
    size_t *size,
    size_t *alignment)
{
    (void)driverData;
    (void)map;
    (void)data;
    (void)size;
    (void)alignment;
    SDL_SetError("Parametric rasterization rate maps are not supported on Vulkan");
    return false;
}

static bool VULKAN_MapRasterizationRateCoordinates(
    SDL_GPURenderer *driverData,
    SDL_GPURasterizationRateMap *map,
    Uint32 layer,
    bool screen_to_physical,
    float x,
    float y,
    float *out_x,
    float *out_y)
{
    (void)driverData;
    (void)map;
    (void)layer;
    (void)screen_to_physical;
    (void)x;
    (void)y;
    (void)out_x;
    (void)out_y;
    SDL_SetError("Parametric rasterization rate maps are not supported on Vulkan");
    return false;
}

static SDL_GPUTexture *VULKAN_CreateTexture(
    SDL_GPURenderer *driverData,
    const SDL_GPUTextureCreateInfo *createinfo)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    VulkanTexture *texture;
    VulkanTextureContainer *container;

    texture = VULKAN_INTERNAL_CreateTexture(
        renderer,
        createinfo,
        SDL_GetStringProperty(createinfo->props, SDL_PROP_GPU_TEXTURE_CREATE_NAME_STRING, NULL));

    if (texture == NULL) {
        return NULL;
    }

    container = SDL_calloc(1, sizeof(VulkanTextureContainer));

    // Copy properties so we don't lose information when the client destroys them
    container->header.info = *createinfo;
    if (texture->foveationMap) {
        // Normalize legacy SAMPLER-tagged foveation maps so cycling and pass validation match public usage.
        container->header.info.usage =
            (container->header.info.usage & ~SDL_GPU_TEXTUREUSAGE_SAMPLER) |
            SDL_GPU_TEXTUREUSAGE_FOVEATION_MAP;
    }
    container->header.info.props = SDL_CreateProperties();
    if (createinfo->props) {
        SDL_CopyProperties(createinfo->props, container->header.info.props);
    }

    container->canBeCycled = true;
    container->activeTexture = texture;
    container->textureCapacity = 1;
    SDL_GPU_InitTextureBacking(&container->header, VULKAN_INTERNAL_UsesLazyMemory(renderer, texture));
    container->textures = SDL_malloc(
        container->textureCapacity * sizeof(VulkanTexture *));
    container->textures[0] = container->activeTexture;
    container->debugName = NULL;

    if (SDL_HasProperty(createinfo->props, SDL_PROP_GPU_TEXTURE_CREATE_NAME_STRING)) {
        container->debugName = SDL_strdup(SDL_GetStringProperty(createinfo->props, SDL_PROP_GPU_TEXTURE_CREATE_NAME_STRING, NULL));
    }

    texture->container = container;
    texture->containerIndex = 0;

    // Let's transition to the default barrier state, because for some reason Vulkan doesn't let us do that with initialLayout.
    // Only do this after "container" is set, so the texture
    // is fully initialized before any Submit that could trigger defrag.
    {
        VulkanCommandBuffer *barrierCommandBuffer = (VulkanCommandBuffer *)VULKAN_AcquireCommandBuffer((SDL_GPURenderer *)renderer);
        VULKAN_INTERNAL_TextureTransitionToDefaultUsage(
            renderer,
            barrierCommandBuffer,
            VULKAN_TEXTURE_USAGE_MODE_UNINITIALIZED,
            texture);

        VULKAN_INTERNAL_TrackTexture(barrierCommandBuffer, texture);

        if (!VULKAN_Submit((SDL_GPUCommandBuffer *)barrierCommandBuffer)) {
            VULKAN_ReleaseTexture((SDL_GPURenderer *)renderer, (SDL_GPUTexture *)container);
            return NULL;
        }
    }

    return (SDL_GPUTexture *)container;
}

static SDL_GPUBuffer *VULKAN_CreateBuffer(
    SDL_GPURenderer *driverData,
    SDL_GPUBufferUsageFlags usageFlags,
    Uint32 size,
    bool persistentMap,
    const char *debugName)
{
    return (SDL_GPUBuffer *)VULKAN_INTERNAL_CreateBufferContainer(
        (VulkanRenderer *)driverData,
        (VkDeviceSize)size,
        usageFlags,
        persistentMap ? VULKAN_BUFFER_TYPE_PERSISTENT_MAP : VULKAN_BUFFER_TYPE_GPU,
        false,
        debugName);
}

#include "sdl_vulkan_mapped_memory.h"

static void *VULKAN_GetBufferMappedPointer(
    SDL_GPURenderer *driverData,
    SDL_GPUBuffer *buffer)
{
    VulkanBufferContainer *container = (VulkanBufferContainer *)buffer;
    (void)driverData;

    if (!container->header.persistent_mapped ||
        container->activeBuffer == NULL ||
        container->activeBuffer->usedRegion == NULL ||
        container->activeBuffer->usedRegion->allocation == NULL ||
        container->activeBuffer->usedRegion->allocation->mapPointer == NULL) {
        SDL_SetError("Buffer is not persistently mapped");
        return NULL;
    }

    return VULKAN_INTERNAL_GetMappedPointer(container->activeBuffer->usedRegion);
}

static bool VULKAN_INTERNAL_FlushBufferRange(
    VulkanRenderer *renderer,
    VulkanMemoryUsedRegion *usedRegion,
    VkDeviceSize offset,
    VkDeviceSize size)
{
    VulkanMemoryAllocation *allocation = usedRegion->allocation;

    if (allocation->isHostCoherent) {
        return true;
    }

    VkMappedMemoryRange range = VULKAN_INTERNAL_GetMappedRange(
        usedRegion, offset, size, renderer->physicalDeviceProperties.properties.limits.nonCoherentAtomSize);
    SDL_LockMutex(allocation->memoryLock);
    VkResult vulkanResult = renderer->vkFlushMappedMemoryRanges(
        renderer->logicalDevice,
        1,
        &range);
    SDL_UnlockMutex(allocation->memoryLock);

    CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkFlushMappedMemoryRanges, false);
    return true;
}

static bool VULKAN_FlushBufferRange(
    SDL_GPURenderer *driverData,
    SDL_GPUBuffer *buffer,
    Uint32 offset,
    Uint32 size)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    VulkanBufferContainer *container = (VulkanBufferContainer *)buffer;

    if (!container->header.persistent_mapped ||
        container->activeBuffer == NULL ||
        container->activeBuffer->usedRegion == NULL ||
        container->activeBuffer->usedRegion->allocation == NULL) {
        SDL_SetError("Buffer is not persistently mapped");
        return false;
    }

    return VULKAN_INTERNAL_FlushBufferRange(renderer, container->activeBuffer->usedRegion, offset, size);
}

static VulkanUniformBuffer *VULKAN_INTERNAL_CreateUniformBuffer(
    VulkanRenderer *renderer,
    Uint32 size)
{
    VulkanUniformBuffer *uniformBuffer = SDL_calloc(1, sizeof(VulkanUniformBuffer));

    uniformBuffer->buffer = VULKAN_INTERNAL_CreateBuffer(
        renderer,
        (VkDeviceSize)size,
        0,
        VULKAN_BUFFER_TYPE_UNIFORM,
        false,
        NULL);

    uniformBuffer->drawOffset = 0;
    uniformBuffer->writeOffset = 0;
    uniformBuffer->buffer->uniformBufferForDefrag = uniformBuffer;

    return uniformBuffer;
}

static SDL_GPUTransferBuffer *VULKAN_CreateTransferBuffer(
    SDL_GPURenderer *driverData,
    SDL_GPUTransferBufferUsage usage,
    Uint32 size,
    const char *debugName)
{
    return (SDL_GPUTransferBuffer *)VULKAN_INTERNAL_CreateBufferContainer(
        (VulkanRenderer *)driverData,
        (VkDeviceSize)size,
        0,
        VULKAN_BUFFER_TYPE_TRANSFER,
        true, // Dedicated allocations preserve the data even if a defrag is triggered.
        debugName);
}

static void VULKAN_INTERNAL_ReleaseTexture(
    VulkanRenderer *renderer,
    VulkanTexture *vulkanTexture)
{
    if (vulkanTexture->markedForDestroy) {
        return;
    }

    SDL_LockMutex(renderer->disposeLock);

    EXPAND_ARRAY_IF_NEEDED(
        renderer->texturesToDestroy,
        VulkanTexture *,
        renderer->texturesToDestroyCount + 1,
        renderer->texturesToDestroyCapacity,
        renderer->texturesToDestroyCapacity * 2);

    renderer->texturesToDestroy[renderer->texturesToDestroyCount] = vulkanTexture;
    renderer->texturesToDestroyCount += 1;

    vulkanTexture->markedForDestroy = true;

    SDL_UnlockMutex(renderer->disposeLock);
}

static void VULKAN_ReleaseTexture(
    SDL_GPURenderer *driverData,
    SDL_GPUTexture *texture)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    VulkanTextureContainer *vulkanTextureContainer = (VulkanTextureContainer *)texture;
    Uint32 i;

    SDL_LockMutex(renderer->disposeLock);

    for (i = 0; i < vulkanTextureContainer->header.backing_count; i += 1) {
        VULKAN_INTERNAL_ReleaseTexture(renderer, vulkanTextureContainer->textures[i]);
    }

    SDL_DestroyProperties(vulkanTextureContainer->header.info.props);

    // Containers are just client handles, so we can destroy immediately
    SDL_free(vulkanTextureContainer->debugName);
    SDL_free(vulkanTextureContainer->textures);
    SDL_free(vulkanTextureContainer);

    SDL_UnlockMutex(renderer->disposeLock);
}

static void VULKAN_ReleaseSampler(
    SDL_GPURenderer *driverData,
    SDL_GPUSampler *sampler)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    VulkanSampler *vulkanSampler = (VulkanSampler *)sampler;

    SDL_LockMutex(renderer->disposeLock);

    EXPAND_ARRAY_IF_NEEDED(
        renderer->samplersToDestroy,
        VulkanSampler *,
        renderer->samplersToDestroyCount + 1,
        renderer->samplersToDestroyCapacity,
        renderer->samplersToDestroyCapacity * 2);

    renderer->samplersToDestroy[renderer->samplersToDestroyCount] = vulkanSampler;
    renderer->samplersToDestroyCount += 1;

    SDL_UnlockMutex(renderer->disposeLock);
}

static void VULKAN_INTERNAL_ReleaseBuffer(
    VulkanRenderer *renderer,
    VulkanBuffer *vulkanBuffer)
{
    if (vulkanBuffer->markedForDestroy) {
        return;
    }

    SDL_LockMutex(renderer->disposeLock);

    EXPAND_ARRAY_IF_NEEDED(
        renderer->buffersToDestroy,
        VulkanBuffer *,
        renderer->buffersToDestroyCount + 1,
        renderer->buffersToDestroyCapacity,
        renderer->buffersToDestroyCapacity * 2);

    renderer->buffersToDestroy[renderer->buffersToDestroyCount] = vulkanBuffer;
    renderer->buffersToDestroyCount += 1;

    vulkanBuffer->markedForDestroy = true;
    vulkanBuffer->container = NULL;

    SDL_UnlockMutex(renderer->disposeLock);
}

static void VULKAN_INTERNAL_ReleaseBufferContainer(
    VulkanRenderer *renderer,
    VulkanBufferContainer *bufferContainer)
{
    Uint32 i;

    SDL_LockMutex(renderer->disposeLock);

    for (i = 0; i < bufferContainer->bufferCount; i += 1) {
        VULKAN_INTERNAL_ReleaseBuffer(renderer, bufferContainer->buffers[i]);
    }

    // Containers are just client handles, so we can free immediately
    if (bufferContainer->debugName != NULL) {
        SDL_free(bufferContainer->debugName);
        bufferContainer->debugName = NULL;
    }
    SDL_free(bufferContainer->buffers);
    SDL_free(bufferContainer);

    SDL_UnlockMutex(renderer->disposeLock);
}

static void VULKAN_ReleaseBuffer(
    SDL_GPURenderer *driverData,
    SDL_GPUBuffer *buffer)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    VulkanBufferContainer *vulkanBufferContainer = (VulkanBufferContainer *)buffer;

    VULKAN_INTERNAL_ReleaseBufferContainer(
        renderer,
        vulkanBufferContainer);
}

static void VULKAN_ReleaseTransferBuffer(
    SDL_GPURenderer *driverData,
    SDL_GPUTransferBuffer *transferBuffer)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    VulkanBufferContainer *transferBufferContainer = (VulkanBufferContainer *)transferBuffer;

    VULKAN_INTERNAL_ReleaseBufferContainer(
        renderer,
        transferBufferContainer);
}

static void VULKAN_ReleaseShader(
    SDL_GPURenderer *driverData,
    SDL_GPUShader *shader)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    VulkanShader *vulkanShader = (VulkanShader *)shader;

    SDL_LockMutex(renderer->disposeLock);

    EXPAND_ARRAY_IF_NEEDED(
        renderer->shadersToDestroy,
        VulkanShader *,
        renderer->shadersToDestroyCount + 1,
        renderer->shadersToDestroyCapacity,
        renderer->shadersToDestroyCapacity * 2);

    renderer->shadersToDestroy[renderer->shadersToDestroyCount] = vulkanShader;
    renderer->shadersToDestroyCount += 1;

    SDL_UnlockMutex(renderer->disposeLock);
}

static void VULKAN_ReleaseComputePipeline(
    SDL_GPURenderer *driverData,
    SDL_GPUComputePipeline *computePipeline)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    VulkanComputePipeline *vulkanComputePipeline = (VulkanComputePipeline *)computePipeline;

    SDL_LockMutex(renderer->disposeLock);

    EXPAND_ARRAY_IF_NEEDED(
        renderer->computePipelinesToDestroy,
        VulkanComputePipeline *,
        renderer->computePipelinesToDestroyCount + 1,
        renderer->computePipelinesToDestroyCapacity,
        renderer->computePipelinesToDestroyCapacity * 2);

    renderer->computePipelinesToDestroy[renderer->computePipelinesToDestroyCount] = vulkanComputePipeline;
    renderer->computePipelinesToDestroyCount += 1;

    SDL_UnlockMutex(renderer->disposeLock);
}

static void VULKAN_ReleaseGraphicsPipeline(
    SDL_GPURenderer *driverData,
    SDL_GPUGraphicsPipeline *graphicsPipeline)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    VulkanGraphicsPipeline *vulkanGraphicsPipeline = (VulkanGraphicsPipeline *)graphicsPipeline;

    SDL_LockMutex(renderer->disposeLock);

    EXPAND_ARRAY_IF_NEEDED(
        renderer->graphicsPipelinesToDestroy,
        VulkanGraphicsPipeline *,
        renderer->graphicsPipelinesToDestroyCount + 1,
        renderer->graphicsPipelinesToDestroyCapacity,
        renderer->graphicsPipelinesToDestroyCapacity * 2);

    renderer->graphicsPipelinesToDestroy[renderer->graphicsPipelinesToDestroyCount] = vulkanGraphicsPipeline;
    renderer->graphicsPipelinesToDestroyCount += 1;

    SDL_UnlockMutex(renderer->disposeLock);
}

// Command Buffer render state

static VkRenderPass VULKAN_INTERNAL_FetchRenderPass(
    VulkanRenderer *renderer,
    Uint32 viewMask,
    bool foveated,
    const SDL_GPUColorTargetInfo *colorTargetInfos,
    Uint32 numColorTargets,
    const SDL_GPUDepthStencilTargetInfo2 *depthStencilTargetInfo)
{
    VulkanRenderPassHashTableValue *renderPassWrapper = NULL;
    VkRenderPass renderPassHandle;
    RenderPassHashTableKey key;
    Uint32 i;

    SDL_zero(key);
    key.viewMask = viewMask;
    key.foveated = foveated;

    for (i = 0; i < numColorTargets; i += 1) {
        key.colorTargetDescriptions[i].format = SDLToVK_TextureFormat[((VulkanTextureContainer *)colorTargetInfos[i].texture)->header.info.format];
        key.colorTargetDescriptions[i].loadOp = colorTargetInfos[i].load_op;
        key.colorTargetDescriptions[i].storeOp = colorTargetInfos[i].store_op;

        if (colorTargetInfos[i].resolve_texture != NULL) {
            key.resolveTargetFormats[key.numResolveTargets] = SDLToVK_TextureFormat[((VulkanTextureContainer *)colorTargetInfos[i].resolve_texture)->header.info.format];
            key.numResolveTargets += 1;
        }
    }

    key.sampleCount = VK_SAMPLE_COUNT_1_BIT;
    if (numColorTargets > 0) {
        key.sampleCount = SDLToVK_SampleCount[((VulkanTextureContainer *)colorTargetInfos[0].texture)->header.info.sample_count];
    } else if (numColorTargets == 0 && depthStencilTargetInfo != NULL) {
        key.sampleCount = SDLToVK_SampleCount[((VulkanTextureContainer *)depthStencilTargetInfo->texture)->header.info.sample_count];
    }

    key.numColorTargets = numColorTargets;

    if (depthStencilTargetInfo == NULL) {
        key.depthStencilTargetDescription.format = 0;
        key.depthStencilTargetDescription.loadOp = SDL_GPU_LOADOP_DONT_CARE;
        key.depthStencilTargetDescription.storeOp = SDL_GPU_STOREOP_DONT_CARE;
        key.depthStencilTargetDescription.stencilLoadOp = SDL_GPU_LOADOP_DONT_CARE;
        key.depthStencilTargetDescription.stencilStoreOp = SDL_GPU_STOREOP_DONT_CARE;
    } else {
        key.depthStencilTargetDescription.format = SDLToVK_TextureFormat[((VulkanTextureContainer *)depthStencilTargetInfo->texture)->header.info.format];
        key.depthStencilTargetDescription.loadOp = depthStencilTargetInfo->load_op;
        key.depthStencilTargetDescription.storeOp = depthStencilTargetInfo->store_op;
        key.depthStencilTargetDescription.stencilLoadOp = depthStencilTargetInfo->stencil_load_op;
        key.depthStencilTargetDescription.stencilStoreOp = depthStencilTargetInfo->stencil_store_op;
    }

    SDL_LockMutex(renderer->renderPassFetchLock);

    bool result = SDL_FindInHashTable(
        renderer->renderPassHashTable,
        (const void *)&key,
        (const void **)&renderPassWrapper);

    if (result) {
        SDL_UnlockMutex(renderer->renderPassFetchLock);
        return renderPassWrapper->handle;
    }

    renderPassHandle = VULKAN_INTERNAL_CreateRenderPass(
        renderer,
        viewMask, foveated,
        colorTargetInfos,
        numColorTargets,
        depthStencilTargetInfo);

    if (renderPassHandle == VK_NULL_HANDLE) {
        SDL_UnlockMutex(renderer->renderPassFetchLock);
        return VK_NULL_HANDLE;
    }

    // Have to malloc the key to store it in the hashtable
    RenderPassHashTableKey *allocedKey = SDL_malloc(sizeof(RenderPassHashTableKey));
    SDL_memcpy(allocedKey, &key, sizeof(RenderPassHashTableKey));

    renderPassWrapper = SDL_malloc(sizeof(VulkanRenderPassHashTableValue));
    renderPassWrapper->handle = renderPassHandle;

    SDL_InsertIntoHashTable(
        renderer->renderPassHashTable,
        (const void *)allocedKey,
        (const void *)renderPassWrapper, true);

    SDL_UnlockMutex(renderer->renderPassFetchLock);

    return renderPassHandle;
}

static VulkanFramebuffer *VULKAN_INTERNAL_FetchFramebuffer(
    VulkanRenderer *renderer,
    Uint32 viewMask,
    VulkanTexture *map,
    VkRenderPass renderPass,
    const SDL_GPUColorTargetInfo *colorTargetInfos,
    Uint32 numColorTargets,
    const SDL_GPUDepthStencilTargetInfo2 *depthStencilTargetInfo,
    Uint32 width,
    Uint32 height)
{
    VulkanFramebuffer *vulkanFramebuffer = NULL;
    VkFramebufferCreateInfo framebufferInfo;
    VkResult result;
    VkImageView imageViewAttachments[2 * MAX_COLOR_TARGET_BINDINGS + 2 /* depth and foveation */];
    FramebufferHashTableKey key;
    Uint32 attachmentCount = 0;
    Uint32 i;
    const Uint32 requiredLayers = SDL_GPU_ViewMaskRequiredLayers(viewMask);

    SDL_zero(imageViewAttachments);
    SDL_zero(key);
    key.foveationView = map ? map->fullView : VK_NULL_HANDLE;

    key.numColorTargets = numColorTargets;

    for (i = 0; i < numColorTargets; i += 1) {
        VulkanTextureContainer *container = (VulkanTextureContainer *)colorTargetInfos[i].texture;
        if (viewMask != 0) {
            key.colorAttachmentViews[i] = VULKAN_INTERNAL_FetchLayeredAttachmentView(
                renderer,
                container->activeTexture,
                colorTargetInfos[i].mip_level,
                colorTargetInfos[i].layer_or_depth_plane,
                requiredLayers);
            if (key.colorAttachmentViews[i] == VK_NULL_HANDLE) {
                return NULL;
            }
        } else {
            VulkanTextureSubresource *subresource = VULKAN_INTERNAL_FetchTextureSubresource(
                container,
                container->header.info.type == SDL_GPU_TEXTURETYPE_3D ? 0 : colorTargetInfos[i].layer_or_depth_plane,
                colorTargetInfos[i].mip_level);

            Uint32 rtvIndex =
                container->header.info.type == SDL_GPU_TEXTURETYPE_3D ? colorTargetInfos[i].layer_or_depth_plane : 0;
            key.colorAttachmentViews[i] = subresource->renderTargetViews[rtvIndex];
        }

        if (colorTargetInfos[i].store_op == SDL_GPU_STOREOP_RESOLVE || colorTargetInfos[i].store_op == SDL_GPU_STOREOP_RESOLVE_AND_STORE) {
            VulkanTextureContainer *resolveTextureContainer = (VulkanTextureContainer *)colorTargetInfos[i].resolve_texture;
            if (viewMask != 0) {
                key.resolveAttachmentViews[key.numResolveAttachments] = VULKAN_INTERNAL_FetchLayeredAttachmentView(
                    renderer,
                    resolveTextureContainer->activeTexture,
                    colorTargetInfos[i].resolve_mip_level,
                    colorTargetInfos[i].resolve_layer,
                    requiredLayers);
                if (key.resolveAttachmentViews[key.numResolveAttachments] == VK_NULL_HANDLE) {
                    return NULL;
                }
            } else {
                VulkanTextureSubresource *resolveSubresource = VULKAN_INTERNAL_FetchTextureSubresource(
                    resolveTextureContainer,
                    colorTargetInfos[i].resolve_layer,
                    colorTargetInfos[i].resolve_mip_level);

                key.resolveAttachmentViews[key.numResolveAttachments] = resolveSubresource->renderTargetViews[0];
            }
            key.numResolveAttachments += 1;
        }
    }

    if (depthStencilTargetInfo == NULL) {
        key.depthStencilAttachmentView = VK_NULL_HANDLE;
    } else if (viewMask != 0) {
        VulkanTextureContainer *depthContainer = (VulkanTextureContainer *)depthStencilTargetInfo->texture;
        key.depthStencilAttachmentView = VULKAN_INTERNAL_FetchLayeredAttachmentView(
            renderer,
            depthContainer->activeTexture,
            depthStencilTargetInfo->mip_level,
            depthStencilTargetInfo->layer,
            requiredLayers);
        if (key.depthStencilAttachmentView == VK_NULL_HANDLE) {
            return NULL;
        }
    } else {
        VulkanTextureSubresource *subresource = VULKAN_INTERNAL_FetchTextureSubresource(
            (VulkanTextureContainer *)depthStencilTargetInfo->texture,
            depthStencilTargetInfo->layer,
            depthStencilTargetInfo->mip_level);
        key.depthStencilAttachmentView = subresource->depthStencilView;
    }

    key.width = width;
    key.height = height;

    SDL_LockMutex(renderer->framebufferFetchLock);

    bool findResult = SDL_FindInHashTable(
        renderer->framebufferHashTable,
        (const void *)&key,
        (const void **)&vulkanFramebuffer);

    if (findResult) {
        SDL_UnlockMutex(renderer->framebufferFetchLock);
        return vulkanFramebuffer;
    }

    vulkanFramebuffer = SDL_malloc(sizeof(VulkanFramebuffer));

    SDL_SetAtomicInt(&vulkanFramebuffer->referenceCount, 0);

    // Create a new framebuffer

    Uint32 resolveIndex = 0;
    for (i = 0; i < numColorTargets; i += 1) {
        imageViewAttachments[attachmentCount++] = key.colorAttachmentViews[i];
        if (colorTargetInfos[i].store_op == SDL_GPU_STOREOP_RESOLVE || colorTargetInfos[i].store_op == SDL_GPU_STOREOP_RESOLVE_AND_STORE) {
            imageViewAttachments[attachmentCount++] = key.resolveAttachmentViews[resolveIndex++];
        }
    }
    if (depthStencilTargetInfo) {
        imageViewAttachments[attachmentCount++] = key.depthStencilAttachmentView;
    }

    if (key.foveationView) {
        imageViewAttachments[attachmentCount++] = key.foveationView;
    }
    framebufferInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    framebufferInfo.pNext = NULL;
    framebufferInfo.flags = 0;
    framebufferInfo.renderPass = renderPass;
    framebufferInfo.attachmentCount = attachmentCount;
    framebufferInfo.pAttachments = imageViewAttachments;
    framebufferInfo.width = key.width;
    framebufferInfo.height = key.height;
    framebufferInfo.layers = 1;

    result = renderer->vkCreateFramebuffer(
        renderer->logicalDevice,
        &framebufferInfo,
        NULL,
        &vulkanFramebuffer->framebuffer);

    if (result == VK_SUCCESS) {
        // Have to malloc the key to store it in the hashtable
        FramebufferHashTableKey *allocedKey = SDL_malloc(sizeof(FramebufferHashTableKey));
        SDL_memcpy(allocedKey, &key, sizeof(FramebufferHashTableKey));

        SDL_InsertIntoHashTable(
            renderer->framebufferHashTable,
            (const void *)allocedKey,
            (const void *)vulkanFramebuffer, true);

    } else {
        SDL_free(vulkanFramebuffer);
        SDL_UnlockMutex(renderer->framebufferFetchLock);
        CHECK_VULKAN_ERROR_AND_RETURN(result, vkCreateFramebuffer, NULL);
    }

    SDL_UnlockMutex(renderer->framebufferFetchLock);
    return vulkanFramebuffer;
}

static void VULKAN_INTERNAL_SetCurrentViewports(
    VulkanCommandBuffer *commandBuffer,
    const SDL_GPUViewport *viewports,
    Uint32 numViewports)
{
    VulkanCommandBuffer *vulkanCommandBuffer = commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;
    const bool densityMapFoveation =
        vulkanCommandBuffer->foveationMap != NULL &&
        renderer->foveationState.caps.method == SDL_GPU_FOVEATIONMETHOD_FRAGMENT_DENSITY_MAP;
    const Uint32 minCount = vulkanCommandBuffer->activeViewportCount > 0 ? vulkanCommandBuffer->activeViewportCount : 1;
    const Uint32 emitCount = densityMapFoveation
        ? 1
        : SDL_min(SDL_max(numViewports, minCount), renderer->maxViewports);

    for (Uint32 i = 0; i < emitCount; i += 1) {
        const SDL_GPUViewport *src = &viewports[i < numViewports ? i : (numViewports - 1)];
        vulkanCommandBuffer->currentViewports[i].x = src->x;
        vulkanCommandBuffer->currentViewports[i].width = src->w;
        vulkanCommandBuffer->currentViewports[i].minDepth = src->min_depth;
        vulkanCommandBuffer->currentViewports[i].maxDepth = src->max_depth;

        // Viewport flip for consistency with other backends
        vulkanCommandBuffer->currentViewports[i].y = src->y + src->h;
        vulkanCommandBuffer->currentViewports[i].height = -src->h;
    }

    renderer->vkCmdSetViewport(
        vulkanCommandBuffer->commandBuffer,
        0,
        emitCount,
        vulkanCommandBuffer->currentViewports);
}

static void VULKAN_SetViewport(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_GPUViewport *viewport)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;

    VULKAN_INTERNAL_SetCurrentViewports(
        vulkanCommandBuffer,
        viewport,
        1);
}

static void VULKAN_SetViewports(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_GPUViewport *viewports,
    Uint32 numViewports)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;

    VULKAN_INTERNAL_SetCurrentViewports(
        vulkanCommandBuffer,
        viewports,
        numViewports);
}

static void VULKAN_INTERNAL_SetCurrentScissors(
    VulkanCommandBuffer *vulkanCommandBuffer,
    const SDL_Rect *scissors,
    Uint32 numScissors)
{
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;
    const bool densityMapFoveation =
        vulkanCommandBuffer->foveationMap != NULL &&
        renderer->foveationState.caps.method == SDL_GPU_FOVEATIONMETHOD_FRAGMENT_DENSITY_MAP;
    const Uint32 minCount = vulkanCommandBuffer->activeViewportCount > 0 ? vulkanCommandBuffer->activeViewportCount : 1;
    const Uint32 emitCount = densityMapFoveation
        ? 1
        : SDL_min(SDL_max(numScissors, minCount), renderer->maxViewports);

    for (Uint32 i = 0; i < emitCount; i += 1) {
        const SDL_Rect *src = &scissors[i < numScissors ? i : (numScissors - 1)];
        vulkanCommandBuffer->currentScissors[i].offset.x = src->x;
        vulkanCommandBuffer->currentScissors[i].offset.y = src->y;
        vulkanCommandBuffer->currentScissors[i].extent.width = src->w;
        vulkanCommandBuffer->currentScissors[i].extent.height = src->h;
    }

    renderer->vkCmdSetScissor(
        vulkanCommandBuffer->commandBuffer,
        0,
        emitCount,
        vulkanCommandBuffer->currentScissors);
}

static void VULKAN_SetScissor(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_Rect *scissor)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;

    VULKAN_INTERNAL_SetCurrentScissors(
        vulkanCommandBuffer,
        scissor,
        1);
}

static void VULKAN_SetScissors(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_Rect *scissors,
    Uint32 numScissors)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;

    VULKAN_INTERNAL_SetCurrentScissors(
        vulkanCommandBuffer,
        scissors,
        numScissors);
}

static void VULKAN_INTERNAL_SetCurrentBlendConstants(
    VulkanCommandBuffer *vulkanCommandBuffer,
    SDL_FColor blendConstants)
{
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;

    vulkanCommandBuffer->blendConstants[0] = blendConstants.r;
    vulkanCommandBuffer->blendConstants[1] = blendConstants.g;
    vulkanCommandBuffer->blendConstants[2] = blendConstants.b;
    vulkanCommandBuffer->blendConstants[3] = blendConstants.a;

    renderer->vkCmdSetBlendConstants(
        vulkanCommandBuffer->commandBuffer,
        vulkanCommandBuffer->blendConstants);
}

static void VULKAN_SetBlendConstants(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_FColor blendConstants)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;

    VULKAN_INTERNAL_SetCurrentBlendConstants(
        vulkanCommandBuffer,
        blendConstants);
}

static void VULKAN_INTERNAL_SetCurrentStencilReference(
    VulkanCommandBuffer *vulkanCommandBuffer,
    Uint8 reference)
{
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;

    vulkanCommandBuffer->stencilRef = reference;

    renderer->vkCmdSetStencilReference(
        vulkanCommandBuffer->commandBuffer,
        VK_STENCIL_FACE_FRONT_AND_BACK,
        vulkanCommandBuffer->stencilRef);
}

static void VULKAN_SetStencilReference(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint8 reference)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;

    VULKAN_INTERNAL_SetCurrentStencilReference(
        vulkanCommandBuffer,
        reference);
}

static void VULKAN_BindVertexSamplers(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 firstSlot,
    const SDL_GPUTextureSamplerBinding *textureSamplerBindings,
    Uint32 numBindings)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;

    for (Uint32 i = 0; i < numBindings; i += 1) {
        VulkanTextureContainer *textureContainer = (VulkanTextureContainer *)textureSamplerBindings[i].texture;
        VulkanSampler *sampler = (VulkanSampler *)textureSamplerBindings[i].sampler;

        textureContainer->usedAsVertexSampler = true;

        if (vulkanCommandBuffer->vertexSamplerBindings[firstSlot + i] != sampler->sampler) {
            VULKAN_INTERNAL_TrackSampler(
                vulkanCommandBuffer,
                (VulkanSampler *)textureSamplerBindings[i].sampler);

            vulkanCommandBuffer->vertexSamplerBindings[firstSlot + i] = sampler->sampler;
            vulkanCommandBuffer->needNewVertexResourceDescriptorSet = true;
        }

        if (vulkanCommandBuffer->vertexSamplerTextureViewBindings[firstSlot + i] != textureContainer->activeTexture->fullView) {
            VULKAN_INTERNAL_TrackTexture(
                vulkanCommandBuffer,
                textureContainer->activeTexture);

            vulkanCommandBuffer->vertexSamplerTextureViewBindings[firstSlot + i] = textureContainer->activeTexture->fullView;
            vulkanCommandBuffer->needNewVertexResourceDescriptorSet = true;
        }
    }
}

static void VULKAN_BindVertexStorageTextures(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 firstSlot,
    SDL_GPUTexture *const *storageTextures,
    Uint32 numBindings)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;

    for (Uint32 i = 0; i < numBindings; i += 1) {
        VulkanTextureContainer *textureContainer = (VulkanTextureContainer *)storageTextures[i];

        if (vulkanCommandBuffer->readOnlyVertexStorageTextureViewBindings[firstSlot + i] != textureContainer->activeTexture->fullView) {
            VULKAN_INTERNAL_TrackTexture(
                vulkanCommandBuffer,
                textureContainer->activeTexture);

            vulkanCommandBuffer->readOnlyVertexStorageTextureViewBindings[firstSlot + i] = textureContainer->activeTexture->fullView;
            vulkanCommandBuffer->needNewVertexResourceDescriptorSet = true;
        }
    }
}

static void VULKAN_BindVertexStorageBuffers(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 firstSlot,
    SDL_GPUBuffer *const *storageBuffers,
    Uint32 numBindings)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;

    for (Uint32 i = 0; i < numBindings; i += 1) {
        VulkanBufferContainer *bufferContainer = (VulkanBufferContainer *)storageBuffers[i];

        if (vulkanCommandBuffer->readOnlyVertexStorageBufferBindings[firstSlot + i] != bufferContainer->activeBuffer->buffer) {
            VULKAN_INTERNAL_TrackBuffer(
                vulkanCommandBuffer,
                bufferContainer->activeBuffer);

            vulkanCommandBuffer->readOnlyVertexStorageBufferBindings[firstSlot + i] = bufferContainer->activeBuffer->buffer;
            vulkanCommandBuffer->needNewVertexResourceDescriptorSet = true;
        }
    }
}

static void VULKAN_BindFragmentSamplers(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 firstSlot,
    const SDL_GPUTextureSamplerBinding *textureSamplerBindings,
    Uint32 numBindings)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;

    for (Uint32 i = 0; i < numBindings; i += 1) {
        VulkanTextureContainer *textureContainer = (VulkanTextureContainer *)textureSamplerBindings[i].texture;
        VulkanSampler *sampler = (VulkanSampler *)textureSamplerBindings[i].sampler;

        if (vulkanCommandBuffer->fragmentSamplerBindings[firstSlot + i] != sampler->sampler) {
            VULKAN_INTERNAL_TrackSampler(
                vulkanCommandBuffer,
                (VulkanSampler *)textureSamplerBindings[i].sampler);

            vulkanCommandBuffer->fragmentSamplerBindings[firstSlot + i] = sampler->sampler;
            vulkanCommandBuffer->needNewFragmentResourceDescriptorSet = true;
        }

        if (vulkanCommandBuffer->fragmentSamplerTextureViewBindings[firstSlot + i] != textureContainer->activeTexture->fullView) {
            VULKAN_INTERNAL_TrackTexture(
                vulkanCommandBuffer,
                textureContainer->activeTexture);

            vulkanCommandBuffer->fragmentSamplerTextureViewBindings[firstSlot + i] = textureContainer->activeTexture->fullView;
            vulkanCommandBuffer->needNewFragmentResourceDescriptorSet = true;
        }
    }
}

static void VULKAN_BindFragmentStorageTextures(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 firstSlot,
    SDL_GPUTexture *const *storageTextures,
    Uint32 numBindings)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;

    for (Uint32 i = 0; i < numBindings; i += 1) {
        VulkanTextureContainer *textureContainer = (VulkanTextureContainer *)storageTextures[i];

        if (vulkanCommandBuffer->readOnlyFragmentStorageTextureViewBindings[firstSlot + i] != textureContainer->activeTexture->fullView) {
            VULKAN_INTERNAL_TrackTexture(
                vulkanCommandBuffer,
                textureContainer->activeTexture);

            vulkanCommandBuffer->readOnlyFragmentStorageTextureViewBindings[firstSlot + i] = textureContainer->activeTexture->fullView;
            vulkanCommandBuffer->needNewFragmentResourceDescriptorSet = true;
        }
    }
}

static void VULKAN_BindFragmentStorageBuffers(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 firstSlot,
    SDL_GPUBuffer *const *storageBuffers,
    Uint32 numBindings)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanBufferContainer *bufferContainer;
    Uint32 i;

    for (i = 0; i < numBindings; i += 1) {
        bufferContainer = (VulkanBufferContainer *)storageBuffers[i];

        if (vulkanCommandBuffer->readOnlyFragmentStorageBufferBindings[firstSlot + i] != bufferContainer->activeBuffer->buffer) {
            VULKAN_INTERNAL_TrackBuffer(
                vulkanCommandBuffer,
                bufferContainer->activeBuffer);

            vulkanCommandBuffer->readOnlyFragmentStorageBufferBindings[firstSlot + i] = bufferContainer->activeBuffer->buffer;
            vulkanCommandBuffer->needNewFragmentResourceDescriptorSet = true;
        }
    }
}

static VulkanUniformBuffer *VULKAN_INTERNAL_AcquireUniformBufferFromPool(
    VulkanCommandBuffer *commandBuffer)
{
    VulkanRenderer *renderer = commandBuffer->renderer;
    VulkanUniformBuffer *uniformBuffer;

    SDL_LockMutex(renderer->acquireUniformBufferLock);

    if (renderer->uniformBufferPoolCount > 0) {
        uniformBuffer = renderer->uniformBufferPool[renderer->uniformBufferPoolCount - 1];
        renderer->uniformBufferPoolCount -= 1;
    } else {
        uniformBuffer = VULKAN_INTERNAL_CreateUniformBuffer(
            renderer,
            UNIFORM_BUFFER_SIZE);
    }

    SDL_UnlockMutex(renderer->acquireUniformBufferLock);

    VULKAN_INTERNAL_TrackUniformBuffer(commandBuffer, uniformBuffer);

    return uniformBuffer;
}

static void VULKAN_INTERNAL_ReturnUniformBufferToPool(
    VulkanRenderer *renderer,
    VulkanUniformBuffer *uniformBuffer)
{
    if (renderer->uniformBufferPoolCount >= renderer->uniformBufferPoolCapacity) {
        renderer->uniformBufferPoolCapacity *= 2;
        renderer->uniformBufferPool = SDL_realloc(
            renderer->uniformBufferPool,
            renderer->uniformBufferPoolCapacity * sizeof(VulkanUniformBuffer *));
    }

    renderer->uniformBufferPool[renderer->uniformBufferPoolCount] = uniformBuffer;
    renderer->uniformBufferPoolCount += 1;

    uniformBuffer->writeOffset = 0;
    uniformBuffer->drawOffset = 0;
}

static void VULKAN_INTERNAL_PushUniformData(
    VulkanCommandBuffer *commandBuffer,
    VulkanUniformBufferStage uniformBufferStage,
    Uint32 slotIndex,
    const void *data,
    Uint32 length)
{
    Uint32 blockSize =
        VULKAN_INTERNAL_NextHighestAlignment32(
            length,
            commandBuffer->renderer->minUBOAlignment);

    VulkanUniformBuffer *uniformBuffer;

    if (uniformBufferStage == VULKAN_UNIFORM_BUFFER_STAGE_VERTEX) {
        if (commandBuffer->vertexUniformBuffers[slotIndex] == NULL) {
            commandBuffer->vertexUniformBuffers[slotIndex] = VULKAN_INTERNAL_AcquireUniformBufferFromPool(
                commandBuffer);
        }
        uniformBuffer = commandBuffer->vertexUniformBuffers[slotIndex];
    } else if (uniformBufferStage == VULKAN_UNIFORM_BUFFER_STAGE_FRAGMENT) {
        if (commandBuffer->fragmentUniformBuffers[slotIndex] == NULL) {
            commandBuffer->fragmentUniformBuffers[slotIndex] = VULKAN_INTERNAL_AcquireUniformBufferFromPool(
                commandBuffer);
        }
        uniformBuffer = commandBuffer->fragmentUniformBuffers[slotIndex];
    } else if (uniformBufferStage == VULKAN_UNIFORM_BUFFER_STAGE_COMPUTE) {
        if (commandBuffer->computeUniformBuffers[slotIndex] == NULL) {
            commandBuffer->computeUniformBuffers[slotIndex] = VULKAN_INTERNAL_AcquireUniformBufferFromPool(
                commandBuffer);
        }
        uniformBuffer = commandBuffer->computeUniformBuffers[slotIndex];
    } else {
        SDL_LogError(SDL_LOG_CATEGORY_GPU, "Unrecognized shader stage!");
        return;
    }

    // If there is no more room, acquire a new uniform buffer
    if (uniformBuffer->writeOffset + blockSize + MAX_UBO_SECTION_SIZE >= uniformBuffer->buffer->size) {
        uniformBuffer = VULKAN_INTERNAL_AcquireUniformBufferFromPool(commandBuffer);

        uniformBuffer->drawOffset = 0;
        uniformBuffer->writeOffset = 0;

        if (uniformBufferStage == VULKAN_UNIFORM_BUFFER_STAGE_VERTEX) {
            commandBuffer->vertexUniformBuffers[slotIndex] = uniformBuffer;
            commandBuffer->needNewVertexUniformDescriptorSet = true;
        } else if (uniformBufferStage == VULKAN_UNIFORM_BUFFER_STAGE_FRAGMENT) {
            commandBuffer->fragmentUniformBuffers[slotIndex] = uniformBuffer;
            commandBuffer->needNewFragmentUniformDescriptorSet = true;
        } else if (uniformBufferStage == VULKAN_UNIFORM_BUFFER_STAGE_COMPUTE) {
            commandBuffer->computeUniformBuffers[slotIndex] = uniformBuffer;
            commandBuffer->needNewComputeUniformDescriptorSet = true;
        } else {
            SDL_LogError(SDL_LOG_CATEGORY_GPU, "Unrecognized shader stage!");
            return;
        }
    }

    uniformBuffer->drawOffset = uniformBuffer->writeOffset;

    Uint8 *dst =
        uniformBuffer->buffer->usedRegion->allocation->mapPointer +
        uniformBuffer->buffer->usedRegion->resourceOffset +
        uniformBuffer->writeOffset;

    SDL_memcpy(
        dst,
        data,
        length);

    uniformBuffer->writeOffset += blockSize;

    if (uniformBufferStage == VULKAN_UNIFORM_BUFFER_STAGE_VERTEX) {
        commandBuffer->needNewVertexUniformOffsets = true;
    } else if (uniformBufferStage == VULKAN_UNIFORM_BUFFER_STAGE_FRAGMENT) {
        commandBuffer->needNewFragmentUniformOffsets = true;
    } else if (uniformBufferStage == VULKAN_UNIFORM_BUFFER_STAGE_COMPUTE) {
        commandBuffer->needNewComputeUniformOffsets = true;
    } else {
        SDL_LogError(SDL_LOG_CATEGORY_GPU, "Unrecognized shader stage!");
        return;
    }
}

static void VULKAN_INTERNAL_BeginBufferTimestamps(
    VulkanCommandBuffer *commandBuffer,
    const SDL_GPUTimestampInfo *timestampInfo)
{
    VulkanRenderer *renderer = commandBuffer->renderer;
    if (!timestampInfo || !commandBuffer->timestampQueryPool) {
        return;
    }

    commandBuffer->timestampBuffer = timestampInfo->timestamp_buffer;
    commandBuffer->passStartTimestampOffset = timestampInfo->pass_start_timestamp_offset;
    commandBuffer->passEndTimestampOffset = timestampInfo->pass_end_timestamp_offset;

    // Write outside render passes so multiview still consumes just one pair of queries.
    renderer->vkCmdResetQueryPool(commandBuffer->commandBuffer, commandBuffer->timestampQueryPool, 0, 2);
    renderer->vkCmdWriteTimestamp(
        commandBuffer->commandBuffer,
        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        commandBuffer->timestampQueryPool,
        0);
}

static void VULKAN_INTERNAL_EndBufferTimestamps(
    VulkanCommandBuffer *commandBuffer)
{
    VulkanRenderer *renderer = commandBuffer->renderer;
    if (commandBuffer->timestampBuffer != NULL) {
        renderer->vkCmdWriteTimestamp(
            commandBuffer->commandBuffer,
            VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
            commandBuffer->timestampQueryPool,
            1);

        VulkanBuffer *timestampBuffer = VULKAN_INTERNAL_PrepareBufferForWrite(
            renderer,
            commandBuffer,
            (VulkanBufferContainer *)commandBuffer->timestampBuffer,
            false,
            VULKAN_BUFFER_USAGE_MODE_COPY_DESTINATION);

        renderer->vkCmdCopyQueryPoolResults(
            commandBuffer->commandBuffer,
            commandBuffer->timestampQueryPool,
            0,
            1,
            timestampBuffer->buffer,
            commandBuffer->passStartTimestampOffset,
            8,
            VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);

        renderer->vkCmdCopyQueryPoolResults(
            commandBuffer->commandBuffer,
            commandBuffer->timestampQueryPool,
            1,
            1,
            timestampBuffer->buffer,
            commandBuffer->passEndTimestampOffset,
            8,
            VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);

        VULKAN_INTERNAL_BufferTransitionToDefaultUsage(
            renderer,
            commandBuffer,
            VULKAN_BUFFER_USAGE_MODE_COPY_DESTINATION,
            timestampBuffer);

        VULKAN_INTERNAL_TrackBuffer(
            commandBuffer,
            timestampBuffer);
        VULKAN_INTERNAL_TrackBufferMemory(
            commandBuffer,
            timestampBuffer);

        commandBuffer->timestampBuffer = NULL;
    }
}

static bool VULKAN_BeginRenderPass(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_GPURenderPassInfo *renderPassInfo,
    const SDL_GPURenderPassCreateInfo *createinfo)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;
    VkRenderPass renderPass;
    VulkanFramebuffer *framebuffer;

    const SDL_GPUColorTargetInfo *colorTargetInfos = renderPassInfo->color_target_infos;
    Uint32 numColorTargets = renderPassInfo->num_color_targets;
    const SDL_GPUDepthStencilTargetInfo2 *depthStencilTargetInfo = renderPassInfo->depth_stencil_target_info;
    const SDL_GPUStorageTextureReadWriteBinding *readWriteVertexStorageTextureBindings = renderPassInfo->readwrite_vertex_storage_texture_bindings;
    Uint32 numReadWriteVertexStorageTextureBindings = renderPassInfo->num_readwrite_vertex_storage_texture_bindings;
    const SDL_GPUStorageBufferReadWriteBinding *readWriteVertexStorageBufferBindings = renderPassInfo->readwrite_vertex_storage_buffer_bindings;
    Uint32 numReadWriteVertexStorageBufferBindings = renderPassInfo->num_readwrite_vertex_storage_buffer_bindings;
    const SDL_GPUStorageTextureReadWriteBinding *readWriteFragmentStorageTextureBindings = renderPassInfo->readwrite_fragment_storage_texture_bindings;
    Uint32 numReadWriteFragmentStorageTextureBindings = renderPassInfo->num_readwrite_fragment_storage_texture_bindings;
    const SDL_GPUStorageBufferReadWriteBinding *readWriteFragmentStorageBufferBindings = renderPassInfo->readwrite_fragment_storage_buffer_bindings;
    Uint32 numReadWriteFragmentStorageBufferBindings = renderPassInfo->num_readwrite_fragment_storage_buffer_bindings;
    SDL_GPUBuffer *occlusionBuffer = renderPassInfo->occlusion_buffer;
    const Uint32 viewMask = createinfo ? createinfo->view_mask : 0;
    SDL_GPUTexture *foveationMap = createinfo ? createinfo->foveation_map : NULL;
    const SDL_GPUFoveationOffset *foveationOffsets = createinfo ? createinfo->foveation_offsets : NULL;
    const Uint32 numFoveationOffsets = createinfo ? createinfo->num_foveation_offsets : 0;

    Uint32 w, h;
    VkClearValue *clearValues;
    Uint32 clearCount = 0;
    Uint32 totalColorAttachmentCount = 0;
    Uint32 i;
    SDL_GPUViewport defaultViewport;
    SDL_Rect defaultScissor;
    SDL_FColor defaultBlendConstants;
    Uint32 framebufferWidth = SDL_MAX_UINT32;
    Uint32 framebufferHeight = SDL_MAX_UINT32;
    const Uint32 requiredLayers = SDL_GPU_ViewMaskRequiredLayers(viewMask);
    VulkanTexture *foveationTexture = NULL;

    for (i = 0; i < numColorTargets; i += 1) {
        VulkanTextureContainer *textureContainer = (VulkanTextureContainer *)colorTargetInfos[i].texture;

        w = SDL_max(1u, textureContainer->header.info.width >> colorTargetInfos[i].mip_level);
        h = SDL_max(1u, textureContainer->header.info.height >> colorTargetInfos[i].mip_level);

        // The framebuffer cannot be larger than the smallest attachment.
        if (w < framebufferWidth) {
            framebufferWidth = w;
        }
        if (h < framebufferHeight) {
            framebufferHeight = h;
        }
    }

    if (depthStencilTargetInfo != NULL) {
        VulkanTextureContainer *textureContainer = (VulkanTextureContainer *)depthStencilTargetInfo->texture;

        w = SDL_max(1u, textureContainer->header.info.width >> depthStencilTargetInfo->mip_level);
        h = SDL_max(1u, textureContainer->header.info.height >> depthStencilTargetInfo->mip_level);

        // The framebuffer cannot be larger than the smallest attachment.
        if (w < framebufferWidth) {
            framebufferWidth = w;
        }
        if (h < framebufferHeight) {
            framebufferHeight = h;
        }
    }

    if (foveationMap != NULL) {
        VulkanTextureContainer *mapContainer = (VulkanTextureContainer *)foveationMap;
        if (!mapContainer->activeTexture || !mapContainer->activeTexture->foveationMap) {
            SDL_SetError("foveation_map was not created as a Vulkan foveation map");
            return false;
        }
        foveationTexture = mapContainer->activeTexture;

        if (renderer->foveationState.caps.method == SDL_GPU_FOVEATIONMETHOD_FRAGMENT_DENSITY_MAP) {
            const Uint32 maxTileW = renderer->foveationState.maxTileWidth > 0
                ? renderer->foveationState.maxTileWidth
                : renderer->foveationState.caps.tile_width;
            const Uint32 maxTileH = renderer->foveationState.maxTileHeight > 0
                ? renderer->foveationState.maxTileHeight
                : renderer->foveationState.caps.tile_height;
            const Uint32 minMapW = (framebufferWidth + maxTileW - 1u) / maxTileW;
            const Uint32 minMapH = (framebufferHeight + maxTileH - 1u) / maxTileH;
            if (mapContainer->header.info.width < minMapW || mapContainer->header.info.height < minMapH) {
                SDL_SetError("Fragment density map dimensions (%ux%u) are smaller than required (%ux%u) for framebuffer %ux%u",
                             mapContainer->header.info.width, mapContainer->header.info.height,
                             minMapW, minMapH, framebufferWidth, framebufferHeight);
                return false;
            }
            if (!renderer->foveationState.supportsNonSubsampledImages) {
                for (i = 0; i < numColorTargets; i += 1) {
                    VulkanTextureContainer *colorContainer = (VulkanTextureContainer *)colorTargetInfos[i].texture;
                    if (!colorContainer->activeTexture->subsampled) {
                        SDL_SetError("Color target %u must be created with SDL_GPU_TEXTUREUSAGE_SUBSAMPLED when fragmentDensityMapNonSubsampledImages is unsupported", i);
                        return false;
                    }
                    if (colorTargetInfos[i].store_op == SDL_GPU_STOREOP_RESOLVE ||
                        colorTargetInfos[i].store_op == SDL_GPU_STOREOP_RESOLVE_AND_STORE) {
                        VulkanTextureContainer *resolveContainer = (VulkanTextureContainer *)colorTargetInfos[i].resolve_texture;
                        if (!resolveContainer->activeTexture->subsampled) {
                            SDL_SetError("Resolve target %u must be created with SDL_GPU_TEXTUREUSAGE_SUBSAMPLED when fragmentDensityMapNonSubsampledImages is unsupported", i);
                            return false;
                        }
                    }
                }
                if (depthStencilTargetInfo != NULL) {
                    VulkanTextureContainer *depthContainer = (VulkanTextureContainer *)depthStencilTargetInfo->texture;
                    if (!depthContainer->activeTexture->subsampled) {
                        SDL_SetError("Depth-stencil target must be created with SDL_GPU_TEXTUREUSAGE_SUBSAMPLED when fragmentDensityMapNonSubsampledImages is unsupported");
                        return false;
                    }
                }
            }
        }

        if (numFoveationOffsets > 0) {
            if (!renderer->foveationState.caps.supports_offset ||
                renderer->cmdBeginRenderPass2 == NULL ||
                renderer->cmdEndRenderPass2 == NULL) {
                SDL_SetError("Per-view foveation offsets are not supported on this Vulkan device");
                return false;
            }
            // VUID-VkRenderPassFragmentDensityMapOffsetEndInfoEXT-fragmentDensityOffsetCount-06510/06511:
            // offset count must be 1 for single-view passes and match the FDM view layerCount for multiview.
            const Uint32 offsetCount = (viewMask != 0) ? foveationTexture->layerCount : 1u;
            if (offsetCount == 0 || offsetCount > SDL_arraysize(vulkanCommandBuffer->foveationOffsets)) {
                SDL_SetError("foveation_map layer count exceeds supported foveation offset array size");
                return false;
            }
            if (numFoveationOffsets > 1 && offsetCount < numFoveationOffsets) {
                SDL_SetError("Per-view foveation offsets require a layered foveation_map");
                return false;
            }
            if (!foveationTexture->supportsFoveationOffset) {
                SDL_SetError("foveation_map does not support fragment density map offsets");
                return false;
            }
            for (i = 0; i < numColorTargets; i += 1) {
                VulkanTextureContainer *colorContainer = (VulkanTextureContainer *)colorTargetInfos[i].texture;
                if (!colorContainer->activeTexture->supportsFoveationOffset) {
                    SDL_SetError("Color target %u does not support fragment density map offsets", i);
                    return false;
                }
                if (colorTargetInfos[i].store_op == SDL_GPU_STOREOP_RESOLVE ||
                    colorTargetInfos[i].store_op == SDL_GPU_STOREOP_RESOLVE_AND_STORE) {
                    VulkanTextureContainer *resolveContainer = (VulkanTextureContainer *)colorTargetInfos[i].resolve_texture;
                    if (!resolveContainer->activeTexture->supportsFoveationOffset) {
                        SDL_SetError("Resolve target %u does not support fragment density map offsets", i);
                        return false;
                    }
                }
            }
            if (depthStencilTargetInfo != NULL) {
                VulkanTextureContainer *depthContainer = (VulkanTextureContainer *)depthStencilTargetInfo->texture;
                if (!depthContainer->activeTexture->supportsFoveationOffset) {
                    SDL_SetError("Depth-stencil target does not support fragment density map offsets");
                    return false;
                }
            }
            for (i = 0; i < offsetCount; i += 1) {
                if (numFoveationOffsets == 1) {
                    vulkanCommandBuffer->foveationOffsets[i].x = foveationOffsets[0].x;
                    vulkanCommandBuffer->foveationOffsets[i].y = foveationOffsets[0].y;
                } else if (i < numFoveationOffsets) {
                    vulkanCommandBuffer->foveationOffsets[i].x = foveationOffsets[i].x;
                    vulkanCommandBuffer->foveationOffsets[i].y = foveationOffsets[i].y;
                } else {
                    vulkanCommandBuffer->foveationOffsets[i].x = 0;
                    vulkanCommandBuffer->foveationOffsets[i].y = 0;
                }
            }
            vulkanCommandBuffer->foveationOffsetCount = offsetCount;
        } else {
            vulkanCommandBuffer->foveationOffsetCount = 0;
        }
    } else {
        vulkanCommandBuffer->foveationOffsetCount = 0;
    }

    vulkanCommandBuffer->foveationMap = foveationTexture;
    vulkanCommandBuffer->renderPassViewMask = viewMask;
    vulkanCommandBuffer->renderPassLayerCount = requiredLayers;
    const bool densityMapFoveation =
        foveationTexture != NULL &&
        renderer->foveationState.caps.method == SDL_GPU_FOVEATIONMETHOD_FRAGMENT_DENSITY_MAP;
    vulkanCommandBuffer->activeViewportCount =
        (viewMask != 0 && !densityMapFoveation && renderer->supportsMultiViewport)
            ? SDL_min(requiredLayers, renderer->maxViewports)
            : 1;
    vulkanCommandBuffer->renderPassStarted = false;
    vulkanCommandBuffer->renderPassUsesRenderPass2 = false;

    VulkanImageBarrierBatch barrierBatch;
    SDL_zero(barrierBatch);

    for (i = 0; i < numColorTargets; i += 1) {
        VulkanTextureContainer *textureContainer = (VulkanTextureContainer *)colorTargetInfos[i].texture;
        VulkanTextureSubresource *subresource = VULKAN_INTERNAL_PrepareTextureSubresourceRangeForWriteBatched(
            renderer,
            vulkanCommandBuffer,
            &barrierBatch,
            textureContainer,
            textureContainer->header.info.type == SDL_GPU_TEXTURETYPE_3D ? 0 : colorTargetInfos[i].layer_or_depth_plane,
            requiredLayers,
            colorTargetInfos[i].mip_level,
            colorTargetInfos[i].cycle,
            VULKAN_TEXTURE_USAGE_MODE_COLOR_ATTACHMENT);

        vulkanCommandBuffer->colorAttachmentSubresources[vulkanCommandBuffer->colorAttachmentSubresourceCount] = subresource;
        vulkanCommandBuffer->colorAttachmentSubresourceCount += 1;
        VULKAN_INTERNAL_TrackTexture(vulkanCommandBuffer, subresource->parent);
        VULKAN_INTERNAL_TrackTextureMemory(vulkanCommandBuffer, subresource->parent);
        totalColorAttachmentCount += 1;
        clearCount += 1;

        if (colorTargetInfos[i].store_op == SDL_GPU_STOREOP_RESOLVE || colorTargetInfos[i].store_op == SDL_GPU_STOREOP_RESOLVE_AND_STORE) {
            VulkanTextureContainer *resolveContainer = (VulkanTextureContainer *)colorTargetInfos[i].resolve_texture;
            VulkanTextureSubresource *resolveSubresource = VULKAN_INTERNAL_PrepareTextureSubresourceRangeForWriteBatched(
                renderer,
                vulkanCommandBuffer,
                &barrierBatch,
                resolveContainer,
                colorTargetInfos[i].resolve_layer,
                requiredLayers,
                colorTargetInfos[i].resolve_mip_level,
                colorTargetInfos[i].cycle_resolve_texture,
                VULKAN_TEXTURE_USAGE_MODE_COLOR_ATTACHMENT);

            vulkanCommandBuffer->resolveAttachmentSubresources[vulkanCommandBuffer->resolveAttachmentSubresourceCount] = resolveSubresource;
            vulkanCommandBuffer->resolveAttachmentSubresourceCount += 1;
            VULKAN_INTERNAL_TrackTexture(vulkanCommandBuffer, resolveSubresource->parent);
            VULKAN_INTERNAL_TrackTextureMemory(vulkanCommandBuffer, resolveSubresource->parent);
            totalColorAttachmentCount += 1;
            clearCount += 1;
        }
    }

    if (depthStencilTargetInfo != NULL) {
        VulkanTextureContainer *textureContainer = (VulkanTextureContainer *)depthStencilTargetInfo->texture;
        VulkanTextureSubresource *subresource = VULKAN_INTERNAL_PrepareTextureSubresourceRangeForWriteBatched(
            renderer,
            vulkanCommandBuffer,
            &barrierBatch,
            textureContainer,
            depthStencilTargetInfo->layer,
            requiredLayers,
            depthStencilTargetInfo->mip_level,
            depthStencilTargetInfo->cycle,
            VULKAN_TEXTURE_USAGE_MODE_DEPTH_STENCIL_ATTACHMENT);

        vulkanCommandBuffer->depthStencilAttachmentSubresource = subresource;
        VULKAN_INTERNAL_TrackTexture(vulkanCommandBuffer, subresource->parent);
        VULKAN_INTERNAL_TrackTextureMemory(vulkanCommandBuffer, subresource->parent);
        clearCount += 1;
    }

    VULKAN_INTERNAL_FlushImageBarrierBatch(renderer, vulkanCommandBuffer, &barrierBatch);

    // Fetch required render objects

    renderPass = VULKAN_INTERNAL_FetchRenderPass(
        renderer,
        viewMask, vulkanCommandBuffer->foveationMap != NULL,
        colorTargetInfos,
        numColorTargets,
        depthStencilTargetInfo);

    framebuffer = (renderPass != VK_NULL_HANDLE) ? VULKAN_INTERNAL_FetchFramebuffer(
        renderer,
        viewMask, vulkanCommandBuffer->foveationMap,
        renderPass,
        colorTargetInfos,
        numColorTargets,
        depthStencilTargetInfo,
        framebufferWidth,
        framebufferHeight) : NULL;

    if (renderPass == VK_NULL_HANDLE || framebuffer == NULL) {
        for (i = 0; i < vulkanCommandBuffer->colorAttachmentSubresourceCount; i += 1) {
            VulkanTextureSubresource *subresource = vulkanCommandBuffer->colorAttachmentSubresources[i];
            if (!(subresource->parent->usage & SDL_GPU_TEXTUREUSAGE_TRANSIENT)) {
                VULKAN_INTERNAL_QueueTextureLayerRangeMemoryBarrier(
                    renderer,
                    vulkanCommandBuffer,
                    &barrierBatch,
                    VULKAN_TEXTURE_USAGE_MODE_COLOR_ATTACHMENT,
                    VULKAN_INTERNAL_DefaultTextureUsageMode(subresource->parent),
                    subresource->parent,
                    subresource->level,
                    subresource->layer,
                    requiredLayers);
            }
        }
        vulkanCommandBuffer->colorAttachmentSubresourceCount = 0;
        SDL_zeroa(vulkanCommandBuffer->colorAttachmentSubresources);

        for (i = 0; i < vulkanCommandBuffer->resolveAttachmentSubresourceCount; i += 1) {
            VulkanTextureSubresource *subresource = vulkanCommandBuffer->resolveAttachmentSubresources[i];
            if (!(subresource->parent->usage & SDL_GPU_TEXTUREUSAGE_TRANSIENT)) {
                VULKAN_INTERNAL_QueueTextureLayerRangeMemoryBarrier(
                    renderer,
                    vulkanCommandBuffer,
                    &barrierBatch,
                    VULKAN_TEXTURE_USAGE_MODE_COLOR_ATTACHMENT,
                    VULKAN_INTERNAL_DefaultTextureUsageMode(subresource->parent),
                    subresource->parent,
                    subresource->level,
                    subresource->layer,
                    requiredLayers);
            }
        }
        vulkanCommandBuffer->resolveAttachmentSubresourceCount = 0;
        SDL_zeroa(vulkanCommandBuffer->resolveAttachmentSubresources);

        if (vulkanCommandBuffer->depthStencilAttachmentSubresource != NULL) {
            VulkanTextureSubresource *subresource = vulkanCommandBuffer->depthStencilAttachmentSubresource;
            if (!(subresource->parent->usage & SDL_GPU_TEXTUREUSAGE_TRANSIENT)) {
                VULKAN_INTERNAL_QueueTextureLayerRangeMemoryBarrier(
                    renderer,
                    vulkanCommandBuffer,
                    &barrierBatch,
                    VULKAN_TEXTURE_USAGE_MODE_DEPTH_STENCIL_ATTACHMENT,
                    VULKAN_INTERNAL_DefaultTextureUsageMode(subresource->parent),
                    subresource->parent,
                    subresource->level,
                    subresource->layer,
                    requiredLayers);
            }
            vulkanCommandBuffer->depthStencilAttachmentSubresource = NULL;
        }
        VULKAN_INTERNAL_FlushImageBarrierBatch(renderer, vulkanCommandBuffer, &barrierBatch);

        vulkanCommandBuffer->foveationMap = NULL;
        vulkanCommandBuffer->foveationOffsetCount = 0;
        vulkanCommandBuffer->renderPassUsesRenderPass2 = false;
        vulkanCommandBuffer->renderPassViewMask = 0;
        vulkanCommandBuffer->renderPassLayerCount = 1;
        vulkanCommandBuffer->activeViewportCount = 1;
        return false;
    }

    if (vulkanCommandBuffer->foveationMap) {
        VULKAN_INTERNAL_TrackTexture(vulkanCommandBuffer, vulkanCommandBuffer->foveationMap);
    }
    VULKAN_INTERNAL_TrackFramebuffer(vulkanCommandBuffer, framebuffer);

    VULKAN_INTERNAL_BeginPassTimestamps(renderer, vulkanCommandBuffer);

    // Set clear values

    clearValues = SDL_stack_alloc(VkClearValue, clearCount);

    int clearIndex = 0;
    for (i = 0; i < numColorTargets; i += 1) {
        clearValues[clearIndex].color.float32[0] = colorTargetInfos[i].clear_color.r;
        clearValues[clearIndex].color.float32[1] = colorTargetInfos[i].clear_color.g;
        clearValues[clearIndex].color.float32[2] = colorTargetInfos[i].clear_color.b;
        clearValues[clearIndex].color.float32[3] = colorTargetInfos[i].clear_color.a;
        clearIndex += 1;

        if (colorTargetInfos[i].store_op == SDL_GPU_STOREOP_RESOLVE || colorTargetInfos[i].store_op == SDL_GPU_STOREOP_RESOLVE_AND_STORE) {
            // Skip over the resolve texture, we're not clearing it
            clearIndex += 1;
        }
    }

    if (depthStencilTargetInfo != NULL) {
        clearValues[totalColorAttachmentCount].depthStencil.depth =
            depthStencilTargetInfo->clear_depth;
        clearValues[totalColorAttachmentCount].depthStencil.stencil =
            depthStencilTargetInfo->clear_stencil;
    }

    // Barriers on read-write storage resources.

    for (i = 0; i < numReadWriteVertexStorageTextureBindings; i += 1) {
        VulkanTextureContainer *textureContainer = (VulkanTextureContainer *)readWriteVertexStorageTextureBindings[i].texture;
        VulkanTextureSubresource *subresource = VULKAN_INTERNAL_PrepareTextureSubresourceForWrite(
            renderer,
            vulkanCommandBuffer,
            textureContainer,
            readWriteVertexStorageTextureBindings[i].layer,
            readWriteVertexStorageTextureBindings[i].mip_level,
            readWriteVertexStorageTextureBindings[i].cycle,
            VULKAN_TEXTURE_USAGE_MODE_GRAPHICS_STORAGE_READ_WRITE);

        vulkanCommandBuffer->readWriteVertexStorageTextureSubresources[i] = subresource;
        vulkanCommandBuffer->readWriteVertexStorageTextureViewBindings[i] = subresource->computeWriteView;

        VULKAN_INTERNAL_TrackTexture(
            vulkanCommandBuffer,
            subresource->parent);
        VULKAN_INTERNAL_TrackTextureMemory(
            vulkanCommandBuffer,
            subresource->parent);
    }
    vulkanCommandBuffer->readWriteVertexStorageTextureSubresourceCount = numReadWriteVertexStorageTextureBindings;

    for (i = 0; i < numReadWriteVertexStorageBufferBindings; i += 1) {
        VulkanBufferContainer *bufferContainer = (VulkanBufferContainer *)readWriteVertexStorageBufferBindings[i].buffer;
        VulkanBuffer *buffer = VULKAN_INTERNAL_PrepareBufferForWrite(
            renderer,
            vulkanCommandBuffer,
            bufferContainer,
            readWriteVertexStorageBufferBindings[i].cycle,
            VULKAN_BUFFER_USAGE_MODE_GRAPHICS_STORAGE_READ_WRITE);

        vulkanCommandBuffer->readWriteVertexStorageBuffers[i] = buffer;
        vulkanCommandBuffer->readWriteVertexStorageBufferBindings[i] = buffer->buffer;

        VULKAN_INTERNAL_TrackBuffer(
            vulkanCommandBuffer,
            buffer);
        VULKAN_INTERNAL_TrackBufferMemory(
            vulkanCommandBuffer,
            buffer);
    }
    vulkanCommandBuffer->readWriteVertexStorageBufferCount = numReadWriteVertexStorageBufferBindings;

    for (i = 0; i < numReadWriteFragmentStorageTextureBindings; i += 1) {
        VulkanTextureContainer *textureContainer = (VulkanTextureContainer *)readWriteFragmentStorageTextureBindings[i].texture;
        VulkanTextureSubresource *subresource = VULKAN_INTERNAL_PrepareTextureSubresourceForWrite(
            renderer,
            vulkanCommandBuffer,
            textureContainer,
            readWriteFragmentStorageTextureBindings[i].layer,
            readWriteFragmentStorageTextureBindings[i].mip_level,
            readWriteFragmentStorageTextureBindings[i].cycle,
            VULKAN_TEXTURE_USAGE_MODE_GRAPHICS_STORAGE_READ_WRITE);

        vulkanCommandBuffer->readWriteFragmentStorageTextureSubresources[i] = subresource;
        vulkanCommandBuffer->readWriteFragmentStorageTextureViewBindings[i] = subresource->computeWriteView;

        VULKAN_INTERNAL_TrackTexture(
            vulkanCommandBuffer,
            subresource->parent);
        VULKAN_INTERNAL_TrackTextureMemory(
            vulkanCommandBuffer,
            subresource->parent);
    }
    vulkanCommandBuffer->readWriteFragmentStorageTextureSubresourceCount = numReadWriteFragmentStorageTextureBindings;

    for (i = 0; i < numReadWriteFragmentStorageBufferBindings; i += 1) {
        VulkanBufferContainer *bufferContainer = (VulkanBufferContainer *)readWriteFragmentStorageBufferBindings[i].buffer;
        VulkanBuffer *buffer = VULKAN_INTERNAL_PrepareBufferForWrite(
            renderer,
            vulkanCommandBuffer,
            bufferContainer,
            readWriteFragmentStorageBufferBindings[i].cycle,
            VULKAN_BUFFER_USAGE_MODE_GRAPHICS_STORAGE_READ_WRITE);

        vulkanCommandBuffer->readWriteFragmentStorageBuffers[i] = buffer;
        vulkanCommandBuffer->readWriteFragmentStorageBufferBindings[i] = buffer->buffer;

        VULKAN_INTERNAL_TrackBuffer(
            vulkanCommandBuffer,
            buffer);
        VULKAN_INTERNAL_TrackBufferMemory(
            vulkanCommandBuffer,
            buffer);
    }
    vulkanCommandBuffer->readWriteFragmentStorageBufferCount = numReadWriteFragmentStorageBufferBindings;

    if (occlusionBuffer && vulkanCommandBuffer->occlusionQueryPool) {
        vulkanCommandBuffer->occlusionBuffer = occlusionBuffer;
        renderer->vkCmdResetQueryPool(
            vulkanCommandBuffer->commandBuffer,
            vulkanCommandBuffer->occlusionQueryPool,
            0,
            MAX_OCCLUSION_QUERIES_PER_PASS);
    }

    VULKAN_INTERNAL_BeginBufferTimestamps(vulkanCommandBuffer, renderPassInfo->timestamp_info);

    VkRenderPassBeginInfo renderPassBeginInfo;
    renderPassBeginInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    renderPassBeginInfo.pNext = NULL;
    renderPassBeginInfo.renderPass = renderPass;
    renderPassBeginInfo.framebuffer = framebuffer->framebuffer;
    renderPassBeginInfo.pClearValues = clearValues;
    renderPassBeginInfo.clearValueCount = clearCount;
    renderPassBeginInfo.renderArea.extent.width = framebufferWidth;
    renderPassBeginInfo.renderArea.extent.height = framebufferHeight;
    renderPassBeginInfo.renderArea.offset.x = 0;
    renderPassBeginInfo.renderArea.offset.y = 0;

    if (vulkanCommandBuffer->foveationOffsetCount > 0) {
        VkSubpassBeginInfo subpassBeginInfo;
        SDL_zero(subpassBeginInfo);
        subpassBeginInfo.sType = VK_STRUCTURE_TYPE_SUBPASS_BEGIN_INFO;
        subpassBeginInfo.contents = VK_SUBPASS_CONTENTS_INLINE;
        renderer->cmdBeginRenderPass2(
            vulkanCommandBuffer->commandBuffer,
            &renderPassBeginInfo,
            &subpassBeginInfo);
        vulkanCommandBuffer->renderPassUsesRenderPass2 = true;
    } else {
        renderer->vkCmdBeginRenderPass(
            vulkanCommandBuffer->commandBuffer,
            &renderPassBeginInfo,
            VK_SUBPASS_CONTENTS_INLINE);
        vulkanCommandBuffer->renderPassUsesRenderPass2 = false;
    }

    vulkanCommandBuffer->renderPassStarted = true;
    SDL_stack_free(clearValues);

    // Set sensible default states

    defaultViewport.x = 0;
    defaultViewport.y = 0;
    defaultViewport.w = (float)framebufferWidth;
    defaultViewport.h = (float)framebufferHeight;
    defaultViewport.min_depth = 0;
    defaultViewport.max_depth = 1;

    VULKAN_INTERNAL_SetCurrentViewports(
        vulkanCommandBuffer,
        &defaultViewport,
        1);

    defaultScissor.x = 0;
    defaultScissor.y = 0;
    defaultScissor.w = (Sint32)framebufferWidth;
    defaultScissor.h = (Sint32)framebufferHeight;

    VULKAN_INTERNAL_SetCurrentScissors(
        vulkanCommandBuffer,
        &defaultScissor,
        1);

    defaultBlendConstants.r = 1.0f;
    defaultBlendConstants.g = 1.0f;
    defaultBlendConstants.b = 1.0f;
    defaultBlendConstants.a = 1.0f;

    VULKAN_INTERNAL_SetCurrentBlendConstants(
        vulkanCommandBuffer,
        defaultBlendConstants);

    VULKAN_INTERNAL_SetCurrentStencilReference(
        vulkanCommandBuffer,
        0);

    vulkanCommandBuffer->boundRenderResourceTable = NULL;
    vulkanCommandBuffer->activeRenderResourceTable = NULL;
    vulkanCommandBuffer->activeRenderResourceTableLayout = VK_NULL_HANDLE;
    vulkanCommandBuffer->needBindRenderResourceTable = false;

    return true;
}

static void VULKAN_BindGraphicsPipeline(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUGraphicsPipeline *graphicsPipeline)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;
    VulkanGraphicsPipeline *pipeline = (VulkanGraphicsPipeline *)graphicsPipeline;

    renderer->vkCmdBindPipeline(
        vulkanCommandBuffer->commandBuffer,
        VK_PIPELINE_BIND_POINT_GRAPHICS,
        pipeline->pipeline);

    vulkanCommandBuffer->currentGraphicsPipeline = pipeline;

    VULKAN_INTERNAL_TrackGraphicsPipeline(vulkanCommandBuffer, pipeline);

    // Acquire uniform buffers if necessary
    for (Uint32 i = 0; i < pipeline->resourceLayout->numVertexUniformBuffers; i += 1) {
        if (vulkanCommandBuffer->vertexUniformBuffers[i] == NULL) {
            vulkanCommandBuffer->vertexUniformBuffers[i] = VULKAN_INTERNAL_AcquireUniformBufferFromPool(
                vulkanCommandBuffer);
        }
    }

    for (Uint32 i = 0; i < pipeline->resourceLayout->numFragmentUniformBuffers; i += 1) {
        if (vulkanCommandBuffer->fragmentUniformBuffers[i] == NULL) {
            vulkanCommandBuffer->fragmentUniformBuffers[i] = VULKAN_INTERNAL_AcquireUniformBufferFromPool(
                vulkanCommandBuffer);
        }
    }

    // Mark bindings as needed
    vulkanCommandBuffer->needNewVertexResourceDescriptorSet = true;
    vulkanCommandBuffer->needNewFragmentResourceDescriptorSet = true;
    vulkanCommandBuffer->needNewVertexUniformDescriptorSet = true;
    vulkanCommandBuffer->needNewFragmentUniformDescriptorSet = true;
    vulkanCommandBuffer->needNewVertexUniformOffsets = true;
    vulkanCommandBuffer->needNewFragmentUniformOffsets = true;
    if (vulkanCommandBuffer->boundRenderResourceTable != NULL &&
        pipeline->resourceLayout->usesResourceTable) {
        vulkanCommandBuffer->needBindRenderResourceTable =
            (vulkanCommandBuffer->activeRenderResourceTable != vulkanCommandBuffer->boundRenderResourceTable ||
             vulkanCommandBuffer->activeRenderResourceTableLayout != pipeline->resourceLayout->pipelineLayout);
    } else {
        vulkanCommandBuffer->needBindRenderResourceTable = false;
    }
}

static void VULKAN_BindVertexBuffers(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 firstSlot,
    const SDL_GPUBufferBinding *bindings,
    Uint32 numBindings)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;

    for (Uint32 i = 0; i < numBindings; i += 1) {
        VulkanBuffer *buffer = ((VulkanBufferContainer *)bindings[i].buffer)->activeBuffer;
        if (vulkanCommandBuffer->vertexBuffers[firstSlot + i] != buffer->buffer || vulkanCommandBuffer->vertexBufferOffsets[firstSlot + i] != bindings[i].offset) {
            VULKAN_INTERNAL_TrackBuffer(vulkanCommandBuffer, buffer);

            vulkanCommandBuffer->vertexBuffers[firstSlot + i] = buffer->buffer;
            vulkanCommandBuffer->vertexBufferOffsets[firstSlot + i] = bindings[i].offset;
            vulkanCommandBuffer->needVertexBufferBind = true;
        }
    }

    vulkanCommandBuffer->vertexBufferCount =
        SDL_max(vulkanCommandBuffer->vertexBufferCount, firstSlot + numBindings);
}

static void VULKAN_BindIndexBuffer(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_GPUBufferBinding *binding,
    SDL_GPUIndexElementSize indexElementSize)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;
    VulkanBuffer *vulkanBuffer = ((VulkanBufferContainer *)binding->buffer)->activeBuffer;

    VULKAN_INTERNAL_TrackBuffer(vulkanCommandBuffer, vulkanBuffer);

    renderer->vkCmdBindIndexBuffer(
        vulkanCommandBuffer->commandBuffer,
        vulkanBuffer->buffer,
        (VkDeviceSize)binding->offset,
        SDLToVK_IndexType[indexElementSize]);
}

static void VULKAN_PushVertexUniformData(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 slotIndex,
    const void *data,
    Uint32 length)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;

    VULKAN_INTERNAL_PushUniformData(
        vulkanCommandBuffer,
        VULKAN_UNIFORM_BUFFER_STAGE_VERTEX,
        slotIndex,
        data,
        length);
}

static void VULKAN_PushFragmentUniformData(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 slotIndex,
    const void *data,
    Uint32 length)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;

    VULKAN_INTERNAL_PushUniformData(
        vulkanCommandBuffer,
        VULKAN_UNIFORM_BUFFER_STAGE_FRAGMENT,
        slotIndex,
        data,
        length);
}

static void VULKAN_BeginOcclusionQuery(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUOcclusionQueryType type,
    Uint32 offset)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;

    if (vulkanCommandBuffer->occlusionBuffer != NULL) {
        if (vulkanCommandBuffer->occlusionQueryCount >= SDL_arraysize(vulkanCommandBuffer->occlusionQueryOffsets)) {
            // FIXME: Need to make this dynamic
            SDL_assert_release(!"Too many occlusion queries in this render pass");
            return;
        }
        vulkanCommandBuffer->occlusionQueryOffsets[vulkanCommandBuffer->occlusionQueryCount] = offset;
        vulkanCommandBuffer->occlusionQueryCount += 1;

        renderer->vkCmdBeginQuery(
            vulkanCommandBuffer->commandBuffer,
            vulkanCommandBuffer->occlusionQueryPool,
            offset / 8,
            type == SDL_GPU_OCCLUSION_QUERY_PRECISE ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
    }
}

static void VULKAN_EndOcclusionQuery(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 offset)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;

    if (vulkanCommandBuffer->occlusionBuffer != NULL) {
        renderer->vkCmdEndQuery(
            vulkanCommandBuffer->commandBuffer,
            vulkanCommandBuffer->occlusionQueryPool,
            offset / 8);
    }
}

static void VULKAN_EndRenderPass(
    SDL_GPUCommandBuffer *commandBuffer)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;
    Uint32 i;
    const Uint32 layerCount = vulkanCommandBuffer->renderPassLayerCount > 0 ? vulkanCommandBuffer->renderPassLayerCount : 1;

    if (vulkanCommandBuffer->renderPassStarted) {
        if (vulkanCommandBuffer->renderPassUsesRenderPass2) {
            VkRenderPassFragmentDensityMapOffsetEndInfoEXT offsetEndInfo;
            SDL_zero(offsetEndInfo);
            offsetEndInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_FRAGMENT_DENSITY_MAP_OFFSET_END_INFO_EXT;
            offsetEndInfo.fragmentDensityOffsetCount = vulkanCommandBuffer->foveationOffsetCount;
            offsetEndInfo.pFragmentDensityOffsets = vulkanCommandBuffer->foveationOffsets;

            VkSubpassEndInfo subpassEndInfo;
            SDL_zero(subpassEndInfo);
            subpassEndInfo.sType = VK_STRUCTURE_TYPE_SUBPASS_END_INFO;
            subpassEndInfo.pNext = (vulkanCommandBuffer->foveationOffsetCount > 0) ? &offsetEndInfo : NULL;

            renderer->cmdEndRenderPass2(vulkanCommandBuffer->commandBuffer, &subpassEndInfo);
        } else {
            renderer->vkCmdEndRenderPass(vulkanCommandBuffer->commandBuffer);
        }
    }

    VULKAN_INTERNAL_EndPassTimestamps(renderer, vulkanCommandBuffer);
    VULKAN_INTERNAL_EndBufferTimestamps(vulkanCommandBuffer);

    VulkanImageBarrierBatch barrierBatch;
    SDL_zero(barrierBatch);

    // Copy occlusion query results

    if (vulkanCommandBuffer->occlusionBuffer != NULL) {
        VulkanBuffer *occlusionBuffer = VULKAN_INTERNAL_PrepareBufferForWrite(
            renderer,
            vulkanCommandBuffer,
            (VulkanBufferContainer*)vulkanCommandBuffer->occlusionBuffer,
            false,
            VULKAN_BUFFER_USAGE_MODE_COPY_DESTINATION);

        for (i = 0; i < vulkanCommandBuffer->occlusionQueryCount; i += 1) {
            renderer->vkCmdCopyQueryPoolResults(
                vulkanCommandBuffer->commandBuffer,
                vulkanCommandBuffer->occlusionQueryPool,
                vulkanCommandBuffer->occlusionQueryOffsets[i] / 8,
                1,
                occlusionBuffer->buffer,
                vulkanCommandBuffer->occlusionQueryOffsets[i],
                8,
                VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
        }

        VULKAN_INTERNAL_BufferTransitionToDefaultUsage(
            renderer,
            vulkanCommandBuffer,
            VULKAN_BUFFER_USAGE_MODE_COPY_DESTINATION,
            occlusionBuffer);

        VULKAN_INTERNAL_TrackBuffer(
            vulkanCommandBuffer,
            occlusionBuffer);
        VULKAN_INTERNAL_TrackBufferMemory(
            vulkanCommandBuffer,
            occlusionBuffer);

        vulkanCommandBuffer->occlusionBuffer = NULL;
        vulkanCommandBuffer->occlusionQueryCount = 0;
    }

    // Memory barriers

    for (i = 0; i < vulkanCommandBuffer->colorAttachmentSubresourceCount; i += 1) {
        VulkanTextureSubresource *subresource = vulkanCommandBuffer->colorAttachmentSubresources[i];
        if (!(subresource->parent->usage & SDL_GPU_TEXTUREUSAGE_TRANSIENT)) {
            VULKAN_INTERNAL_QueueTextureLayerRangeMemoryBarrier(
                renderer,
                vulkanCommandBuffer,
                &barrierBatch,
                VULKAN_TEXTURE_USAGE_MODE_COLOR_ATTACHMENT,
                VULKAN_INTERNAL_DefaultTextureUsageMode(subresource->parent),
                subresource->parent,
                subresource->level,
                subresource->layer,
                layerCount);
        }
    }
    vulkanCommandBuffer->colorAttachmentSubresourceCount = 0;

    for (i = 0; i < vulkanCommandBuffer->resolveAttachmentSubresourceCount; i += 1) {
        VulkanTextureSubresource *subresource = vulkanCommandBuffer->resolveAttachmentSubresources[i];
        if (!(subresource->parent->usage & SDL_GPU_TEXTUREUSAGE_TRANSIENT)) {
            VULKAN_INTERNAL_QueueTextureLayerRangeMemoryBarrier(
                renderer,
                vulkanCommandBuffer,
                &barrierBatch,
                VULKAN_TEXTURE_USAGE_MODE_COLOR_ATTACHMENT,
                VULKAN_INTERNAL_DefaultTextureUsageMode(subresource->parent),
                subresource->parent,
                subresource->level,
                subresource->layer,
                layerCount);
        }
    }
    vulkanCommandBuffer->resolveAttachmentSubresourceCount = 0;

    if (vulkanCommandBuffer->depthStencilAttachmentSubresource != NULL) {
        VulkanTextureSubresource *subresource = vulkanCommandBuffer->depthStencilAttachmentSubresource;
        if (!(subresource->parent->usage & SDL_GPU_TEXTUREUSAGE_TRANSIENT)) {
            VULKAN_INTERNAL_QueueTextureLayerRangeMemoryBarrier(
                renderer,
                vulkanCommandBuffer,
                &barrierBatch,
                VULKAN_TEXTURE_USAGE_MODE_DEPTH_STENCIL_ATTACHMENT,
                VULKAN_INTERNAL_DefaultTextureUsageMode(subresource->parent),
                subresource->parent,
                subresource->level,
                subresource->layer,
                layerCount);
        }
        vulkanCommandBuffer->depthStencilAttachmentSubresource = NULL;
    }

    VULKAN_INTERNAL_FlushImageBarrierBatch(renderer, vulkanCommandBuffer, &barrierBatch);

    vulkanCommandBuffer->foveationMap = NULL;
    vulkanCommandBuffer->foveationOffsetCount = 0;
    vulkanCommandBuffer->renderPassViewMask = 0;
    vulkanCommandBuffer->renderPassLayerCount = 1;
    vulkanCommandBuffer->activeViewportCount = 1;
    vulkanCommandBuffer->renderPassStarted = false;
    vulkanCommandBuffer->renderPassUsesRenderPass2 = false;

    for (i = 0; i < vulkanCommandBuffer->readWriteVertexStorageTextureSubresourceCount; i += 1) {
        VULKAN_INTERNAL_TextureSubresourceTransitionToDefaultUsage(
            vulkanCommandBuffer->renderer,
            vulkanCommandBuffer,
            VULKAN_TEXTURE_USAGE_MODE_GRAPHICS_STORAGE_READ_WRITE,
            vulkanCommandBuffer->readWriteVertexStorageTextureSubresources[i]);
    }
    vulkanCommandBuffer->readWriteVertexStorageTextureSubresourceCount = 0;

    for (i = 0; i < vulkanCommandBuffer->readWriteVertexStorageBufferCount; i += 1) {
        VULKAN_INTERNAL_BufferTransitionToDefaultUsage(
            vulkanCommandBuffer->renderer,
            vulkanCommandBuffer,
            VULKAN_BUFFER_USAGE_MODE_GRAPHICS_STORAGE_READ_WRITE,
            vulkanCommandBuffer->readWriteVertexStorageBuffers[i]);
    }
    vulkanCommandBuffer->readWriteVertexStorageBufferCount = 0;

    for (i = 0; i < vulkanCommandBuffer->readWriteFragmentStorageTextureSubresourceCount; i += 1) {
        VULKAN_INTERNAL_TextureSubresourceTransitionToDefaultUsage(
            vulkanCommandBuffer->renderer,
            vulkanCommandBuffer,
            VULKAN_TEXTURE_USAGE_MODE_GRAPHICS_STORAGE_READ_WRITE,
            vulkanCommandBuffer->readWriteFragmentStorageTextureSubresources[i]);
    }
    vulkanCommandBuffer->readWriteFragmentStorageTextureSubresourceCount = 0;

    for (i = 0; i < vulkanCommandBuffer->readWriteFragmentStorageBufferCount; i += 1) {
        VULKAN_INTERNAL_BufferTransitionToDefaultUsage(
            vulkanCommandBuffer->renderer,
            vulkanCommandBuffer,
            VULKAN_BUFFER_USAGE_MODE_GRAPHICS_STORAGE_READ_WRITE,
            vulkanCommandBuffer->readWriteFragmentStorageBuffers[i]);
    }
    vulkanCommandBuffer->readWriteFragmentStorageBufferCount = 0;

    // Reset bind state

    vulkanCommandBuffer->currentGraphicsPipeline = NULL;
    vulkanCommandBuffer->boundRenderResourceTable = NULL;
    vulkanCommandBuffer->activeRenderResourceTable = NULL;
    vulkanCommandBuffer->activeRenderResourceTableLayout = VK_NULL_HANDLE;
    vulkanCommandBuffer->needBindRenderResourceTable = false;

    vulkanCommandBuffer->vertexResourceDescriptorSet = VK_NULL_HANDLE;
    vulkanCommandBuffer->vertexUniformDescriptorSet = VK_NULL_HANDLE;
    vulkanCommandBuffer->fragmentResourceDescriptorSet = VK_NULL_HANDLE;
    vulkanCommandBuffer->fragmentUniformDescriptorSet = VK_NULL_HANDLE;

    SDL_zeroa(vulkanCommandBuffer->colorAttachmentSubresources);
    SDL_zeroa(vulkanCommandBuffer->resolveAttachmentSubresources);
    vulkanCommandBuffer->depthStencilAttachmentSubresource = NULL;

    SDL_zeroa(vulkanCommandBuffer->vertexBuffers);
    SDL_zeroa(vulkanCommandBuffer->vertexBufferOffsets);
    vulkanCommandBuffer->vertexBufferCount = 0;

    SDL_zeroa(vulkanCommandBuffer->vertexSamplerBindings);
    SDL_zeroa(vulkanCommandBuffer->vertexSamplerTextureViewBindings);
    SDL_zeroa(vulkanCommandBuffer->readOnlyVertexStorageTextureViewBindings);
    SDL_zeroa(vulkanCommandBuffer->readOnlyVertexStorageBufferBindings);
    SDL_zeroa(vulkanCommandBuffer->readWriteVertexStorageTextureViewBindings);
    SDL_zeroa(vulkanCommandBuffer->readWriteVertexStorageBufferBindings);
    SDL_zeroa(vulkanCommandBuffer->readWriteVertexStorageTextureSubresources);
    SDL_zeroa(vulkanCommandBuffer->readWriteVertexStorageBuffers);

    SDL_zeroa(vulkanCommandBuffer->fragmentSamplerBindings);
    SDL_zeroa(vulkanCommandBuffer->fragmentSamplerTextureViewBindings);
    SDL_zeroa(vulkanCommandBuffer->readOnlyFragmentStorageTextureViewBindings);
    SDL_zeroa(vulkanCommandBuffer->readOnlyFragmentStorageBufferBindings);
    SDL_zeroa(vulkanCommandBuffer->readWriteFragmentStorageTextureViewBindings);
    SDL_zeroa(vulkanCommandBuffer->readWriteFragmentStorageBufferBindings);
    SDL_zeroa(vulkanCommandBuffer->readWriteFragmentStorageTextureSubresources);
    SDL_zeroa(vulkanCommandBuffer->readWriteFragmentStorageBuffers);
}

static void VULKAN_BeginComputePass(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_GPUComputePassInfo *computePassInfo)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;
    VulkanBufferContainer *bufferContainer;
    VulkanBuffer *buffer;
    Uint32 i;

    const SDL_GPUStorageTextureReadWriteBinding *storageTextureBindings = computePassInfo->readwrite_storage_texture_bindings;
    Uint32 numStorageTextureBindings = computePassInfo->num_readwrite_storage_texture_bindings;
    const SDL_GPUStorageBufferReadWriteBinding *storageBufferBindings = computePassInfo->readwrite_storage_buffer_bindings;
    Uint32 numStorageBufferBindings = computePassInfo->num_readwrite_storage_buffer_bindings;

    vulkanCommandBuffer->readWriteComputeStorageTextureSubresourceCount = numStorageTextureBindings;

    VULKAN_INTERNAL_BeginPassTimestamps(renderer, vulkanCommandBuffer);

    VulkanImageBarrierBatch barrierBatch;
    SDL_zero(barrierBatch);

    for (i = 0; i < numStorageTextureBindings; i += 1) {
        VulkanTextureContainer *textureContainer = (VulkanTextureContainer *)storageTextureBindings[i].texture;
        const bool bindAllLayers = (storageTextureBindings[i].layer == SDL_GPU_STORAGE_TEXTURE_ALL_LAYERS);
        const Uint32 baseLayer = bindAllLayers ? 0 : storageTextureBindings[i].layer;
        const Uint32 texLayerCount =
            (textureContainer->header.info.type == SDL_GPU_TEXTURETYPE_3D)
                ? 1u
                : textureContainer->header.info.layer_count_or_depth;
        const Uint32 layerCount = bindAllLayers ? texLayerCount : 1u;
        VulkanTextureSubresource *subresource = VULKAN_INTERNAL_PrepareTextureSubresourceRangeForWriteBatched(
            renderer,
            vulkanCommandBuffer,
            &barrierBatch,
            textureContainer,
            baseLayer,
            layerCount,
            storageTextureBindings[i].mip_level,
            storageTextureBindings[i].cycle,
            VULKAN_TEXTURE_USAGE_MODE_COMPUTE_STORAGE_READ_WRITE);

        vulkanCommandBuffer->readWriteComputeStorageTextureSubresources[i] = subresource;
        vulkanCommandBuffer->readWriteComputeStorageTextureLayerCounts[i] = layerCount;
        vulkanCommandBuffer->readWriteComputeStorageTextureViewBindings[i] =
            (bindAllLayers && subresource->parent->computeWriteArrayViews != NULL)
                ? subresource->parent->computeWriteArrayViews[storageTextureBindings[i].mip_level]
                : subresource->computeWriteView;

        VULKAN_INTERNAL_TrackTexture(
            vulkanCommandBuffer,
            subresource->parent);
        VULKAN_INTERNAL_TrackTextureMemory(
            vulkanCommandBuffer,
            subresource->parent);
    }

    VULKAN_INTERNAL_FlushImageBarrierBatch(renderer, vulkanCommandBuffer, &barrierBatch);

    for (i = 0; i < numStorageBufferBindings; i += 1) {
        bufferContainer = (VulkanBufferContainer *)storageBufferBindings[i].buffer;
        buffer = VULKAN_INTERNAL_PrepareBufferForWrite(
            renderer,
            vulkanCommandBuffer,
            bufferContainer,
            storageBufferBindings[i].cycle,
            VULKAN_BUFFER_USAGE_MODE_COMPUTE_STORAGE_READ_WRITE);

        vulkanCommandBuffer->readWriteComputeStorageBuffers[i] = buffer;
        vulkanCommandBuffer->readWriteComputeStorageBufferBindings[i] = buffer->buffer;

        VULKAN_INTERNAL_TrackBuffer(
            vulkanCommandBuffer,
            buffer);
        VULKAN_INTERNAL_TrackBufferMemory(
            vulkanCommandBuffer,
            buffer);
    }

    VULKAN_INTERNAL_BeginBufferTimestamps(vulkanCommandBuffer, computePassInfo->timestamp_info);

    vulkanCommandBuffer->boundComputeResourceTable = NULL;
    vulkanCommandBuffer->activeComputeResourceTable = NULL;
    vulkanCommandBuffer->activeComputeResourceTableLayout = VK_NULL_HANDLE;
    vulkanCommandBuffer->needBindComputeResourceTable = false;
}

static void VULKAN_BindComputePipeline(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUComputePipeline *computePipeline)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;
    VulkanComputePipeline *vulkanComputePipeline = (VulkanComputePipeline *)computePipeline;

    renderer->vkCmdBindPipeline(
        vulkanCommandBuffer->commandBuffer,
        VK_PIPELINE_BIND_POINT_COMPUTE,
        vulkanComputePipeline->pipeline);

    vulkanCommandBuffer->currentComputePipeline = vulkanComputePipeline;

    VULKAN_INTERNAL_TrackComputePipeline(vulkanCommandBuffer, vulkanComputePipeline);

    // Acquire uniform buffers if necessary
    for (Uint32 i = 0; i < vulkanComputePipeline->resourceLayout->numUniformBuffers; i += 1) {
        if (vulkanCommandBuffer->computeUniformBuffers[i] == NULL) {
            vulkanCommandBuffer->computeUniformBuffers[i] = VULKAN_INTERNAL_AcquireUniformBufferFromPool(
                vulkanCommandBuffer);
        }
    }

    // Mark binding as needed
    vulkanCommandBuffer->needNewComputeReadWriteDescriptorSet = true;
    vulkanCommandBuffer->needNewComputeReadOnlyDescriptorSet = true;
    vulkanCommandBuffer->needNewComputeUniformDescriptorSet = true;
    if (vulkanCommandBuffer->boundComputeResourceTable != NULL &&
        vulkanComputePipeline->resourceLayout->usesResourceTable) {
        vulkanCommandBuffer->needBindComputeResourceTable =
            (vulkanCommandBuffer->activeComputeResourceTable != vulkanCommandBuffer->boundComputeResourceTable ||
             vulkanCommandBuffer->activeComputeResourceTableLayout != vulkanComputePipeline->resourceLayout->pipelineLayout);
    } else {
        vulkanCommandBuffer->needBindComputeResourceTable = false;
    }
    vulkanCommandBuffer->needNewComputeUniformOffsets = true;
}

static void VULKAN_BindComputeSamplers(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 firstSlot,
    const SDL_GPUTextureSamplerBinding *textureSamplerBindings,
    Uint32 numBindings)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;
    VkPipelineStageFlags computeBarrierSrcStages = 0;

    for (Uint32 i = 0; i < numBindings; i += 1) {
        VulkanTextureContainer *textureContainer = (VulkanTextureContainer *)textureSamplerBindings[i].texture;
        VulkanSampler *sampler = (VulkanSampler *)textureSamplerBindings[i].sampler;
        VulkanTexture *texture = textureContainer->activeTexture;

        if (texture->samplerMissingCompute) {
            computeBarrierSrcStages |=
                (texture->samplerSrcStages != 0)
                    ? texture->samplerSrcStages
                    : VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
            texture->samplerSrcStages |= VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
            texture->samplerMissingCompute = false;
        }

        if (vulkanCommandBuffer->computeSamplerBindings[firstSlot + i] != sampler->sampler) {
            VULKAN_INTERNAL_TrackSampler(
                vulkanCommandBuffer,
                sampler);

            vulkanCommandBuffer->computeSamplerBindings[firstSlot + i] = sampler->sampler;
            vulkanCommandBuffer->needNewComputeReadOnlyDescriptorSet = true;
        }

        if (vulkanCommandBuffer->computeSamplerTextureViewBindings[firstSlot + i] != texture->fullView) {
            VULKAN_INTERNAL_TrackTexture(
                vulkanCommandBuffer,
                texture);

            vulkanCommandBuffer->computeSamplerTextureViewBindings[firstSlot + i] = texture->fullView;
            vulkanCommandBuffer->needNewComputeReadOnlyDescriptorSet = true;
        }
    }

    if (computeBarrierSrcStages != 0) {
        // No layout transition is performed here (some mips/layers may already be in
        // VK_IMAGE_LAYOUT_GENERAL for compute storage writes), so emit a global
        // memory barrier chaining execution/visibility to COMPUTE_SHADER_BIT.
        VkMemoryBarrier barrier;
        SDL_zero(barrier);
        barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        barrier.srcAccessMask = 0;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        renderer->vkCmdPipelineBarrier(
            vulkanCommandBuffer->commandBuffer,
            computeBarrierSrcStages,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            0,
            1,
            &barrier,
            0,
            NULL,
            0,
            NULL);
    }
}

static void VULKAN_BindComputeStorageTextures(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 firstSlot,
    SDL_GPUTexture *const *storageTextures,
    Uint32 numBindings)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;

    for (Uint32 i = 0; i < numBindings; i += 1) {
        VulkanTextureContainer *textureContainer = (VulkanTextureContainer *)storageTextures[i];

        if (vulkanCommandBuffer->readOnlyComputeStorageTextures[firstSlot + i] != textureContainer->activeTexture) {
            /* If a different texture as in this slot, transition it back to its default usage */
            if (vulkanCommandBuffer->readOnlyComputeStorageTextures[firstSlot + i] != NULL) {
                VULKAN_INTERNAL_TextureTransitionToDefaultUsage(
                    renderer,
                    vulkanCommandBuffer,
                    VULKAN_TEXTURE_USAGE_MODE_COMPUTE_STORAGE_READ,
                    vulkanCommandBuffer->readOnlyComputeStorageTextures[firstSlot + i]);
            }

            /* Then transition the new texture and prepare it for binding */
            VULKAN_INTERNAL_TextureTransitionFromDefaultUsage(
                renderer,
                vulkanCommandBuffer,
                VULKAN_TEXTURE_USAGE_MODE_COMPUTE_STORAGE_READ,
                textureContainer->activeTexture);

            VULKAN_INTERNAL_TrackTexture(
                vulkanCommandBuffer,
                textureContainer->activeTexture);

            vulkanCommandBuffer->readOnlyComputeStorageTextures[firstSlot + i] = textureContainer->activeTexture;
            vulkanCommandBuffer->readOnlyComputeStorageTextureViewBindings[firstSlot + i] = textureContainer->activeTexture->fullView;
            vulkanCommandBuffer->needNewComputeReadOnlyDescriptorSet = true;
        }
    }
}

static void VULKAN_BindComputeStorageBuffers(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 firstSlot,
    SDL_GPUBuffer *const *storageBuffers,
    Uint32 numBindings)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;

    for (Uint32 i = 0; i < numBindings; i += 1) {
        VulkanBufferContainer *bufferContainer = (VulkanBufferContainer *)storageBuffers[i];

        if (vulkanCommandBuffer->readOnlyComputeStorageBuffers[firstSlot + i] != bufferContainer->activeBuffer) {
            /* If a different buffer was in this slot, transition it back to its default usage */
            if (vulkanCommandBuffer->readOnlyComputeStorageBuffers[firstSlot + i] != NULL) {
                VULKAN_INTERNAL_BufferTransitionToDefaultUsage(
                    renderer,
                    vulkanCommandBuffer,
                    VULKAN_BUFFER_USAGE_MODE_COMPUTE_STORAGE_READ,
                    vulkanCommandBuffer->readOnlyComputeStorageBuffers[firstSlot + i]);
            }

            /* Then transition the new buffer and prepare it for binding */
            VULKAN_INTERNAL_BufferTransitionFromDefaultUsage(
                renderer,
                vulkanCommandBuffer,
                VULKAN_BUFFER_USAGE_MODE_COMPUTE_STORAGE_READ,
                bufferContainer->activeBuffer);

            VULKAN_INTERNAL_TrackBuffer(
                vulkanCommandBuffer,
                bufferContainer->activeBuffer);

            vulkanCommandBuffer->readOnlyComputeStorageBuffers[firstSlot + i] = bufferContainer->activeBuffer;
            vulkanCommandBuffer->readOnlyComputeStorageBufferBindings[firstSlot + i] = bufferContainer->activeBuffer->buffer;
            vulkanCommandBuffer->needNewComputeReadOnlyDescriptorSet = true;
        }
    }
}

static void VULKAN_PushComputeUniformData(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 slotIndex,
    const void *data,
    Uint32 length)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;

    VULKAN_INTERNAL_PushUniformData(
        vulkanCommandBuffer,
        VULKAN_UNIFORM_BUFFER_STAGE_COMPUTE,
        slotIndex,
        data,
        length);
}

static void VULKAN_INTERNAL_BindComputeDescriptorSets(
    VulkanRenderer *renderer,
    VulkanCommandBuffer *commandBuffer)
{
    VulkanComputePipelineResourceLayout *resourceLayout;
    DescriptorSetLayout *descriptorSetLayout;
    VkWriteDescriptorSet writeDescriptorSets[
        MAX_TEXTURE_SAMPLERS_PER_STAGE +
        MAX_STORAGE_TEXTURES_PER_STAGE +
        MAX_STORAGE_BUFFERS_PER_STAGE +
        MAX_COMPUTE_ACCELERATION_STRUCTURES +
        MAX_STORAGE_WRITE_TEXTURES +
        MAX_STORAGE_WRITE_BUFFERS +
        MAX_UNIFORM_BUFFERS_PER_STAGE];
    VkDescriptorBufferInfo bufferInfos[MAX_STORAGE_BUFFERS_PER_STAGE + MAX_STORAGE_WRITE_BUFFERS + MAX_UNIFORM_BUFFERS_PER_STAGE];
    VkDescriptorImageInfo imageInfos[MAX_TEXTURE_SAMPLERS_PER_STAGE + MAX_STORAGE_TEXTURES_PER_STAGE + MAX_STORAGE_WRITE_TEXTURES];
    VkWriteDescriptorSetAccelerationStructureKHR asWrites[MAX_COMPUTE_ACCELERATION_STRUCTURES];
    VkAccelerationStructureKHR asHandles[MAX_COMPUTE_ACCELERATION_STRUCTURES];
    Uint32 dynamicOffsets[MAX_UNIFORM_BUFFERS_PER_STAGE];
    Uint32 writeCount = 0;
    Uint32 bufferInfoCount = 0;
    Uint32 imageInfoCount = 0;
    Uint32 dynamicOffsetCount = 0;

    const bool needUpdate02 =
        commandBuffer->needNewComputeReadOnlyDescriptorSet ||
        commandBuffer->needNewComputeReadWriteDescriptorSet ||
        commandBuffer->needNewComputeUniformDescriptorSet ||
        commandBuffer->needNewComputeUniformOffsets;

    if (
        !needUpdate02 &&
        !commandBuffer->needBindComputeResourceTable
    ) {
        return;
    }

    resourceLayout = commandBuffer->currentComputePipeline->resourceLayout;

    bool dirtySets[3];
    dirtySets[0] = commandBuffer->needNewComputeReadOnlyDescriptorSet;
    dirtySets[1] = commandBuffer->needNewComputeReadWriteDescriptorSet;
    dirtySets[2] =
        commandBuffer->needNewComputeUniformDescriptorSet ||
        (commandBuffer->needNewComputeUniformOffsets && resourceLayout->numUniformBuffers > 0);

    if (commandBuffer->needNewComputeReadOnlyDescriptorSet) {
        descriptorSetLayout = resourceLayout->descriptorSetLayouts[0];

        commandBuffer->computeReadOnlyDescriptorSet = VULKAN_INTERNAL_FetchDescriptorSet(
            renderer,
            commandBuffer,
            descriptorSetLayout);

        for (Uint32 i = 0; i < resourceLayout->numSamplers; i += 1) {
            VkWriteDescriptorSet *currentWriteDescriptorSet = &writeDescriptorSets[writeCount];

            currentWriteDescriptorSet->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            currentWriteDescriptorSet->pNext = NULL;
            currentWriteDescriptorSet->descriptorCount = 1;
            currentWriteDescriptorSet->descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            currentWriteDescriptorSet->dstArrayElement = 0;
            currentWriteDescriptorSet->dstBinding = i;
            currentWriteDescriptorSet->dstSet = commandBuffer->computeReadOnlyDescriptorSet;
            currentWriteDescriptorSet->pTexelBufferView = NULL;
            currentWriteDescriptorSet->pBufferInfo = NULL;

            imageInfos[imageInfoCount].sampler = commandBuffer->computeSamplerBindings[i];
            imageInfos[imageInfoCount].imageView = commandBuffer->computeSamplerTextureViewBindings[i];
            imageInfos[imageInfoCount].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

            currentWriteDescriptorSet->pImageInfo = &imageInfos[imageInfoCount];

            writeCount += 1;
            imageInfoCount += 1;
        }

        for (Uint32 i = 0; i < resourceLayout->numReadonlyStorageTextures; i += 1) {
            VkWriteDescriptorSet *currentWriteDescriptorSet = &writeDescriptorSets[writeCount];

            currentWriteDescriptorSet->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            currentWriteDescriptorSet->pNext = NULL;
            currentWriteDescriptorSet->descriptorCount = 1;
            currentWriteDescriptorSet->descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; // Yes, we are declaring the readonly storage texture as a sampled image, because shaders are stupid.
            currentWriteDescriptorSet->dstArrayElement = 0;
            currentWriteDescriptorSet->dstBinding = resourceLayout->numSamplers + i;
            currentWriteDescriptorSet->dstSet = commandBuffer->computeReadOnlyDescriptorSet;
            currentWriteDescriptorSet->pTexelBufferView = NULL;
            currentWriteDescriptorSet->pBufferInfo = NULL;

            imageInfos[imageInfoCount].sampler = VK_NULL_HANDLE;
            imageInfos[imageInfoCount].imageView = commandBuffer->readOnlyComputeStorageTextureViewBindings[i];
            imageInfos[imageInfoCount].imageLayout = VK_IMAGE_LAYOUT_GENERAL;

            currentWriteDescriptorSet->pImageInfo = &imageInfos[imageInfoCount];

            writeCount += 1;
            imageInfoCount += 1;
        }

        for (Uint32 i = 0; i < resourceLayout->numReadonlyStorageBuffers; i += 1) {
            VkWriteDescriptorSet *currentWriteDescriptorSet = &writeDescriptorSets[writeCount];

            currentWriteDescriptorSet->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            currentWriteDescriptorSet->pNext = NULL;
            currentWriteDescriptorSet->descriptorCount = 1;
            currentWriteDescriptorSet->descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            currentWriteDescriptorSet->dstArrayElement = 0;
            currentWriteDescriptorSet->dstBinding = resourceLayout->numSamplers + resourceLayout->numReadonlyStorageTextures + i;
            currentWriteDescriptorSet->dstSet = commandBuffer->computeReadOnlyDescriptorSet;
            currentWriteDescriptorSet->pTexelBufferView = NULL;
            currentWriteDescriptorSet->pImageInfo = NULL;

            bufferInfos[bufferInfoCount].buffer = commandBuffer->readOnlyComputeStorageBufferBindings[i];
            bufferInfos[bufferInfoCount].offset = 0;
            bufferInfos[bufferInfoCount].range = VK_WHOLE_SIZE;

            currentWriteDescriptorSet->pBufferInfo = &bufferInfos[bufferInfoCount];

            writeCount += 1;
            bufferInfoCount += 1;
        }

        for (Uint32 i = 0; i < resourceLayout->numAccelerationStructures; i += 1) {
            VkWriteDescriptorSet *currentWriteDescriptorSet = &writeDescriptorSets[writeCount];
            asHandles[i] = commandBuffer->computeAccelerationStructureBindings[i];
            SDL_zero(asWrites[i]);
            asWrites[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
            asWrites[i].accelerationStructureCount = 1;
            asWrites[i].pAccelerationStructures = &asHandles[i];

            currentWriteDescriptorSet->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            currentWriteDescriptorSet->pNext = &asWrites[i];
            currentWriteDescriptorSet->descriptorCount = 1;
            currentWriteDescriptorSet->descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
            currentWriteDescriptorSet->dstArrayElement = 0;
            currentWriteDescriptorSet->dstBinding =
                resourceLayout->numSamplers +
                resourceLayout->numReadonlyStorageTextures +
                resourceLayout->numReadonlyStorageBuffers + i;
            currentWriteDescriptorSet->dstSet = commandBuffer->computeReadOnlyDescriptorSet;
            currentWriteDescriptorSet->pTexelBufferView = NULL;
            currentWriteDescriptorSet->pImageInfo = NULL;
            currentWriteDescriptorSet->pBufferInfo = NULL;

            writeCount += 1;
        }

        commandBuffer->needNewComputeReadOnlyDescriptorSet = false;
    }

    if (commandBuffer->needNewComputeReadWriteDescriptorSet) {
        descriptorSetLayout = resourceLayout->descriptorSetLayouts[1];

        commandBuffer->computeReadWriteDescriptorSet = VULKAN_INTERNAL_FetchDescriptorSet(
            renderer,
            commandBuffer,
            descriptorSetLayout);

        for (Uint32 i = 0; i < resourceLayout->numReadWriteStorageTextures; i += 1) {
            VkWriteDescriptorSet *currentWriteDescriptorSet = &writeDescriptorSets[writeCount];

            currentWriteDescriptorSet->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            currentWriteDescriptorSet->pNext = NULL;
            currentWriteDescriptorSet->descriptorCount = 1;
            currentWriteDescriptorSet->descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            currentWriteDescriptorSet->dstArrayElement = 0;
            currentWriteDescriptorSet->dstBinding = i;
            currentWriteDescriptorSet->dstSet = commandBuffer->computeReadWriteDescriptorSet;
            currentWriteDescriptorSet->pTexelBufferView = NULL;
            currentWriteDescriptorSet->pBufferInfo = NULL;

            imageInfos[imageInfoCount].sampler = VK_NULL_HANDLE;
            imageInfos[imageInfoCount].imageView = commandBuffer->readWriteComputeStorageTextureViewBindings[i];
            imageInfos[imageInfoCount].imageLayout = VK_IMAGE_LAYOUT_GENERAL;

            currentWriteDescriptorSet->pImageInfo = &imageInfos[imageInfoCount];

            writeCount += 1;
            imageInfoCount += 1;
        }

        for (Uint32 i = 0; i < resourceLayout->numReadWriteStorageBuffers; i += 1) {
            VkWriteDescriptorSet *currentWriteDescriptorSet = &writeDescriptorSets[writeCount];

            currentWriteDescriptorSet->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            currentWriteDescriptorSet->pNext = NULL;
            currentWriteDescriptorSet->descriptorCount = 1;
            currentWriteDescriptorSet->descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            currentWriteDescriptorSet->dstArrayElement = 0;
            currentWriteDescriptorSet->dstBinding = resourceLayout->numReadWriteStorageTextures + i;
            currentWriteDescriptorSet->dstSet = commandBuffer->computeReadWriteDescriptorSet;
            currentWriteDescriptorSet->pTexelBufferView = NULL;
            currentWriteDescriptorSet->pImageInfo = NULL;

            bufferInfos[bufferInfoCount].buffer = commandBuffer->readWriteComputeStorageBufferBindings[i];
            bufferInfos[bufferInfoCount].offset = 0;
            bufferInfos[bufferInfoCount].range = VK_WHOLE_SIZE;

            currentWriteDescriptorSet->pBufferInfo = &bufferInfos[bufferInfoCount];

            writeCount += 1;
            bufferInfoCount += 1;
        }

        commandBuffer->needNewComputeReadWriteDescriptorSet = false;
    }

    if (commandBuffer->needNewComputeUniformDescriptorSet) {
        descriptorSetLayout = resourceLayout->descriptorSetLayouts[2];

        commandBuffer->computeUniformDescriptorSet = VULKAN_INTERNAL_FetchDescriptorSet(
            renderer,
            commandBuffer,
            descriptorSetLayout);


        for (Uint32 i = 0; i < resourceLayout->numUniformBuffers; i += 1) {
            VkWriteDescriptorSet *currentWriteDescriptorSet = &writeDescriptorSets[writeCount];

            currentWriteDescriptorSet->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            currentWriteDescriptorSet->pNext = NULL;
            currentWriteDescriptorSet->descriptorCount = 1;
            currentWriteDescriptorSet->descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
            currentWriteDescriptorSet->dstArrayElement = 0;
            currentWriteDescriptorSet->dstBinding = i;
            currentWriteDescriptorSet->dstSet = commandBuffer->computeUniformDescriptorSet;
            currentWriteDescriptorSet->pTexelBufferView = NULL;
            currentWriteDescriptorSet->pImageInfo = NULL;

            bufferInfos[bufferInfoCount].buffer = commandBuffer->computeUniformBuffers[i]->buffer->buffer;
            bufferInfos[bufferInfoCount].offset = 0;
            bufferInfos[bufferInfoCount].range = MAX_UBO_SECTION_SIZE;

            currentWriteDescriptorSet->pBufferInfo = &bufferInfos[bufferInfoCount];

            writeCount += 1;
            bufferInfoCount += 1;
        }

        commandBuffer->needNewComputeUniformDescriptorSet = false;
    }

    if (dirtySets[2]) {
        for (Uint32 i = 0; i < resourceLayout->numUniformBuffers; i += 1) {
            dynamicOffsets[i] = commandBuffer->computeUniformBuffers[i]->drawOffset;
            dynamicOffsetCount += 1;
        }
    }

    if (writeCount > 0) {
        renderer->vkUpdateDescriptorSets(
            renderer->logicalDevice,
            writeCount,
            writeDescriptorSets,
            0,
            NULL);
    }

    if (dirtySets[0] || dirtySets[1] || dirtySets[2]) {
        VkDescriptorSet sets[3];
        sets[0] = commandBuffer->computeReadOnlyDescriptorSet;
        sets[1] = commandBuffer->computeReadWriteDescriptorSet;
        sets[2] = commandBuffer->computeUniformDescriptorSet;

        if (commandBuffer->activeComputeResourceTableLayout != resourceLayout->pipelineLayout) {
            commandBuffer->activeComputeResourceTable = NULL;
            commandBuffer->activeComputeResourceTableLayout = VK_NULL_HANDLE;
        }

        Uint32 firstSet = 0;
        while (firstSet < 3) {
            while (firstSet < 3 && !dirtySets[firstSet]) {
                firstSet += 1;
            }
            if (firstSet >= 3) {
                break;
            }
            Uint32 endSet = firstSet + 1;
            while (endSet < 3 && dirtySets[endSet]) {
                endSet += 1;
            }
            const bool includesUniforms = (firstSet <= 2 && endSet > 2);
            renderer->vkCmdBindDescriptorSets(
                commandBuffer->commandBuffer,
                VK_PIPELINE_BIND_POINT_COMPUTE,
                resourceLayout->pipelineLayout,
                firstSet,
                endSet - firstSet,
                &sets[firstSet],
                includesUniforms ? dynamicOffsetCount : 0,
                (includesUniforms && dynamicOffsetCount > 0) ? dynamicOffsets : NULL);
            firstSet = endSet;
        }
    }

    commandBuffer->needNewComputeUniformOffsets = false;

    if (resourceLayout->usesResourceTable &&
        commandBuffer->boundComputeResourceTable != NULL &&
        commandBuffer->needBindComputeResourceTable) {
        VULKAN_INTERNAL_TrackResourceTable(commandBuffer, commandBuffer->boundComputeResourceTable);
        renderer->vkCmdBindDescriptorSets(
            commandBuffer->commandBuffer,
            VK_PIPELINE_BIND_POINT_COMPUTE,
            resourceLayout->pipelineLayout,
            4,
            1,
            &commandBuffer->boundComputeResourceTable->descriptorSet,
            0,
            NULL);
        commandBuffer->activeComputeResourceTable = commandBuffer->boundComputeResourceTable;
        commandBuffer->activeComputeResourceTableLayout = resourceLayout->pipelineLayout;
        commandBuffer->needBindComputeResourceTable = false;
    }
}

static void VULKAN_DispatchCompute(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 groupcountX,
    Uint32 groupcountY,
    Uint32 groupcountZ)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;

    VULKAN_INTERNAL_BindComputeDescriptorSets(renderer, vulkanCommandBuffer);

    renderer->vkCmdDispatch(
        vulkanCommandBuffer->commandBuffer,
        groupcountX,
        groupcountY,
        groupcountZ);
}

static void VULKAN_DispatchComputeIndirect(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUBuffer *buffer,
    Uint32 offset)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;
    VulkanBuffer *vulkanBuffer = ((VulkanBufferContainer *)buffer)->activeBuffer;

    VULKAN_INTERNAL_BindComputeDescriptorSets(renderer, vulkanCommandBuffer);

    renderer->vkCmdDispatchIndirect(
        vulkanCommandBuffer->commandBuffer,
        vulkanBuffer->buffer,
        offset);

    VULKAN_INTERNAL_TrackBuffer(vulkanCommandBuffer, vulkanBuffer);
}

static void VULKAN_EndComputePass(
    SDL_GPUCommandBuffer *commandBuffer)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    Uint32 i;

    VulkanImageBarrierBatch barrierBatch;
    SDL_zero(barrierBatch);

    VULKAN_INTERNAL_EndBufferTimestamps(vulkanCommandBuffer);

    for (i = 0; i < vulkanCommandBuffer->readWriteComputeStorageTextureSubresourceCount; i += 1) {
        VulkanTextureSubresource *subresource = vulkanCommandBuffer->readWriteComputeStorageTextureSubresources[i];
        const Uint32 layerCount = vulkanCommandBuffer->readWriteComputeStorageTextureLayerCounts[i] > 0
            ? vulkanCommandBuffer->readWriteComputeStorageTextureLayerCounts[i]
            : 1u;
        VULKAN_INTERNAL_QueueTextureLayerRangeMemoryBarrier(
            vulkanCommandBuffer->renderer,
            vulkanCommandBuffer,
            &barrierBatch,
            VULKAN_TEXTURE_USAGE_MODE_COMPUTE_STORAGE_READ_WRITE,
            VULKAN_INTERNAL_DefaultTextureUsageMode(subresource->parent),
            subresource->parent,
            subresource->level,
            subresource->layer,
            layerCount);
        vulkanCommandBuffer->readWriteComputeStorageTextureSubresources[i] = NULL;
        vulkanCommandBuffer->readWriteComputeStorageTextureLayerCounts[i] = 0;
    }
    vulkanCommandBuffer->readWriteComputeStorageTextureSubresourceCount = 0;
    VULKAN_INTERNAL_FlushImageBarrierBatch(vulkanCommandBuffer->renderer, vulkanCommandBuffer, &barrierBatch);

    for (i = 0; i < MAX_STORAGE_WRITE_BUFFERS; i += 1) {
        if (vulkanCommandBuffer->readWriteComputeStorageBuffers[i] != NULL) {
            VULKAN_INTERNAL_BufferTransitionToDefaultUsage(
                vulkanCommandBuffer->renderer,
                vulkanCommandBuffer,
                VULKAN_BUFFER_USAGE_MODE_COMPUTE_STORAGE_READ_WRITE,
                vulkanCommandBuffer->readWriteComputeStorageBuffers[i]);

            vulkanCommandBuffer->readWriteComputeStorageBuffers[i] = NULL;
        }
    }

    for (i = 0; i < MAX_STORAGE_TEXTURES_PER_STAGE; i += 1) {
        if (vulkanCommandBuffer->readOnlyComputeStorageTextures[i] != NULL) {
            VULKAN_INTERNAL_TextureTransitionToDefaultUsage(
                vulkanCommandBuffer->renderer,
                vulkanCommandBuffer,
                VULKAN_TEXTURE_USAGE_MODE_COMPUTE_STORAGE_READ,
                vulkanCommandBuffer->readOnlyComputeStorageTextures[i]);

            vulkanCommandBuffer->readOnlyComputeStorageTextures[i] = NULL;
        }
    }

    VULKAN_INTERNAL_EndPassTimestamps(vulkanCommandBuffer->renderer, vulkanCommandBuffer);

    for (i = 0; i < MAX_STORAGE_BUFFERS_PER_STAGE; i += 1) {
        if (vulkanCommandBuffer->readOnlyComputeStorageBuffers[i] != NULL) {
            VULKAN_INTERNAL_BufferTransitionToDefaultUsage(
                vulkanCommandBuffer->renderer,
                vulkanCommandBuffer,
                VULKAN_BUFFER_USAGE_MODE_COMPUTE_STORAGE_READ,
                vulkanCommandBuffer->readOnlyComputeStorageBuffers[i]);

            vulkanCommandBuffer->readOnlyComputeStorageBuffers[i] = NULL;
        }
    }

    // we don't need a barrier for sampler resources because sampler state is always the default if sampler bit is set
    SDL_zeroa(vulkanCommandBuffer->computeSamplerTextureViewBindings);
    SDL_zeroa(vulkanCommandBuffer->computeSamplerBindings);

    SDL_zeroa(vulkanCommandBuffer->readWriteComputeStorageTextureViewBindings);
    SDL_zeroa(vulkanCommandBuffer->readWriteComputeStorageBufferBindings);

    vulkanCommandBuffer->currentComputePipeline = NULL;
    vulkanCommandBuffer->boundComputeResourceTable = NULL;
    vulkanCommandBuffer->activeComputeResourceTable = NULL;
    vulkanCommandBuffer->activeComputeResourceTableLayout = VK_NULL_HANDLE;
    vulkanCommandBuffer->needBindComputeResourceTable = false;

    vulkanCommandBuffer->computeReadOnlyDescriptorSet = VK_NULL_HANDLE;
    vulkanCommandBuffer->computeReadWriteDescriptorSet = VK_NULL_HANDLE;
    vulkanCommandBuffer->computeUniformDescriptorSet = VK_NULL_HANDLE;
}

static void *VULKAN_MapTransferBuffer(
    SDL_GPURenderer *driverData,
    SDL_GPUTransferBuffer *transferBuffer,
    bool cycle)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    VulkanBufferContainer *transferBufferContainer = (VulkanBufferContainer *)transferBuffer;

    if (
        cycle &&
        SDL_GetAtomicInt(&transferBufferContainer->activeBuffer->referenceCount) > 0) {
        VULKAN_INTERNAL_CycleActiveBuffer(
            renderer,
            transferBufferContainer);
    }

    Uint8 *bufferPointer =
        transferBufferContainer->activeBuffer->usedRegion->allocation->mapPointer +
        transferBufferContainer->activeBuffer->usedRegion->resourceOffset;

    return bufferPointer;
}

static void VULKAN_UnmapTransferBuffer(
    SDL_GPURenderer *driverData,
    SDL_GPUTransferBuffer *transferBuffer)
{
    // no-op because transfer buffers are persistently mapped
    (void)driverData;
    (void)transferBuffer;
}

static void VULKAN_BeginCopyPass(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_GPUCopyPassInfo *copyPassInfo)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VULKAN_INTERNAL_BeginPassTimestamps(vulkanCommandBuffer->renderer, vulkanCommandBuffer);
    VULKAN_INTERNAL_BeginBufferTimestamps(vulkanCommandBuffer, copyPassInfo->timestamp_info);
}

static void VULKAN_UploadToTexture(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_GPUTextureTransferInfo *source,
    const SDL_GPUTextureRegion *destination,
    bool cycle)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;
    VulkanBufferContainer *transferBufferContainer = (VulkanBufferContainer *)source->transfer_buffer;
    VulkanTextureContainer *vulkanTextureContainer = (VulkanTextureContainer *)destination->texture;
    VulkanTextureSubresource *vulkanTextureSubresource;
    VkBufferImageCopy imageCopy;

    // Note that the transfer buffer does not need a barrier, as it is synced by the client
    vulkanTextureSubresource = VULKAN_INTERNAL_PrepareTextureSubresourceForWrite(
        renderer,
        vulkanCommandBuffer,
        vulkanTextureContainer,
        destination->layer,
        destination->mip_level,
        cycle,
        VULKAN_TEXTURE_USAGE_MODE_COPY_DESTINATION);

    imageCopy.imageExtent.width = destination->w;
    imageCopy.imageExtent.height = destination->h;
    imageCopy.imageExtent.depth = destination->d;
    imageCopy.imageOffset.x = destination->x;
    imageCopy.imageOffset.y = destination->y;
    imageCopy.imageOffset.z = destination->z;
    imageCopy.imageSubresource.aspectMask = vulkanTextureSubresource->parent->aspectFlags;
    imageCopy.imageSubresource.baseArrayLayer = destination->layer;
    imageCopy.imageSubresource.layerCount = 1;
    imageCopy.imageSubresource.mipLevel = destination->mip_level;
    imageCopy.bufferOffset = source->offset;
    imageCopy.bufferRowLength = source->pixels_per_row;
    imageCopy.bufferImageHeight = source->rows_per_layer;

    renderer->vkCmdCopyBufferToImage(
        vulkanCommandBuffer->commandBuffer,
        transferBufferContainer->activeBuffer->buffer,
        vulkanTextureSubresource->parent->image,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        1,
        &imageCopy);

    VULKAN_INTERNAL_TextureSubresourceTransitionToDefaultUsage(
        renderer,
        vulkanCommandBuffer,
        VULKAN_TEXTURE_USAGE_MODE_COPY_DESTINATION,
        vulkanTextureSubresource);

    VULKAN_INTERNAL_TrackBuffer(vulkanCommandBuffer, transferBufferContainer->activeBuffer);
    VULKAN_INTERNAL_TrackTexture(vulkanCommandBuffer, vulkanTextureSubresource->parent);
    VULKAN_INTERNAL_TrackTextureMemory(vulkanCommandBuffer, vulkanTextureSubresource->parent);
}

static void VULKAN_UploadToBuffer(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_GPUTransferBufferLocation *source,
    const SDL_GPUBufferRegion *destination,
    bool cycle)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;
    VulkanBufferContainer *transferBufferContainer = (VulkanBufferContainer *)source->transfer_buffer;
    VulkanBufferContainer *bufferContainer = (VulkanBufferContainer *)destination->buffer;
    VkBufferCopy bufferCopy;

    // Note that the transfer buffer does not need a barrier, as it is synced by the client
    VulkanBuffer *vulkanBuffer = VULKAN_INTERNAL_PrepareBufferForWrite(
        renderer,
        vulkanCommandBuffer,
        bufferContainer,
        cycle,
        VULKAN_BUFFER_USAGE_MODE_COPY_DESTINATION);


    bufferCopy.srcOffset = source->offset;
    bufferCopy.dstOffset = destination->offset;
    bufferCopy.size = destination->size;

    renderer->vkCmdCopyBuffer(
        vulkanCommandBuffer->commandBuffer,
        transferBufferContainer->activeBuffer->buffer,
        vulkanBuffer->buffer,
        1,
        &bufferCopy);

    VULKAN_INTERNAL_BufferTransitionToDefaultUsage(
        renderer,
        vulkanCommandBuffer,
        VULKAN_BUFFER_USAGE_MODE_COPY_DESTINATION,
        vulkanBuffer);

    VULKAN_INTERNAL_TrackBuffer(vulkanCommandBuffer, transferBufferContainer->activeBuffer);
    VULKAN_INTERNAL_TrackBuffer(vulkanCommandBuffer, vulkanBuffer);
    VULKAN_INTERNAL_TrackBufferMemory(vulkanCommandBuffer, vulkanBuffer);
}

// Readback

static void VULKAN_DownloadFromTexture(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_GPUTextureRegion *source,
    const SDL_GPUTextureTransferInfo *destination)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;
    VulkanTextureContainer *textureContainer = (VulkanTextureContainer *)source->texture;
    VulkanTextureSubresource *vulkanTextureSubresource;
    VulkanBufferContainer *transferBufferContainer = (VulkanBufferContainer *)destination->transfer_buffer;
    VkBufferImageCopy imageCopy;

    vulkanTextureSubresource = VULKAN_INTERNAL_FetchTextureSubresource(
        textureContainer,
        source->layer,
        source->mip_level);

    // Note that the transfer buffer does not need a barrier, as it is synced by the client

    VULKAN_INTERNAL_TextureSubresourceTransitionFromDefaultUsage(
        renderer,
        vulkanCommandBuffer,
        VULKAN_TEXTURE_USAGE_MODE_COPY_SOURCE,
        vulkanTextureSubresource);

    imageCopy.imageExtent.width = source->w;
    imageCopy.imageExtent.height = source->h;
    imageCopy.imageExtent.depth = source->d;
    imageCopy.imageOffset.x = source->x;
    imageCopy.imageOffset.y = source->y;
    imageCopy.imageOffset.z = source->z;
    imageCopy.imageSubresource.aspectMask = vulkanTextureSubresource->parent->aspectFlags;
    imageCopy.imageSubresource.baseArrayLayer = source->layer;
    imageCopy.imageSubresource.layerCount = 1;
    imageCopy.imageSubresource.mipLevel = source->mip_level;
    imageCopy.bufferOffset = destination->offset;
    imageCopy.bufferRowLength = destination->pixels_per_row;
    imageCopy.bufferImageHeight = destination->rows_per_layer;

    renderer->vkCmdCopyImageToBuffer(
        vulkanCommandBuffer->commandBuffer,
        vulkanTextureSubresource->parent->image,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        transferBufferContainer->activeBuffer->buffer,
        1,
        &imageCopy);

    VULKAN_INTERNAL_TextureSubresourceTransitionToDefaultUsage(
        renderer,
        vulkanCommandBuffer,
        VULKAN_TEXTURE_USAGE_MODE_COPY_SOURCE,
        vulkanTextureSubresource);

    VULKAN_INTERNAL_TrackBuffer(vulkanCommandBuffer, transferBufferContainer->activeBuffer);
    VULKAN_INTERNAL_TrackTexture(vulkanCommandBuffer, vulkanTextureSubresource->parent);
    VULKAN_INTERNAL_TrackTextureMemory(vulkanCommandBuffer, vulkanTextureSubresource->parent);
}

static void VULKAN_DownloadFromBuffer(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_GPUBufferRegion *source,
    const SDL_GPUTransferBufferLocation *destination)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;
    VulkanBufferContainer *bufferContainer = (VulkanBufferContainer *)source->buffer;
    VulkanBufferContainer *transferBufferContainer = (VulkanBufferContainer *)destination->transfer_buffer;
    VkBufferCopy bufferCopy;

    // Note that transfer buffer does not need a barrier, as it is synced by the client
    VULKAN_INTERNAL_BufferTransitionFromDefaultUsage(
        renderer,
        vulkanCommandBuffer,
        VULKAN_BUFFER_USAGE_MODE_COPY_SOURCE,
        bufferContainer->activeBuffer);

    bufferCopy.srcOffset = source->offset;
    bufferCopy.dstOffset = destination->offset;
    bufferCopy.size = source->size;

    renderer->vkCmdCopyBuffer(
        vulkanCommandBuffer->commandBuffer,
        bufferContainer->activeBuffer->buffer,
        transferBufferContainer->activeBuffer->buffer,
        1,
        &bufferCopy);

    VULKAN_INTERNAL_BufferTransitionToDefaultUsage(
        renderer,
        vulkanCommandBuffer,
        VULKAN_BUFFER_USAGE_MODE_COPY_SOURCE,
        bufferContainer->activeBuffer);

    VULKAN_INTERNAL_TrackBuffer(vulkanCommandBuffer, transferBufferContainer->activeBuffer);
    VULKAN_INTERNAL_TrackBuffer(vulkanCommandBuffer, bufferContainer->activeBuffer);
    VULKAN_INTERNAL_TrackBufferMemory(vulkanCommandBuffer, bufferContainer->activeBuffer);
}

static void VULKAN_CopyTextureToTexture(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_GPUTextureLocation *source,
    const SDL_GPUTextureLocation *destination,
    Uint32 w,
    Uint32 h,
    Uint32 d,
    bool cycle)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;
    VulkanTextureSubresource *srcSubresource;
    VulkanTextureSubresource *dstSubresource;
    VkImageCopy imageCopy;

    srcSubresource = VULKAN_INTERNAL_FetchTextureSubresource(
        (VulkanTextureContainer *)source->texture,
        source->layer,
        source->mip_level);

    dstSubresource = VULKAN_INTERNAL_PrepareTextureSubresourceForWrite(
        renderer,
        vulkanCommandBuffer,
        (VulkanTextureContainer *)destination->texture,
        destination->layer,
        destination->mip_level,
        cycle,
        VULKAN_TEXTURE_USAGE_MODE_COPY_DESTINATION);

    VULKAN_INTERNAL_TextureSubresourceTransitionFromDefaultUsage(
        renderer,
        vulkanCommandBuffer,
        VULKAN_TEXTURE_USAGE_MODE_COPY_SOURCE,
        srcSubresource);

    imageCopy.srcOffset.x = source->x;
    imageCopy.srcOffset.y = source->y;
    imageCopy.srcOffset.z = source->z;
    imageCopy.srcSubresource.aspectMask = srcSubresource->parent->aspectFlags;
    imageCopy.srcSubresource.baseArrayLayer = source->layer;
    imageCopy.srcSubresource.layerCount = 1;
    imageCopy.srcSubresource.mipLevel = source->mip_level;
    imageCopy.dstOffset.x = destination->x;
    imageCopy.dstOffset.y = destination->y;
    imageCopy.dstOffset.z = destination->z;
    imageCopy.dstSubresource.aspectMask = dstSubresource->parent->aspectFlags;
    imageCopy.dstSubresource.baseArrayLayer = destination->layer;
    imageCopy.dstSubresource.layerCount = 1;
    imageCopy.dstSubresource.mipLevel = destination->mip_level;
    imageCopy.extent.width = w;
    imageCopy.extent.height = h;
    imageCopy.extent.depth = d;

    renderer->vkCmdCopyImage(
        vulkanCommandBuffer->commandBuffer,
        srcSubresource->parent->image,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        dstSubresource->parent->image,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        1,
        &imageCopy);

    VULKAN_INTERNAL_TextureSubresourceTransitionToDefaultUsage(
        renderer,
        vulkanCommandBuffer,
        VULKAN_TEXTURE_USAGE_MODE_COPY_SOURCE,
        srcSubresource);

    VULKAN_INTERNAL_TextureSubresourceTransitionToDefaultUsage(
        renderer,
        vulkanCommandBuffer,
        VULKAN_TEXTURE_USAGE_MODE_COPY_DESTINATION,
        dstSubresource);

    VULKAN_INTERNAL_TrackTexture(vulkanCommandBuffer, srcSubresource->parent);
    VULKAN_INTERNAL_TrackTexture(vulkanCommandBuffer, dstSubresource->parent);
    VULKAN_INTERNAL_TrackTextureMemory(vulkanCommandBuffer, srcSubresource->parent);
    VULKAN_INTERNAL_TrackTextureMemory(vulkanCommandBuffer, dstSubresource->parent);
}

static void VULKAN_CopyTextureToBuffer(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_GPUTextureRegion *source,
    const SDL_GPUTextureCopyInfo *destination,
    bool cycle)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;
    VulkanTextureSubresource *srcSubresource;
    VulkanBufferContainer *dstContainer = (VulkanBufferContainer *)destination->buffer;
    VkBufferImageCopy copyDetails;

    srcSubresource = VULKAN_INTERNAL_FetchTextureSubresource(
        (VulkanTextureContainer *)source->texture,
        source->layer,
        source->mip_level);

    VulkanBuffer *dstBuffer = VULKAN_INTERNAL_PrepareBufferForWrite(
        renderer,
        vulkanCommandBuffer,
        dstContainer,
        cycle,
        VULKAN_BUFFER_USAGE_MODE_COPY_DESTINATION);

    VULKAN_INTERNAL_TextureTransitionFromDefaultUsage(
        renderer,
        vulkanCommandBuffer,
        VULKAN_TEXTURE_USAGE_MODE_COPY_SOURCE,
        srcSubresource->parent);

    copyDetails.imageOffset.x = source->x;
    copyDetails.imageOffset.y = source->y;
    copyDetails.imageOffset.z = source->z;
    copyDetails.imageExtent.width = source->w;
    copyDetails.imageExtent.height = source->h;
    copyDetails.imageExtent.depth = source->d;
    copyDetails.imageSubresource.aspectMask = srcSubresource->parent->aspectFlags;
    copyDetails.imageSubresource.baseArrayLayer = source->layer;
    copyDetails.imageSubresource.layerCount = 1;
    copyDetails.imageSubresource.mipLevel = source->mip_level;
    copyDetails.bufferOffset = destination->offset;
    copyDetails.bufferRowLength = destination->pixels_per_row;
    copyDetails.bufferImageHeight = destination->rows_per_layer;

    renderer->vkCmdCopyImageToBuffer(
        vulkanCommandBuffer->commandBuffer,
        srcSubresource->parent->image,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        dstBuffer->buffer,
        1,
        &copyDetails);

    VULKAN_INTERNAL_TextureSubresourceTransitionToDefaultUsage(
        renderer,
        vulkanCommandBuffer,
        VULKAN_TEXTURE_USAGE_MODE_COPY_SOURCE,
        srcSubresource);

    VULKAN_INTERNAL_TrackTexture(vulkanCommandBuffer, srcSubresource->parent);
    VULKAN_INTERNAL_TrackBuffer(vulkanCommandBuffer, dstBuffer);
    VULKAN_INTERNAL_TrackTextureMemory(vulkanCommandBuffer, srcSubresource->parent);
    VULKAN_INTERNAL_TrackBufferMemory(vulkanCommandBuffer, dstBuffer);
}

static void VULKAN_CopyBufferToBuffer(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_GPUBufferLocation *source,
    const SDL_GPUBufferLocation *destination,
    Uint32 size,
    bool cycle)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;
    VulkanBufferContainer *srcContainer = (VulkanBufferContainer *)source->buffer;
    VulkanBufferContainer *dstContainer = (VulkanBufferContainer *)destination->buffer;
    VkBufferCopy bufferCopy;

    VulkanBuffer *dstBuffer = VULKAN_INTERNAL_PrepareBufferForWrite(
        renderer,
        vulkanCommandBuffer,
        dstContainer,
        cycle,
        VULKAN_BUFFER_USAGE_MODE_COPY_DESTINATION);

    VULKAN_INTERNAL_BufferTransitionFromDefaultUsage(
        renderer,
        vulkanCommandBuffer,
        VULKAN_BUFFER_USAGE_MODE_COPY_SOURCE,
        srcContainer->activeBuffer);

    bufferCopy.srcOffset = source->offset;
    bufferCopy.dstOffset = destination->offset;
    bufferCopy.size = size;

    renderer->vkCmdCopyBuffer(
        vulkanCommandBuffer->commandBuffer,
        srcContainer->activeBuffer->buffer,
        dstBuffer->buffer,
        1,
        &bufferCopy);

    VULKAN_INTERNAL_BufferTransitionToDefaultUsage(
        renderer,
        vulkanCommandBuffer,
        VULKAN_BUFFER_USAGE_MODE_COPY_SOURCE,
        srcContainer->activeBuffer);

    VULKAN_INTERNAL_BufferTransitionToDefaultUsage(
        renderer,
        vulkanCommandBuffer,
        VULKAN_BUFFER_USAGE_MODE_COPY_DESTINATION,
        dstBuffer);

    VULKAN_INTERNAL_TrackBuffer(vulkanCommandBuffer, srcContainer->activeBuffer);
    VULKAN_INTERNAL_TrackBuffer(vulkanCommandBuffer, dstBuffer);
    VULKAN_INTERNAL_TrackBufferMemory(vulkanCommandBuffer, srcContainer->activeBuffer);
    VULKAN_INTERNAL_TrackBufferMemory(vulkanCommandBuffer, dstBuffer);
}

static void VULKAN_CopyBufferToTexture(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_GPUTextureCopyInfo *source,
    const SDL_GPUTextureRegion *destination,
    bool cycle)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;
    VulkanTextureSubresource *dstSubresource;
    VkBufferImageCopy copyDetails;

    VulkanBuffer *srcBuffer = ((VulkanBufferContainer *)source->buffer)->activeBuffer;

    VULKAN_INTERNAL_BufferTransitionFromDefaultUsage(
        renderer,
        vulkanCommandBuffer,
        VULKAN_BUFFER_USAGE_MODE_COPY_SOURCE,
        srcBuffer);

    dstSubresource = VULKAN_INTERNAL_PrepareTextureSubresourceForWrite(
        renderer,
        vulkanCommandBuffer,
        (VulkanTextureContainer *)destination->texture,
        destination->layer,
        destination->mip_level,
        cycle,
        VULKAN_TEXTURE_USAGE_MODE_COPY_DESTINATION);

    copyDetails.imageExtent.width = destination->w;
    copyDetails.imageExtent.height = destination->h;
    copyDetails.imageExtent.depth = destination->d;
    copyDetails.imageOffset.x = destination->x;
    copyDetails.imageOffset.y = destination->y;
    copyDetails.imageOffset.z = destination->z;
    copyDetails.imageSubresource.aspectMask = dstSubresource->parent->aspectFlags;
    copyDetails.imageSubresource.baseArrayLayer = destination->layer;
    copyDetails.imageSubresource.layerCount = 1;
    copyDetails.imageSubresource.mipLevel = destination->mip_level;
    copyDetails.bufferOffset = source->offset;
    copyDetails.bufferRowLength = source->pixels_per_row;
    copyDetails.bufferImageHeight = source->rows_per_layer;

    renderer->vkCmdCopyBufferToImage(
        vulkanCommandBuffer->commandBuffer,
        srcBuffer->buffer,
        dstSubresource->parent->image,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        1,
        &copyDetails);

    VULKAN_INTERNAL_BufferTransitionToDefaultUsage(
        renderer,
        vulkanCommandBuffer,
        VULKAN_BUFFER_USAGE_MODE_COPY_SOURCE,
        srcBuffer);

    VULKAN_INTERNAL_TextureTransitionToDefaultUsage(
        renderer,
        vulkanCommandBuffer,
        VULKAN_TEXTURE_USAGE_MODE_COPY_DESTINATION,
        dstSubresource->parent);

    VULKAN_INTERNAL_TrackBuffer(vulkanCommandBuffer, srcBuffer);
    VULKAN_INTERNAL_TrackTexture(vulkanCommandBuffer, dstSubresource->parent);
    VULKAN_INTERNAL_TrackBufferMemory(vulkanCommandBuffer, srcBuffer);
    VULKAN_INTERNAL_TrackTextureMemory(vulkanCommandBuffer, dstSubresource->parent);
}

static void VULKAN_GenerateMipmaps(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUTexture *texture)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;
    VulkanTextureContainer *container = (VulkanTextureContainer *)texture;
    VulkanTextureSubresource *srcTextureSubresource;
    VulkanTextureSubresource *dstTextureSubresource;
    VkImageBlit blit;

    // Blit each slice sequentially. Barriers, barriers everywhere!
    for (Uint32 layerOrDepthIndex = 0; layerOrDepthIndex < container->header.info.layer_count_or_depth; layerOrDepthIndex += 1) {
        for (Uint32 level = 1; level < container->header.info.num_levels; level += 1) {
            Uint32 layer = container->header.info.type == SDL_GPU_TEXTURETYPE_3D ? 0 : layerOrDepthIndex;
            Uint32 depth = container->header.info.type == SDL_GPU_TEXTURETYPE_3D ? layerOrDepthIndex : 0;

            Uint32 srcSubresourceIndex = VULKAN_INTERNAL_GetTextureSubresourceIndex(
                level - 1,
                layer,
                container->header.info.num_levels);
            Uint32 dstSubresourceIndex = VULKAN_INTERNAL_GetTextureSubresourceIndex(
                level,
                layer,
                container->header.info.num_levels);

            srcTextureSubresource = &container->activeTexture->subresources[srcSubresourceIndex];
            dstTextureSubresource = &container->activeTexture->subresources[dstSubresourceIndex];

            VULKAN_INTERNAL_TextureSubresourceTransitionFromDefaultUsage(
                renderer,
                vulkanCommandBuffer,
                VULKAN_TEXTURE_USAGE_MODE_COPY_SOURCE,
                srcTextureSubresource);

            VULKAN_INTERNAL_TextureSubresourceTransitionFromDefaultUsage(
                renderer,
                vulkanCommandBuffer,
                VULKAN_TEXTURE_USAGE_MODE_COPY_DESTINATION,
                dstTextureSubresource);

            blit.srcOffsets[0].x = 0;
            blit.srcOffsets[0].y = 0;
            blit.srcOffsets[0].z = depth;

            blit.srcOffsets[1].x = SDL_max(1u, container->header.info.width >> (level - 1));
            blit.srcOffsets[1].y = SDL_max(1u, container->header.info.height >> (level - 1));
            blit.srcOffsets[1].z = depth + 1;

            blit.dstOffsets[0].x = 0;
            blit.dstOffsets[0].y = 0;
            blit.dstOffsets[0].z = depth;

            blit.dstOffsets[1].x = SDL_max(1u, container->header.info.width >> level);
            blit.dstOffsets[1].y = SDL_max(1u, container->header.info.height >> level);
            blit.dstOffsets[1].z = depth + 1;

            blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            blit.srcSubresource.baseArrayLayer = layer;
            blit.srcSubresource.layerCount = 1;
            blit.srcSubresource.mipLevel = level - 1;

            blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            blit.dstSubresource.baseArrayLayer = layer;
            blit.dstSubresource.layerCount = 1;
            blit.dstSubresource.mipLevel = level;

            renderer->vkCmdBlitImage(
                vulkanCommandBuffer->commandBuffer,
                container->activeTexture->image,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                container->activeTexture->image,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                1,
                &blit,
                VK_FILTER_LINEAR);

            VULKAN_INTERNAL_TextureSubresourceTransitionToDefaultUsage(
                renderer,
                vulkanCommandBuffer,
                VULKAN_TEXTURE_USAGE_MODE_COPY_SOURCE,
                srcTextureSubresource);

            VULKAN_INTERNAL_TextureSubresourceTransitionToDefaultUsage(
                renderer,
                vulkanCommandBuffer,
                VULKAN_TEXTURE_USAGE_MODE_COPY_DESTINATION,
                dstTextureSubresource);

            VULKAN_INTERNAL_TrackTexture(vulkanCommandBuffer, srcTextureSubresource->parent);
            VULKAN_INTERNAL_TrackTexture(vulkanCommandBuffer, dstTextureSubresource->parent);
            VULKAN_INTERNAL_TrackTextureMemory(vulkanCommandBuffer, srcTextureSubresource->parent);
            VULKAN_INTERNAL_TrackTextureMemory(vulkanCommandBuffer, dstTextureSubresource->parent);

        }
    }
}

static void VULKAN_EndCopyPass(
    SDL_GPUCommandBuffer *commandBuffer)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VULKAN_INTERNAL_EndPassTimestamps(vulkanCommandBuffer->renderer, vulkanCommandBuffer);
    VULKAN_INTERNAL_EndBufferTimestamps(vulkanCommandBuffer);
}

static void VULKAN_Blit(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_GPUBlitInfo *info)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;
    TextureCommonHeader *srcHeader = (TextureCommonHeader *)info->source.texture;
    TextureCommonHeader *dstHeader = (TextureCommonHeader *)info->destination.texture;
    VkImageBlit region;
    Uint32 srcLayer = srcHeader->info.type == SDL_GPU_TEXTURETYPE_3D ? 0 : info->source.layer_or_depth_plane;
    Uint32 srcDepth = srcHeader->info.type == SDL_GPU_TEXTURETYPE_3D ? info->source.layer_or_depth_plane : 0;
    Uint32 dstLayer = dstHeader->info.type == SDL_GPU_TEXTURETYPE_3D ? 0 : info->destination.layer_or_depth_plane;
    Uint32 dstDepth = dstHeader->info.type == SDL_GPU_TEXTURETYPE_3D ? info->destination.layer_or_depth_plane : 0;
    int32_t swap;

    // Using BeginRenderPass to clear because vkCmdClearColorImage requires barriers anyway
    if (info->load_op == SDL_GPU_LOADOP_CLEAR) {
        SDL_GPUColorTargetInfo targetInfo;
        SDL_zero(targetInfo);
        targetInfo.texture = info->destination.texture;
        targetInfo.mip_level = info->destination.mip_level;
        targetInfo.layer_or_depth_plane = info->destination.layer_or_depth_plane;
        targetInfo.load_op = SDL_GPU_LOADOP_CLEAR;
        targetInfo.store_op = SDL_GPU_STOREOP_STORE;
        targetInfo.clear_color = info->clear_color;
        targetInfo.cycle = info->cycle;
        SDL_GPURenderPassInfo renderPassInfo;
        SDL_zero(renderPassInfo);
        renderPassInfo.color_target_infos = &targetInfo;
        renderPassInfo.num_color_targets = 1;
        if (!VULKAN_BeginRenderPass(commandBuffer, &renderPassInfo, NULL)) {
            return;
        }
        VULKAN_EndRenderPass(commandBuffer);
    }

    VulkanTextureSubresource *srcSubresource = VULKAN_INTERNAL_FetchTextureSubresource(
        (VulkanTextureContainer *)info->source.texture,
        srcLayer,
        info->source.mip_level);

    VulkanTextureSubresource *dstSubresource = VULKAN_INTERNAL_PrepareTextureSubresourceForWrite(
        renderer,
        vulkanCommandBuffer,
        (VulkanTextureContainer *)info->destination.texture,
        dstLayer,
        info->destination.mip_level,
        info->cycle,
        VULKAN_TEXTURE_USAGE_MODE_COPY_DESTINATION);

    VULKAN_INTERNAL_TextureSubresourceTransitionFromDefaultUsage(
        renderer,
        vulkanCommandBuffer,
        VULKAN_TEXTURE_USAGE_MODE_COPY_SOURCE,
        srcSubresource);

    region.srcSubresource.aspectMask = srcSubresource->parent->aspectFlags;
    region.srcSubresource.baseArrayLayer = srcSubresource->layer;
    region.srcSubresource.layerCount = 1;
    region.srcSubresource.mipLevel = srcSubresource->level;
    region.srcOffsets[0].x = info->source.x;
    region.srcOffsets[0].y = info->source.y;
    region.srcOffsets[0].z = srcDepth;
    region.srcOffsets[1].x = info->source.x + info->source.w;
    region.srcOffsets[1].y = info->source.y + info->source.h;
    region.srcOffsets[1].z = srcDepth + 1;

    if (info->flip_mode & SDL_FLIP_HORIZONTAL) {
        // flip the x positions
        swap = region.srcOffsets[0].x;
        region.srcOffsets[0].x = region.srcOffsets[1].x;
        region.srcOffsets[1].x = swap;
    }

    if (info->flip_mode & SDL_FLIP_VERTICAL) {
        // flip the y positions
        swap = region.srcOffsets[0].y;
        region.srcOffsets[0].y = region.srcOffsets[1].y;
        region.srcOffsets[1].y = swap;
    }

    region.dstSubresource.aspectMask = dstSubresource->parent->aspectFlags;
    region.dstSubresource.baseArrayLayer = dstSubresource->layer;
    region.dstSubresource.layerCount = 1;
    region.dstSubresource.mipLevel = dstSubresource->level;
    region.dstOffsets[0].x = info->destination.x;
    region.dstOffsets[0].y = info->destination.y;
    region.dstOffsets[0].z = dstDepth;
    region.dstOffsets[1].x = info->destination.x + info->destination.w;
    region.dstOffsets[1].y = info->destination.y + info->destination.h;
    region.dstOffsets[1].z = dstDepth + 1;

    renderer->vkCmdBlitImage(
        vulkanCommandBuffer->commandBuffer,
        srcSubresource->parent->image,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        dstSubresource->parent->image,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        1,
        &region,
        SDLToVK_Filter[info->filter]);

    VULKAN_INTERNAL_TextureSubresourceTransitionToDefaultUsage(
        renderer,
        vulkanCommandBuffer,
        VULKAN_TEXTURE_USAGE_MODE_COPY_SOURCE,
        srcSubresource);

    VULKAN_INTERNAL_TextureSubresourceTransitionToDefaultUsage(
        renderer,
        vulkanCommandBuffer,
        VULKAN_TEXTURE_USAGE_MODE_COPY_DESTINATION,
        dstSubresource);

    VULKAN_INTERNAL_TrackTexture(vulkanCommandBuffer, srcSubresource->parent);
    VULKAN_INTERNAL_TrackTexture(vulkanCommandBuffer, dstSubresource->parent);
    VULKAN_INTERNAL_TrackTextureMemory(vulkanCommandBuffer, srcSubresource->parent);
    VULKAN_INTERNAL_TrackTextureMemory(vulkanCommandBuffer, dstSubresource->parent);
}

static bool VULKAN_INTERNAL_AllocateCommandBuffer(
    VulkanRenderer *renderer,
    VulkanCommandPool *vulkanCommandPool)
{
    VkCommandBufferAllocateInfo allocateInfo;
    VkResult vulkanResult;
    VkCommandBuffer commandBufferHandle;
    VulkanCommandBuffer *commandBuffer;

    vulkanCommandPool->inactiveCommandBufferCapacity += 1;

    vulkanCommandPool->inactiveCommandBuffers = SDL_realloc(
        vulkanCommandPool->inactiveCommandBuffers,
        sizeof(VulkanCommandBuffer *) *
            vulkanCommandPool->inactiveCommandBufferCapacity);

    allocateInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocateInfo.pNext = NULL;
    allocateInfo.commandPool = vulkanCommandPool->commandPool;
    allocateInfo.commandBufferCount = 1;
    allocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;

    vulkanResult = renderer->vkAllocateCommandBuffers(
        renderer->logicalDevice,
        &allocateInfo,
        &commandBufferHandle);

    CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkAllocateCommandBuffers, false);

    commandBuffer = SDL_calloc(1, sizeof(VulkanCommandBuffer));
    commandBuffer->renderer = renderer;
    commandBuffer->commandPool = vulkanCommandPool;
    commandBuffer->commandBuffer = commandBufferHandle;

    commandBuffer->inFlightFence = VK_NULL_HANDLE;

    // Presentation tracking

    commandBuffer->presentDataCapacity = 1;
    commandBuffer->presentDataCount = 0;
    commandBuffer->presentDatas = SDL_malloc(
        commandBuffer->presentDataCapacity * sizeof(VulkanPresentData));

    commandBuffer->waitSemaphoreCapacity = 1;
    commandBuffer->waitSemaphoreCount = 0;
    commandBuffer->waitSemaphores = SDL_malloc(
        commandBuffer->waitSemaphoreCapacity * sizeof(VkSemaphore));

    commandBuffer->signalSemaphoreCapacity = 1;
    commandBuffer->signalSemaphoreCount = 0;
    commandBuffer->signalSemaphores = SDL_malloc(
        commandBuffer->signalSemaphoreCapacity * sizeof(VkSemaphore));

    // Resource bind tracking

    commandBuffer->needVertexBufferBind = false;
    commandBuffer->needNewVertexResourceDescriptorSet = true;
    commandBuffer->needNewVertexUniformDescriptorSet = true;
    commandBuffer->needNewVertexUniformOffsets = true;
    commandBuffer->needNewFragmentResourceDescriptorSet = true;
    commandBuffer->needNewFragmentUniformDescriptorSet = true;
    commandBuffer->needNewFragmentUniformOffsets = true;

    commandBuffer->needNewComputeReadWriteDescriptorSet = true;
    commandBuffer->needNewComputeReadOnlyDescriptorSet = true;
    commandBuffer->needNewComputeUniformDescriptorSet = true;
    commandBuffer->needNewComputeUniformOffsets = true;

    commandBuffer->vertexResourceDescriptorSet = VK_NULL_HANDLE;
    commandBuffer->vertexUniformDescriptorSet = VK_NULL_HANDLE;
    commandBuffer->fragmentResourceDescriptorSet = VK_NULL_HANDLE;
    commandBuffer->fragmentUniformDescriptorSet = VK_NULL_HANDLE;

    commandBuffer->computeReadOnlyDescriptorSet = VK_NULL_HANDLE;
    commandBuffer->computeReadWriteDescriptorSet = VK_NULL_HANDLE;
    commandBuffer->computeUniformDescriptorSet = VK_NULL_HANDLE;

    // Resource tracking

    commandBuffer->usedBufferCapacity = 4;
    commandBuffer->usedBufferCount = 0;
    commandBuffer->usedBuffers = SDL_malloc(
        commandBuffer->usedBufferCapacity * sizeof(VulkanBuffer *));

    commandBuffer->buffersUsedInPendingTransfersCapacity = 4;
    commandBuffer->buffersUsedInPendingTransfersCount = 0;
    commandBuffer->buffersUsedInPendingTransfers = SDL_malloc(
        commandBuffer->buffersUsedInPendingTransfersCapacity * sizeof(VulkanBuffer *));

    commandBuffer->usedTextureCapacity = 4;
    commandBuffer->usedTextureCount = 0;
    commandBuffer->usedTextures = SDL_malloc(
        commandBuffer->usedTextureCapacity * sizeof(VulkanTexture *));

    commandBuffer->texturesUsedInPendingTransfersCapacity = 4;
    commandBuffer->texturesUsedInPendingTransfersCount = 0;
    commandBuffer->texturesUsedInPendingTransfers = SDL_malloc(
        commandBuffer->texturesUsedInPendingTransfersCapacity * sizeof(VulkanTexture *));

    commandBuffer->usedSamplerCapacity = 4;
    commandBuffer->usedSamplerCount = 0;
    commandBuffer->usedSamplers = SDL_malloc(
        commandBuffer->usedSamplerCapacity * sizeof(VulkanSampler *));

    commandBuffer->usedTimestampQueryPoolCapacity = 0;
    commandBuffer->usedTimestampQueryPoolCount = 0;
    commandBuffer->usedTimestampQueryPools = NULL;

    commandBuffer->usedGraphicsPipelineCapacity = 4;
    commandBuffer->usedGraphicsPipelineCount = 0;
    commandBuffer->usedGraphicsPipelines = SDL_malloc(
        commandBuffer->usedGraphicsPipelineCapacity * sizeof(VulkanGraphicsPipeline *));

    commandBuffer->usedComputePipelineCapacity = 4;
    commandBuffer->usedComputePipelineCount = 0;
    commandBuffer->usedComputePipelines = SDL_malloc(
        commandBuffer->usedComputePipelineCapacity * sizeof(VulkanComputePipeline *));

    commandBuffer->usedFramebufferCapacity = 4;
    commandBuffer->usedFramebufferCount = 0;
    commandBuffer->usedFramebuffers = SDL_malloc(
        commandBuffer->usedFramebufferCapacity * sizeof(VulkanFramebuffer *));

    commandBuffer->usedUniformBufferCapacity = 4;
    commandBuffer->usedUniformBufferCount = 0;
    commandBuffer->usedUniformBuffers = SDL_malloc(
        commandBuffer->usedUniformBufferCapacity * sizeof(VulkanUniformBuffer *));

    commandBuffer->swapchainRequested = false;

    commandBuffer->occlusionQueryPool = VK_NULL_HANDLE;
    commandBuffer->timestampQueryPool = VK_NULL_HANDLE;

    VkQueryPoolCreateInfo vkQueryPoolCreateInfo;
    vkQueryPoolCreateInfo.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    vkQueryPoolCreateInfo.pNext = NULL;
    vkQueryPoolCreateInfo.flags = 0;
    vkQueryPoolCreateInfo.pipelineStatistics = 0;
    vkQueryPoolCreateInfo.queryCount = MAX_OCCLUSION_QUERIES_PER_PASS;
    vkQueryPoolCreateInfo.queryType = VK_QUERY_TYPE_OCCLUSION;

    VkResult result = renderer->vkCreateQueryPool(
        renderer->logicalDevice,
        &vkQueryPoolCreateInfo,
        NULL,
        &commandBuffer->occlusionQueryPool);

    if (result != VK_SUCCESS) {
        SDL_LogError(SDL_LOG_CATEGORY_GPU, "Failed to create occlusion query pool when allocating command buffer!");
        SDL_LogError(SDL_LOG_CATEGORY_GPU, "%s %s", "vkCreateQueryPool", VkErrorMessages(result));
    }

    if (renderer->supportsCommandBufferTiming) {
        vkQueryPoolCreateInfo.queryType = VK_QUERY_TYPE_TIMESTAMP;
        vkQueryPoolCreateInfo.queryCount = 2;

        result = renderer->vkCreateQueryPool(
            renderer->logicalDevice,
            &vkQueryPoolCreateInfo,
            NULL,
            &commandBuffer->timestampQueryPool);

        if (result != VK_SUCCESS) {
            SDL_LogError(SDL_LOG_CATEGORY_GPU, "%s %s", "vkCreateQueryPool", VkErrorMessages(result));
        }
    }

    // Pool it!

    vulkanCommandPool->inactiveCommandBuffers[vulkanCommandPool->inactiveCommandBufferCount] = commandBuffer;
    vulkanCommandPool->inactiveCommandBufferCount += 1;

    return true;
}

static VulkanCommandPool *VULKAN_INTERNAL_FetchCommandPool(
    VulkanRenderer *renderer,
    SDL_ThreadID threadID)
{
    VulkanCommandPool *vulkanCommandPool = NULL;
    VkCommandPoolCreateInfo commandPoolCreateInfo;
    VkResult vulkanResult;
    CommandPoolHashTableKey key;
    key.threadID = threadID;

    bool result = SDL_FindInHashTable(
        renderer->commandPoolHashTable,
        (const void *)&key,
        (const void **)&vulkanCommandPool);

    if (result) {
        return vulkanCommandPool;
    }

    vulkanCommandPool = (VulkanCommandPool *)SDL_malloc(sizeof(VulkanCommandPool));

    commandPoolCreateInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    commandPoolCreateInfo.pNext = NULL;
    commandPoolCreateInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    commandPoolCreateInfo.queueFamilyIndex = renderer->queueFamilyIndex;

    vulkanResult = renderer->vkCreateCommandPool(
        renderer->logicalDevice,
        &commandPoolCreateInfo,
        NULL,
        &vulkanCommandPool->commandPool);

    if (vulkanResult != VK_SUCCESS) {
        SDL_free(vulkanCommandPool);
        CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkCreateCommandPool, NULL);
        return NULL;
    }

    vulkanCommandPool->threadID = threadID;

    vulkanCommandPool->inactiveCommandBufferCapacity = 0;
    vulkanCommandPool->inactiveCommandBufferCount = 0;
    vulkanCommandPool->inactiveCommandBuffers = NULL;

    if (!VULKAN_INTERNAL_AllocateCommandBuffer(
        renderer,
        vulkanCommandPool)) {
        VULKAN_INTERNAL_DestroyCommandPool(renderer, vulkanCommandPool);
        return NULL;
    }

    CommandPoolHashTableKey *allocedKey = SDL_malloc(sizeof(CommandPoolHashTableKey));
    allocedKey->threadID = threadID;

    SDL_InsertIntoHashTable(
        renderer->commandPoolHashTable,
        (const void *)allocedKey,
        (const void *)vulkanCommandPool, true);

    return vulkanCommandPool;
}

static VulkanCommandBuffer *VULKAN_INTERNAL_GetInactiveCommandBufferFromPool(
    VulkanRenderer *renderer,
    SDL_ThreadID threadID)
{
    VulkanCommandPool *commandPool =
        VULKAN_INTERNAL_FetchCommandPool(renderer, threadID);
    VulkanCommandBuffer *commandBuffer;

    if (commandPool == NULL) {
        return NULL;
    }

    if (commandPool->inactiveCommandBufferCount == 0) {
        if (!VULKAN_INTERNAL_AllocateCommandBuffer(
            renderer,
            commandPool)) {
            return NULL;
        }
    }

    commandBuffer = commandPool->inactiveCommandBuffers[commandPool->inactiveCommandBufferCount - 1];
    commandPool->inactiveCommandBufferCount -= 1;

    return commandBuffer;
}

static SDL_GPUCommandBuffer *VULKAN_AcquireCommandBuffer(
    SDL_GPURenderer *driverData)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    VkResult result;
    Uint32 i;

    SDL_ThreadID threadID = SDL_GetCurrentThreadID();

    SDL_LockMutex(renderer->acquireCommandBufferLock);

    VulkanCommandBuffer *commandBuffer =
        VULKAN_INTERNAL_GetInactiveCommandBufferFromPool(renderer, threadID);

    if (commandBuffer == NULL) {
        SDL_UnlockMutex(renderer->acquireCommandBufferLock);
        return NULL;
    }

    DescriptorSetCache *descriptorSetCache =
        VULKAN_INTERNAL_AcquireDescriptorSetCache(renderer);

    SDL_UnlockMutex(renderer->acquireCommandBufferLock);

    commandBuffer->descriptorSetCache = descriptorSetCache;

    // Reset state

    commandBuffer->currentComputePipeline = NULL;
    commandBuffer->currentGraphicsPipeline = NULL;
    commandBuffer->foveationMap = NULL;
    commandBuffer->foveationOffsetCount = 0;
    commandBuffer->renderPassViewMask = 0;
    commandBuffer->renderPassLayerCount = 1;
    commandBuffer->activeViewportCount = 1;
    commandBuffer->renderPassStarted = false;
    commandBuffer->renderPassUsesRenderPass2 = false;
    commandBuffer->timingSlot = NULL;
    commandBuffer->timingEnabled = false;
    commandBuffer->pendingTimestampPool = NULL;
    commandBuffer->pendingTimestampBegin = SDL_GPU_TIMESTAMP_DONT_SAMPLE;
    commandBuffer->pendingTimestampEnd = SDL_GPU_TIMESTAMP_DONT_SAMPLE;
    commandBuffer->activePassTimestampPool = NULL;
    commandBuffer->activePassTimestampEnd = SDL_GPU_TIMESTAMP_DONT_SAMPLE;

    SDL_zeroa(commandBuffer->colorAttachmentSubresources);
    SDL_zeroa(commandBuffer->resolveAttachmentSubresources);
    commandBuffer->depthStencilAttachmentSubresource = NULL;
    commandBuffer->colorAttachmentSubresourceCount = 0;
    commandBuffer->resolveAttachmentSubresourceCount = 0;

    for (i = 0; i < MAX_UNIFORM_BUFFERS_PER_STAGE; i += 1) {
        commandBuffer->vertexUniformBuffers[i] = NULL;
        commandBuffer->fragmentUniformBuffers[i] = NULL;
        commandBuffer->computeUniformBuffers[i] = NULL;
    }

    commandBuffer->needVertexBufferBind = false;
    commandBuffer->needNewVertexResourceDescriptorSet = true;
    commandBuffer->needNewVertexUniformDescriptorSet = true;
    commandBuffer->needNewVertexUniformOffsets = true;
    commandBuffer->needNewFragmentResourceDescriptorSet = true;
    commandBuffer->needNewFragmentUniformDescriptorSet = true;
    commandBuffer->needNewFragmentUniformOffsets = true;

    commandBuffer->needNewComputeReadOnlyDescriptorSet = true;
    commandBuffer->needNewComputeUniformDescriptorSet = true;
    commandBuffer->needNewComputeUniformOffsets = true;

    commandBuffer->vertexResourceDescriptorSet = VK_NULL_HANDLE;
    commandBuffer->vertexUniformDescriptorSet = VK_NULL_HANDLE;
    commandBuffer->fragmentResourceDescriptorSet = VK_NULL_HANDLE;
    commandBuffer->fragmentUniformDescriptorSet = VK_NULL_HANDLE;

    commandBuffer->computeReadOnlyDescriptorSet = VK_NULL_HANDLE;
    commandBuffer->computeReadWriteDescriptorSet = VK_NULL_HANDLE;
    commandBuffer->computeUniformDescriptorSet = VK_NULL_HANDLE;

    SDL_zeroa(commandBuffer->vertexBuffers);
    SDL_zeroa(commandBuffer->vertexBufferOffsets);
    commandBuffer->vertexBufferCount = 0;

    SDL_zeroa(commandBuffer->vertexSamplerTextureViewBindings);
    SDL_zeroa(commandBuffer->vertexSamplerBindings);
    SDL_zeroa(commandBuffer->readWriteVertexStorageTextureViewBindings);
    SDL_zeroa(commandBuffer->readWriteVertexStorageBufferBindings);
    SDL_zeroa(commandBuffer->readOnlyVertexStorageTextureViewBindings);
    SDL_zeroa(commandBuffer->readOnlyVertexStorageBufferBindings);

    SDL_zeroa(commandBuffer->readWriteVertexStorageTextureSubresources);
    commandBuffer->readWriteVertexStorageTextureSubresourceCount = 0;
    SDL_zeroa(commandBuffer->readWriteVertexStorageBuffers);
    commandBuffer->readWriteVertexStorageBufferCount = 0;

    SDL_zeroa(commandBuffer->fragmentSamplerTextureViewBindings);
    SDL_zeroa(commandBuffer->fragmentSamplerBindings);
    SDL_zeroa(commandBuffer->readWriteFragmentStorageTextureViewBindings);
    SDL_zeroa(commandBuffer->readWriteFragmentStorageBufferBindings);
    SDL_zeroa(commandBuffer->readOnlyFragmentStorageTextureViewBindings);
    SDL_zeroa(commandBuffer->readOnlyFragmentStorageBufferBindings);

    SDL_zeroa(commandBuffer->readWriteFragmentStorageTextureSubresources);
    commandBuffer->readWriteFragmentStorageTextureSubresourceCount = 0;
    SDL_zeroa(commandBuffer->readWriteFragmentStorageBuffers);
    commandBuffer->readWriteFragmentStorageBufferCount = 0;

    SDL_zeroa(commandBuffer->readWriteComputeStorageTextureSubresources);
    SDL_zeroa(commandBuffer->readWriteComputeStorageTextureLayerCounts);
    commandBuffer->readWriteComputeStorageTextureSubresourceCount = 0;
    SDL_zeroa(commandBuffer->readWriteComputeStorageBuffers);
    SDL_zeroa(commandBuffer->computeSamplerTextureViewBindings);
    SDL_zeroa(commandBuffer->computeSamplerBindings);
    SDL_zeroa(commandBuffer->readOnlyComputeStorageTextureViewBindings);
    SDL_zeroa(commandBuffer->readOnlyComputeStorageBufferBindings);
    SDL_zeroa(commandBuffer->readOnlyComputeStorageTextures);
    SDL_zeroa(commandBuffer->readOnlyComputeStorageBuffers);

    commandBuffer->swapchainRequested = false;
    commandBuffer->isDefrag = 0;
    commandBuffer->boundRenderResourceTable = NULL;
    commandBuffer->boundComputeResourceTable = NULL;
    commandBuffer->activeRenderResourceTable = NULL;
    commandBuffer->activeRenderResourceTableLayout = VK_NULL_HANDLE;
    commandBuffer->activeComputeResourceTable = NULL;
    commandBuffer->activeComputeResourceTableLayout = VK_NULL_HANDLE;
    commandBuffer->needBindRenderResourceTable = false;
    commandBuffer->needBindComputeResourceTable = false;
    commandBuffer->asPassHasPendingWrite = false;
    commandBuffer->asPassScratchRangeCount = 0;
    commandBuffer->asPassWrittenBlasCount = 0;
    commandBuffer->asCompactionActivePoolIndex = 0;
    commandBuffer->asCompactionNextQueryIndex = 0;

    commandBuffer->occlusionBuffer = NULL;
    commandBuffer->occlusionQueryCount = 0;
    commandBuffer->timestampBuffer = NULL;

    /* Reset the command buffer here to avoid resets being called
     * from a separate thread than where the command buffer was acquired
     */
    result = renderer->vkResetCommandBuffer(
        commandBuffer->commandBuffer,
        VK_COMMAND_BUFFER_RESET_RELEASE_RESOURCES_BIT);

    CHECK_VULKAN_ERROR_AND_RETURN(result, vkResetCommandBuffer, NULL);

    if (!VULKAN_INTERNAL_BeginCommandBuffer(renderer, commandBuffer)) {
        return NULL;
    }

    SDL_LockMutex(renderer->acquireCommandBufferLock);
    renderer->nextCommandBufferSerial += 1;
    commandBuffer->commandBufferSerial = renderer->nextCommandBufferSerial;
    EXPAND_ARRAY_IF_NEEDED(
        renderer->activeCommandBuffers,
        VulkanCommandBuffer *,
        renderer->activeCommandBufferCount + 1,
        renderer->activeCommandBufferCapacity,
        renderer->activeCommandBufferCapacity ? renderer->activeCommandBufferCapacity * 2 : 16);
    renderer->activeCommandBuffers[renderer->activeCommandBufferCount] = commandBuffer;
    renderer->activeCommandBufferCount += 1;
    SDL_UnlockMutex(renderer->acquireCommandBufferLock);

    return (SDL_GPUCommandBuffer *)commandBuffer;
}

static bool VULKAN_QueryFence(
    SDL_GPURenderer *driverData,
    SDL_GPUFence *fence)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    VkResult result;

    result = renderer->vkGetFenceStatus(
        renderer->logicalDevice,
        ((VulkanFenceHandle *)fence)->fence);

    if (result == VK_SUCCESS) {
        return true;
    } else if (result == VK_NOT_READY) {
        return false;
    } else {
        SET_ERROR_AND_RETURN("vkGetFenceStatus: %s", VkErrorMessages(result), false);
    }
}

static VulkanCommandBufferTimingSlot *VULKAN_INTERNAL_AcquireTimingSlot(
    VulkanRenderer *renderer)
{
    VulkanCommandBufferTimingSlot *slot = NULL;

    SDL_LockMutex(renderer->fencePool.lock);
    if (renderer->fencePool.availableTimingSlotCount > 0) {
        slot = renderer->fencePool.availableTimingSlots[renderer->fencePool.availableTimingSlotCount - 1];
        renderer->fencePool.availableTimingSlotCount -= 1;
    }
    SDL_UnlockMutex(renderer->fencePool.lock);

    if (slot != NULL) {
        return slot;
    }

    VkQueryPoolCreateInfo poolCreateInfo;
    SDL_zero(poolCreateInfo);
    poolCreateInfo.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    poolCreateInfo.queryType = VK_QUERY_TYPE_TIMESTAMP;
    poolCreateInfo.queryCount = 2;

    VkQueryPool pool = VK_NULL_HANDLE;
    VkResult result = renderer->vkCreateQueryPool(
        renderer->logicalDevice,
        &poolCreateInfo,
        NULL,
        &pool);
    if (result != VK_SUCCESS) {
        CHECK_VULKAN_ERROR_AND_RETURN(result, vkCreateQueryPool, NULL);
    }

    slot = (VulkanCommandBufferTimingSlot *)SDL_malloc(sizeof(VulkanCommandBufferTimingSlot));
    if (slot == NULL) {
        renderer->vkDestroyQueryPool(renderer->logicalDevice, pool, NULL);
        return NULL;
    }
    slot->pool = pool;
    return slot;
}

static void VULKAN_INTERNAL_ReturnTimingSlotLocked(
    VulkanRenderer *renderer,
    VulkanCommandBufferTimingSlot *slot)
{
    if (slot == NULL) {
        return;
    }
    EXPAND_ARRAY_IF_NEEDED(
        renderer->fencePool.availableTimingSlots,
        VulkanCommandBufferTimingSlot *,
        renderer->fencePool.availableTimingSlotCount + 1,
        renderer->fencePool.availableTimingSlotCapacity,
        renderer->fencePool.availableTimingSlotCapacity ? renderer->fencePool.availableTimingSlotCapacity * 2 : 4);
    renderer->fencePool.availableTimingSlots[renderer->fencePool.availableTimingSlotCount] = slot;
    renderer->fencePool.availableTimingSlotCount += 1;
}

static void VULKAN_INTERNAL_ReturnTimingSlot(
    VulkanRenderer *renderer,
    VulkanCommandBufferTimingSlot *slot)
{
    if (slot == NULL) {
        return;
    }
    SDL_LockMutex(renderer->fencePool.lock);
    VULKAN_INTERNAL_ReturnTimingSlotLocked(renderer, slot);
    SDL_UnlockMutex(renderer->fencePool.lock);
}

static bool VULKAN_SetCommandBufferTimingEnabled(
    SDL_GPUCommandBuffer *commandBuffer,
    bool enabled)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;

    if (!enabled) {
        vulkanCommandBuffer->timingEnabled = false;
        return true;
    }

    if (!renderer->supportsCommandBufferTiming) {
        SDL_SetError("GPU command buffer timing is not supported by this Vulkan device");
        return false;
    }

    if (vulkanCommandBuffer->timingSlot == NULL) {
        vulkanCommandBuffer->timingSlot = VULKAN_INTERNAL_AcquireTimingSlot(renderer);
        if (vulkanCommandBuffer->timingSlot == NULL) {
            return false;
        }
        renderer->vkCmdResetQueryPool(
            vulkanCommandBuffer->commandBuffer,
            vulkanCommandBuffer->timingSlot->pool,
            0,
            2);
        renderer->vkCmdWriteTimestamp(
            vulkanCommandBuffer->commandBuffer,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            vulkanCommandBuffer->timingSlot->pool,
            0);
    }

    vulkanCommandBuffer->timingEnabled = true;
    return true;
}

static bool VULKAN_GetFenceCommandBufferTimeNS(
    SDL_GPURenderer *driverData,
    SDL_GPUFence *fence,
    Uint64 *startNS,
    Uint64 *endNS)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    VulkanFenceHandle *fenceHandle = (VulkanFenceHandle *)fence;
    Uint64 ticks[2] = { 0, 0 };
    VkResult result;

    if (!renderer->supportsCommandBufferTiming ||
        !fenceHandle->timingEnabled ||
        fenceHandle->timingSlot == NULL) {
        return false;
    }

    if (renderer->vkGetFenceStatus(renderer->logicalDevice, fenceHandle->fence) != VK_SUCCESS) {
        return false;
    }

    result = renderer->vkGetQueryPoolResults(
        renderer->logicalDevice,
        fenceHandle->timingSlot->pool,
        0,
        2,
        sizeof(ticks),
        ticks,
        sizeof(Uint64),
        VK_QUERY_RESULT_64_BIT);
    if (result != VK_SUCCESS) {
        return false;
    }

    const Uint64 startTicks = ticks[0] & renderer->timestampMask;
    const Uint64 elapsedTicks = (ticks[1] - ticks[0]) & renderer->timestampMask;
    const Uint64 s = (Uint64)((double)startTicks * (double)renderer->timestampPeriodNs);
    const Uint64 dur = (Uint64)((double)elapsedTicks * (double)renderer->timestampPeriodNs);
    if (startNS != NULL) {
        *startNS = s;
    }
    if (endNS != NULL) {
        *endNS = s + dur;
    }
    return true;
}

static void VULKAN_INTERNAL_DestroyTimestampQueryPool(
    VulkanRenderer *renderer,
    VulkanTimestampQueryPool *pool)
{
    if (pool == NULL) {
        return;
    }
    if (pool->pool != VK_NULL_HANDLE) {
        renderer->vkDestroyQueryPool(renderer->logicalDevice, pool->pool, NULL);
    }
    SDL_free(pool);
}

static SDL_GPUTimestampQueryPool *VULKAN_CreateTimestampQueryPool(
    SDL_GPURenderer *driverData,
    Uint32 capacity)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    VkQueryPoolCreateInfo poolCreateInfo;
    VkQueryPool vkPool = VK_NULL_HANDLE;
    VkResult result;

    if (!renderer->supportsCommandBufferTiming) {
        SDL_SetError("GPU timestamp query pools are not supported by this Vulkan device");
        return NULL;
    }

    SDL_zero(poolCreateInfo);
    poolCreateInfo.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    poolCreateInfo.queryType = VK_QUERY_TYPE_TIMESTAMP;
    poolCreateInfo.queryCount = capacity;

    result = renderer->vkCreateQueryPool(
        renderer->logicalDevice,
        &poolCreateInfo,
        NULL,
        &vkPool);
    if (result != VK_SUCCESS) {
        CHECK_VULKAN_ERROR_AND_RETURN(result, vkCreateQueryPool, NULL);
    }

    VulkanTimestampQueryPool *pool = (VulkanTimestampQueryPool *)SDL_calloc(1, sizeof(VulkanTimestampQueryPool));
    if (pool == NULL) {
        renderer->vkDestroyQueryPool(renderer->logicalDevice, vkPool, NULL);
        return NULL;
    }
    pool->header.capacity = capacity;
    pool->pool = vkPool;
    SDL_SetAtomicInt(&pool->referenceCount, 0);
    return (SDL_GPUTimestampQueryPool *)pool;
}

static void VULKAN_ReleaseTimestampQueryPool(
    SDL_GPURenderer *driverData,
    SDL_GPUTimestampQueryPool *pool)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    VulkanTimestampQueryPool *vulkanPool = (VulkanTimestampQueryPool *)pool;

    SDL_LockMutex(renderer->disposeLock);

    EXPAND_ARRAY_IF_NEEDED(
        renderer->timestampQueryPoolsToDestroy,
        VulkanTimestampQueryPool *,
        renderer->timestampQueryPoolsToDestroyCount + 1,
        renderer->timestampQueryPoolsToDestroyCapacity,
        renderer->timestampQueryPoolsToDestroyCapacity ? renderer->timestampQueryPoolsToDestroyCapacity * 2 : 4);

    renderer->timestampQueryPoolsToDestroy[renderer->timestampQueryPoolsToDestroyCount] = vulkanPool;
    renderer->timestampQueryPoolsToDestroyCount += 1;

    SDL_UnlockMutex(renderer->disposeLock);
}

static void VULKAN_ResetTimestampQueryPool(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUTimestampQueryPool *pool,
    Uint32 firstQuery,
    Uint32 queryCount)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;
    VulkanTimestampQueryPool *vulkanPool = (VulkanTimestampQueryPool *)pool;

    renderer->vkCmdResetQueryPool(
        vulkanCommandBuffer->commandBuffer,
        vulkanPool->pool,
        firstQuery,
        queryCount);
    VULKAN_INTERNAL_TrackTimestampQueryPool(vulkanCommandBuffer, vulkanPool);
}

static void VULKAN_SetNextPassTimestamps(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUTimestampQueryPool *pool,
    Uint32 beginQueryIndex,
    Uint32 endQueryIndex)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    vulkanCommandBuffer->pendingTimestampPool = (VulkanTimestampQueryPool *)pool;
    vulkanCommandBuffer->pendingTimestampBegin = (pool != NULL) ? beginQueryIndex : SDL_GPU_TIMESTAMP_DONT_SAMPLE;
    vulkanCommandBuffer->pendingTimestampEnd = (pool != NULL) ? endQueryIndex : SDL_GPU_TIMESTAMP_DONT_SAMPLE;
}

static void VULKAN_WriteTimestamp(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUTimestampQueryPool *pool,
    Uint32 queryIndex)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;
    VulkanTimestampQueryPool *vulkanPool = (VulkanTimestampQueryPool *)pool;

    renderer->vkCmdWriteTimestamp(
        vulkanCommandBuffer->commandBuffer,
        VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
        vulkanPool->pool,
        queryIndex);
    VULKAN_INTERNAL_TrackTimestampQueryPool(vulkanCommandBuffer, vulkanPool);
}

static bool VULKAN_GetTimestampQueryResultsNS(
    SDL_GPURenderer *driverData,
    SDL_GPUTimestampQueryPool *pool,
    Uint32 firstQuery,
    Uint32 queryCount,
    Uint64 *outTimestampsNS)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    VulkanTimestampQueryPool *vulkanPool = (VulkanTimestampQueryPool *)pool;
    Uint64 stackTicks[64];
    Uint64 *rawTicks = stackTicks;
    VkResult result;

    if (!renderer->supportsCommandBufferTiming) {
        return false;
    }

    if (queryCount > SDL_arraysize(stackTicks)) {
        rawTicks = (Uint64 *)SDL_malloc(queryCount * sizeof(Uint64));
        if (rawTicks == NULL) {
            return false;
        }
    }

    result = renderer->vkGetQueryPoolResults(
        renderer->logicalDevice,
        vulkanPool->pool,
        firstQuery,
        queryCount,
        queryCount * sizeof(Uint64),
        rawTicks,
        sizeof(Uint64),
        VK_QUERY_RESULT_64_BIT);

    if (result != VK_SUCCESS) {
        if (rawTicks != stackTicks) {
            SDL_free(rawTicks);
        }
        return false;
    }

    const Uint64 halfRange = (renderer->timestampValidBits == 64)
        ? (1ULL << 63)
        : (1ULL << (renderer->timestampValidBits - 1));
    const Uint64 baseTicks = rawTicks[0] & renderer->timestampMask;
    const Uint64 baseNs = (Uint64)((double)baseTicks * (double)renderer->timestampPeriodNs);

    for (Uint32 i = 0; i < queryCount; i += 1) {
        const Uint64 delta = (rawTicks[i] - baseTicks) & renderer->timestampMask;
        if (delta <= halfRange) {
            outTimestampsNS[i] = baseNs + (Uint64)((double)delta * (double)renderer->timestampPeriodNs);
        } else {
            const Uint64 back = (baseTicks - rawTicks[i]) & renderer->timestampMask;
            const Uint64 backNs = (Uint64)((double)back * (double)renderer->timestampPeriodNs);
            outTimestampsNS[i] = (baseNs >= backNs) ? (baseNs - backNs) : 0;
        }
    }

    if (rawTicks != stackTicks) {
        SDL_free(rawTicks);
    }
    return true;
}

static SDL_GPUResourceTable *VULKAN_CreateResourceTable(
    SDL_GPURenderer *driverData,
    const SDL_GPUResourceTableCreateInfo *createinfo)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    if (!VULKAN_INTERNAL_EnsureBindlessDescriptorSetLayout(
            renderer,
            createinfo->max_textures,
            createinfo->max_samplers,
            createinfo->max_storage_buffers)) {
        SET_STRING_ERROR_AND_RETURN("Bindless resource tables are not supported by this Vulkan device", NULL);
    }

    if (createinfo->max_textures > renderer->bindlessLayoutTextures ||
        createinfo->max_samplers > renderer->bindlessLayoutSamplers ||
        createinfo->max_storage_buffers > renderer->bindlessLayoutBuffers) {
        SET_STRING_ERROR_AND_RETURN(
            "Resource table capacity exceeds the bindless descriptor set layout capacity",
            NULL);
    }

    VulkanResourceTable *table = (VulkanResourceTable *)SDL_calloc(1, sizeof(VulkanResourceTable));
    if (table == NULL) {
        return NULL;
    }
    table->header.max_textures = createinfo->max_textures;
    table->header.max_samplers = createinfo->max_samplers;
    table->header.max_storage_buffers = createinfo->max_storage_buffers;
    table->lock = SDL_CreateMutex();
    if (table->lock == NULL) {
        VULKAN_INTERNAL_DestroyResourceTable(renderer, table);
        return NULL;
    }
    if (createinfo->max_textures > 0) {
        table->slotTextures = (VulkanTexture **)SDL_calloc(createinfo->max_textures, sizeof(VulkanTexture *));
        if (table->slotTextures == NULL) {
            VULKAN_INTERNAL_DestroyResourceTable(renderer, table);
            return NULL;
        }
    }
    if (createinfo->max_samplers > 0) {
        table->slotSamplers = (VulkanSampler **)SDL_calloc(createinfo->max_samplers, sizeof(VulkanSampler *));
        if (table->slotSamplers == NULL) {
            VULKAN_INTERNAL_DestroyResourceTable(renderer, table);
            return NULL;
        }
    }
    if (createinfo->max_storage_buffers > 0) {
        table->slotBuffers = (VulkanBuffer **)SDL_calloc(createinfo->max_storage_buffers, sizeof(VulkanBuffer *));
        if (table->slotBuffers == NULL) {
            VULKAN_INTERNAL_DestroyResourceTable(renderer, table);
            return NULL;
        }
    }
    SDL_SetAtomicInt(&table->referenceCount, 0);

    const Uint32 allocTextures = renderer->bindlessLayoutTextures;
    const Uint32 allocSamplers = renderer->bindlessLayoutSamplers;
    const Uint32 allocBuffers = renderer->supportsBindlessVariableCount
                                    ? SDL_min(createinfo->max_storage_buffers, renderer->bindlessLayoutBuffers)
                                    : renderer->bindlessLayoutBuffers;

    VkDescriptorPoolSize poolSizes[3];
    Uint32 poolSizeCount = 0;
    poolSizes[poolSizeCount].type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    poolSizes[poolSizeCount].descriptorCount = allocTextures;
    poolSizeCount += 1;
    poolSizes[poolSizeCount].type = VK_DESCRIPTOR_TYPE_SAMPLER;
    poolSizes[poolSizeCount].descriptorCount = allocSamplers;
    poolSizeCount += 1;
    if (allocBuffers > 0) {
        poolSizes[poolSizeCount].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        poolSizes[poolSizeCount].descriptorCount = allocBuffers;
        poolSizeCount += 1;
    }

    VkDescriptorPoolCreateInfo poolInfo;
    SDL_zero(poolInfo);
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
    poolInfo.maxSets = 1;
    poolInfo.poolSizeCount = poolSizeCount;
    poolInfo.pPoolSizes = poolSizes;

    VkResult vulkanResult = renderer->vkCreateDescriptorPool(
        renderer->logicalDevice,
        &poolInfo,
        NULL,
        &table->descriptorPool);
    if (vulkanResult != VK_SUCCESS) {
        VULKAN_INTERNAL_DestroyResourceTable(renderer, table);
        CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkCreateDescriptorPool, NULL);
    }

    VkDescriptorSetVariableDescriptorCountAllocateInfo variableCountInfo;
    SDL_zero(variableCountInfo);
    variableCountInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_ALLOCATE_INFO;
    variableCountInfo.descriptorSetCount = 1;
    variableCountInfo.pDescriptorCounts = &allocBuffers;

    VkDescriptorSetAllocateInfo allocInfo;
    SDL_zero(allocInfo);
    allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    allocInfo.pNext = renderer->supportsBindlessVariableCount ? &variableCountInfo : NULL;
    allocInfo.descriptorPool = table->descriptorPool;
    allocInfo.descriptorSetCount = 1;
    allocInfo.pSetLayouts = &renderer->bindlessDescriptorSetLayout;

    vulkanResult = renderer->vkAllocateDescriptorSets(
        renderer->logicalDevice,
        &allocInfo,
        &table->descriptorSet);
    if (vulkanResult != VK_SUCCESS) {
        VULKAN_INTERNAL_DestroyResourceTable(renderer, table);
        CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkAllocateDescriptorSets, NULL);
    }

    return (SDL_GPUResourceTable *)table;
}

static void VULKAN_ReleaseResourceTable(
    SDL_GPURenderer *driverData,
    SDL_GPUResourceTable *resourceTable)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    VulkanResourceTable *table = (VulkanResourceTable *)resourceTable;

    SDL_LockMutex(renderer->disposeLock);
    EXPAND_ARRAY_IF_NEEDED(
        renderer->resourceTablesToDestroy,
        VulkanResourceTable *,
        renderer->resourceTablesToDestroyCount + 1,
        renderer->resourceTablesToDestroyCapacity,
        renderer->resourceTablesToDestroyCapacity ? renderer->resourceTablesToDestroyCapacity * 2 : 4);
    renderer->resourceTablesToDestroy[renderer->resourceTablesToDestroyCount] = table;
    renderer->resourceTablesToDestroyCount += 1;
    SDL_UnlockMutex(renderer->disposeLock);
}

static Uint64 VULKAN_INTERNAL_CaptureBindlessRetireSerial(
    VulkanRenderer *renderer)
{
    SDL_LockMutex(renderer->acquireCommandBufferLock);
    const Uint64 retireSerial = renderer->nextCommandBufferSerial;
    SDL_UnlockMutex(renderer->acquireCommandBufferLock);
    return retireSerial;
}

static void VULKAN_INTERNAL_RetireBindlessTextures(
    VulkanRenderer *renderer,
    VulkanTexture *const *textures,
    Uint32 count)
{
    if (count == 0) {
        return;
    }

    const Uint64 retireSerial = VULKAN_INTERNAL_CaptureBindlessRetireSerial(renderer);

    SDL_LockMutex(renderer->disposeLock);
    EXPAND_ARRAY_IF_NEEDED(
        renderer->retiredBindlessTextures,
        VulkanRetiredBindlessTexture,
        renderer->retiredBindlessTextureCount + count,
        renderer->retiredBindlessTextureCapacity,
        SDL_max(renderer->retiredBindlessTextureCapacity ? renderer->retiredBindlessTextureCapacity * 2 : 16u,
                renderer->retiredBindlessTextureCount + count));
    for (Uint32 i = 0; i < count; i += 1) {
        renderer->retiredBindlessTextures[renderer->retiredBindlessTextureCount].texture = textures[i];
        renderer->retiredBindlessTextures[renderer->retiredBindlessTextureCount].retireSerial = retireSerial;
        renderer->retiredBindlessTextureCount += 1;
    }
    SDL_UnlockMutex(renderer->disposeLock);
}

static void VULKAN_INTERNAL_RetireBindlessSamplers(
    VulkanRenderer *renderer,
    VulkanSampler *const *samplers,
    Uint32 count)
{
    if (count == 0) {
        return;
    }

    const Uint64 retireSerial = VULKAN_INTERNAL_CaptureBindlessRetireSerial(renderer);

    SDL_LockMutex(renderer->disposeLock);
    EXPAND_ARRAY_IF_NEEDED(
        renderer->retiredBindlessSamplers,
        VulkanRetiredBindlessSampler,
        renderer->retiredBindlessSamplerCount + count,
        renderer->retiredBindlessSamplerCapacity,
        SDL_max(renderer->retiredBindlessSamplerCapacity ? renderer->retiredBindlessSamplerCapacity * 2 : 16u,
                renderer->retiredBindlessSamplerCount + count));
    for (Uint32 i = 0; i < count; i += 1) {
        renderer->retiredBindlessSamplers[renderer->retiredBindlessSamplerCount].sampler = samplers[i];
        renderer->retiredBindlessSamplers[renderer->retiredBindlessSamplerCount].retireSerial = retireSerial;
        renderer->retiredBindlessSamplerCount += 1;
    }
    SDL_UnlockMutex(renderer->disposeLock);
}

static void VULKAN_INTERNAL_RetireBindlessBuffers(
    VulkanRenderer *renderer,
    VulkanBuffer *const *buffers,
    Uint32 count)
{
    if (count == 0) {
        return;
    }

    const Uint64 retireSerial = VULKAN_INTERNAL_CaptureBindlessRetireSerial(renderer);

    SDL_LockMutex(renderer->disposeLock);
    EXPAND_ARRAY_IF_NEEDED(
        renderer->retiredBindlessBuffers,
        VulkanRetiredBindlessBuffer,
        renderer->retiredBindlessBufferCount + count,
        renderer->retiredBindlessBufferCapacity,
        SDL_max(renderer->retiredBindlessBufferCapacity ? renderer->retiredBindlessBufferCapacity * 2 : 16u,
                renderer->retiredBindlessBufferCount + count));
    for (Uint32 i = 0; i < count; i += 1) {
        renderer->retiredBindlessBuffers[renderer->retiredBindlessBufferCount].buffer = buffers[i];
        renderer->retiredBindlessBuffers[renderer->retiredBindlessBufferCount].retireSerial = retireSerial;
        renderer->retiredBindlessBufferCount += 1;
    }
    SDL_UnlockMutex(renderer->disposeLock);
}

static bool VULKAN_UpdateResourceTableTextures(
    SDL_GPURenderer *driverData,
    SDL_GPUResourceTable *resourceTable,
    Uint32 firstSlot,
    SDL_GPUTexture *const *textures,
    Uint32 count)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    VulkanResourceTable *table = (VulkanResourceTable *)resourceTable;

    if (count == 0 || table->slotTextures == NULL) {
        return true;
    }

    VkWriteDescriptorSet *writes = (VkWriteDescriptorSet *)SDL_malloc(sizeof(VkWriteDescriptorSet) * count);
    VkDescriptorImageInfo *infos = (VkDescriptorImageInfo *)SDL_malloc(sizeof(VkDescriptorImageInfo) * count);
    VulkanTexture **retired = (VulkanTexture **)SDL_malloc(sizeof(VulkanTexture *) * count);
    if (!writes || !infos || !retired) {
        SDL_free(writes);
        SDL_free(infos);
        SDL_free(retired);
        return false;
    }

    Uint32 writeCount = 0;
    Uint32 retiredCount = 0;

    SDL_LockMutex(table->lock);

    // Snapshot container->activeTexture and pin its allocation atomically against defragmentation.
    SDL_LockMutex(renderer->allocatorLock);
    for (Uint32 i = 0; i < count; i += 1) {
        const Uint32 slot = firstSlot + i;
        VulkanTexture *oldTex = table->slotTextures[slot];
        VulkanTexture *newTex = NULL;

        if (textures[i] != NULL) {
            VulkanTextureContainer *container = (VulkanTextureContainer *)textures[i];
            newTex = container->activeTexture;
        }

        if (newTex == oldTex) {
            continue;
        }

        if (newTex != NULL) {
            (void)SDL_AtomicIncRef(&newTex->resourceTableRefCount);
            VULKAN_INTERNAL_PinMemoryUsedRegionLocked(renderer, newTex->usedRegion);
            if (newTex->samplerMissingCompute) {
                // Keep samplerMissingCompute set until an actual barrier is recorded
                // (by BindComputeSamplers or the next full attachment->sampler transition),
                // so direct compute binds or a second resource table still see the pending need.
                SDL_SetAtomicInt(&table->hasPendingComputeSamplerBarrier, 1);
                newTex->samplerSrcStages |= VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
            }

            infos[writeCount].sampler = VK_NULL_HANDLE;
            infos[writeCount].imageView = newTex->fullView;
            infos[writeCount].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

            SDL_zero(writes[writeCount]);
            writes[writeCount].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[writeCount].dstSet = table->descriptorSet;
            writes[writeCount].dstBinding = 0;
            writes[writeCount].dstArrayElement = slot;
            writes[writeCount].descriptorCount = 1;
            writes[writeCount].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
            writes[writeCount].pImageInfo = &infos[writeCount];
            writeCount += 1;
        }

        table->slotTextures[slot] = newTex;

        if (oldTex != NULL) {
            retired[retiredCount] = oldTex;
            retiredCount += 1;
        }
    }
    SDL_UnlockMutex(renderer->allocatorLock);

    if (writeCount > 0) {
        renderer->vkUpdateDescriptorSets(renderer->logicalDevice, writeCount, writes, 0, NULL);
    }

    if (retiredCount > 0) {
        VULKAN_INTERNAL_RetireBindlessTextures(renderer, retired, retiredCount);
    }

    SDL_UnlockMutex(table->lock);

    SDL_free(writes);
    SDL_free(infos);
    SDL_free(retired);
    return true;
}

static bool VULKAN_UpdateResourceTableSamplers(
    SDL_GPURenderer *driverData,
    SDL_GPUResourceTable *resourceTable,
    Uint32 firstSlot,
    SDL_GPUSampler *const *samplers,
    Uint32 count)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    VulkanResourceTable *table = (VulkanResourceTable *)resourceTable;

    if (count == 0 || table->slotSamplers == NULL) {
        return true;
    }

    VkWriteDescriptorSet *writes = (VkWriteDescriptorSet *)SDL_malloc(sizeof(VkWriteDescriptorSet) * count);
    VkDescriptorImageInfo *infos = (VkDescriptorImageInfo *)SDL_malloc(sizeof(VkDescriptorImageInfo) * count);
    VulkanSampler **retired = (VulkanSampler **)SDL_malloc(sizeof(VulkanSampler *) * count);
    if (!writes || !infos || !retired) {
        SDL_free(writes);
        SDL_free(infos);
        SDL_free(retired);
        return false;
    }

    Uint32 writeCount = 0;
    Uint32 retiredCount = 0;

    SDL_LockMutex(table->lock);

    for (Uint32 i = 0; i < count; i += 1) {
        const Uint32 slot = firstSlot + i;
        VulkanSampler *oldSampler = table->slotSamplers[slot];
        VulkanSampler *newSampler = (VulkanSampler *)samplers[i];

        if (newSampler == oldSampler) {
            continue;
        }

        if (newSampler != NULL) {
            (void)SDL_AtomicIncRef(&newSampler->resourceTableRefCount);

            infos[writeCount].sampler = newSampler->sampler;
            infos[writeCount].imageView = VK_NULL_HANDLE;
            infos[writeCount].imageLayout = VK_IMAGE_LAYOUT_UNDEFINED;

            SDL_zero(writes[writeCount]);
            writes[writeCount].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[writeCount].dstSet = table->descriptorSet;
            writes[writeCount].dstBinding = 1;
            writes[writeCount].dstArrayElement = slot;
            writes[writeCount].descriptorCount = 1;
            writes[writeCount].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
            writes[writeCount].pImageInfo = &infos[writeCount];
            writeCount += 1;
        }

        table->slotSamplers[slot] = newSampler;

        if (oldSampler != NULL) {
            retired[retiredCount] = oldSampler;
            retiredCount += 1;
        }
    }

    if (writeCount > 0) {
        renderer->vkUpdateDescriptorSets(renderer->logicalDevice, writeCount, writes, 0, NULL);
    }

    if (retiredCount > 0) {
        VULKAN_INTERNAL_RetireBindlessSamplers(renderer, retired, retiredCount);
    }

    SDL_UnlockMutex(table->lock);

    SDL_free(writes);
    SDL_free(infos);
    SDL_free(retired);
    return true;
}

static bool VULKAN_UpdateResourceTableStorageBuffers(
    SDL_GPURenderer *driverData,
    SDL_GPUResourceTable *resourceTable,
    Uint32 firstSlot,
    SDL_GPUBuffer *const *buffers,
    Uint32 count)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    VulkanResourceTable *table = (VulkanResourceTable *)resourceTable;

    if (count == 0 || table->slotBuffers == NULL) {
        return true;
    }

    VkWriteDescriptorSet *writes = (VkWriteDescriptorSet *)SDL_malloc(sizeof(VkWriteDescriptorSet) * count);
    VkDescriptorBufferInfo *infos = (VkDescriptorBufferInfo *)SDL_malloc(sizeof(VkDescriptorBufferInfo) * count);
    VulkanBuffer **retired = (VulkanBuffer **)SDL_malloc(sizeof(VulkanBuffer *) * count);
    if (!writes || !infos || !retired) {
        SDL_free(writes);
        SDL_free(infos);
        SDL_free(retired);
        return false;
    }

    Uint32 writeCount = 0;
    Uint32 retiredCount = 0;

    SDL_LockMutex(table->lock);

    // Snapshot container->activeBuffer and pin its allocation atomically against defragmentation.
    SDL_LockMutex(renderer->allocatorLock);
    for (Uint32 i = 0; i < count; i += 1) {
        const Uint32 slot = firstSlot + i;
        VulkanBuffer *oldBuffer = table->slotBuffers[slot];
        VulkanBuffer *newBuffer = NULL;

        if (buffers[i] != NULL) {
            VulkanBufferContainer *container = (VulkanBufferContainer *)buffers[i];
            newBuffer = container->activeBuffer;
        }

        if (newBuffer == oldBuffer) {
            continue;
        }

        if (newBuffer != NULL) {
            (void)SDL_AtomicIncRef(&newBuffer->resourceTableRefCount);
            VULKAN_INTERNAL_PinMemoryUsedRegionLocked(renderer, newBuffer->usedRegion);

            infos[writeCount].buffer = newBuffer->buffer;
            infos[writeCount].offset = 0;
            infos[writeCount].range = VK_WHOLE_SIZE;

            SDL_zero(writes[writeCount]);
            writes[writeCount].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[writeCount].dstSet = table->descriptorSet;
            writes[writeCount].dstBinding = 2;
            writes[writeCount].dstArrayElement = slot;
            writes[writeCount].descriptorCount = 1;
            writes[writeCount].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[writeCount].pBufferInfo = &infos[writeCount];
            writeCount += 1;
        }

        table->slotBuffers[slot] = newBuffer;

        if (oldBuffer != NULL) {
            retired[retiredCount] = oldBuffer;
            retiredCount += 1;
        }
    }
    SDL_UnlockMutex(renderer->allocatorLock);

    if (writeCount > 0) {
        renderer->vkUpdateDescriptorSets(renderer->logicalDevice, writeCount, writes, 0, NULL);
    }

    if (retiredCount > 0) {
        VULKAN_INTERNAL_RetireBindlessBuffers(renderer, retired, retiredCount);
    }

    SDL_UnlockMutex(table->lock);

    SDL_free(writes);
    SDL_free(infos);
    SDL_free(retired);
    return true;
}

static void VULKAN_BindRenderPassResourceTable(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUResourceTable *resourceTable)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanResourceTable *table = (VulkanResourceTable *)resourceTable;
    vulkanCommandBuffer->boundRenderResourceTable = table;
    if (table == NULL) {
        vulkanCommandBuffer->needBindRenderResourceTable = false;
    } else if (vulkanCommandBuffer->activeRenderResourceTable != table ||
               (vulkanCommandBuffer->currentGraphicsPipeline != NULL &&
                vulkanCommandBuffer->activeRenderResourceTableLayout != vulkanCommandBuffer->currentGraphicsPipeline->resourceLayout->pipelineLayout)) {
        vulkanCommandBuffer->needBindRenderResourceTable = true;
    }
}

static void VULKAN_BindComputeResourceTable(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUResourceTable *resourceTable)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanResourceTable *table = (VulkanResourceTable *)resourceTable;
    if (table != NULL && SDL_CompareAndSwapAtomicInt(&table->hasPendingComputeSamplerBarrier, 1, 0)) {
        VulkanRenderer *renderer = vulkanCommandBuffer->renderer;
        VkMemoryBarrier barrier;
        SDL_zero(barrier);
        barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        barrier.srcAccessMask = 0;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        renderer->vkCmdPipelineBarrier(
            vulkanCommandBuffer->commandBuffer,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            0,
            1,
            &barrier,
            0,
            NULL,
            0,
            NULL);
    }
    vulkanCommandBuffer->boundComputeResourceTable = table;
    if (table == NULL) {
        vulkanCommandBuffer->needBindComputeResourceTable = false;
    } else if (vulkanCommandBuffer->activeComputeResourceTable != table ||
               (vulkanCommandBuffer->currentComputePipeline != NULL &&
                vulkanCommandBuffer->activeComputeResourceTableLayout != vulkanCommandBuffer->currentComputePipeline->resourceLayout->pipelineLayout)) {
        vulkanCommandBuffer->needBindComputeResourceTable = true;
    }
}

static VulkanBuffer *VULKAN_INTERNAL_AcquireRTStagingBuffer(
    VulkanRenderer *renderer,
    VkDeviceSize requiredSize)
{
    VulkanBuffer *result = NULL;
    VulkanBuffer *undersizedToDestroy = NULL;

    SDL_LockMutex(renderer->rtStagingBufferPoolLock);
    Sint32 bestIndex = -1;
    for (Uint32 i = 0; i < renderer->rtStagingBufferPoolCount; i += 1) {
        VulkanBuffer *candidate = renderer->rtStagingBufferPool[i];
        if (candidate->size >= requiredSize) {
            if (bestIndex < 0 || candidate->size < renderer->rtStagingBufferPool[bestIndex]->size) {
                bestIndex = (Sint32)i;
            }
        }
    }
    if (bestIndex >= 0) {
        result = renderer->rtStagingBufferPool[bestIndex];
        renderer->rtStagingBufferPoolCount -= 1;
        renderer->rtStagingBufferPool[bestIndex] = renderer->rtStagingBufferPool[renderer->rtStagingBufferPoolCount];
    } else if (renderer->rtStagingBufferPoolCount > 0) {
        renderer->rtStagingBufferPoolCount -= 1;
        undersizedToDestroy = renderer->rtStagingBufferPool[renderer->rtStagingBufferPoolCount];
    }
    SDL_UnlockMutex(renderer->rtStagingBufferPoolLock);

    if (undersizedToDestroy != NULL) {
        VULKAN_INTERNAL_DestroyBuffer(renderer, undersizedToDestroy);
    }

    if (result != NULL) {
        return result;
    }

    VkDeviceSize allocSize = SDL_max(requiredSize, (VkDeviceSize)4096);
    if (allocSize <= (VkDeviceSize)(256 * 1024)) {
        VkDeviceSize pow2 = 4096;
        while (pow2 < allocSize) {
            pow2 <<= 1;
        }
        allocSize = pow2;
    } else {
        allocSize = (allocSize + (allocSize >> 1) + 4095) & ~(VkDeviceSize)4095;
    }

    return VULKAN_INTERNAL_CreateBuffer(
        renderer,
        allocSize,
        SDL_GPU_BUFFERUSAGE_ACCELERATION_STRUCTURE_BUILD_INPUT,
        VULKAN_BUFFER_TYPE_PERSISTENT_MAP,
        false,
        "SDL_GPU TLAS Instances");
}

static void VULKAN_INTERNAL_ReturnRTStagingBufferToPool(
    VulkanRenderer *renderer,
    VulkanBuffer *buffer)
{
    bool destroyBuffer = false;

    SDL_LockMutex(renderer->rtStagingBufferPoolLock);
    if (renderer->rtStagingBufferPoolCount >= 8) {
        destroyBuffer = true;
    } else {
        if (renderer->rtStagingBufferPoolCount >= renderer->rtStagingBufferPoolCapacity) {
            const Uint32 newCap = (renderer->rtStagingBufferPoolCapacity > 0) ? (renderer->rtStagingBufferPoolCapacity * 2) : 4;
            VulkanBuffer **newPool = (VulkanBuffer **)SDL_realloc(
                renderer->rtStagingBufferPool,
                newCap * sizeof(VulkanBuffer *));
            if (newPool != NULL) {
                renderer->rtStagingBufferPool = newPool;
                renderer->rtStagingBufferPoolCapacity = newCap;
            } else {
                destroyBuffer = true;
            }
        }
        if (!destroyBuffer) {
            renderer->rtStagingBufferPool[renderer->rtStagingBufferPoolCount] = buffer;
            renderer->rtStagingBufferPoolCount += 1;
        }
    }
    SDL_UnlockMutex(renderer->rtStagingBufferPoolLock);

    if (destroyBuffer) {
        VULKAN_INTERNAL_DestroyBuffer(renderer, buffer);
    }
}

// Ray Tracing Acceleration Structures

static VulkanBuffer *VULKAN_INTERNAL_CreateAccelerationStructureBackingBuffer(
    VulkanRenderer *renderer,
    VkDeviceSize size,
    const char *debugName)
{
    VulkanBuffer *buffer;
    VkResult vulkanResult;
    VkBufferCreateInfo createinfo;
    Uint8 bindResult;

    buffer = SDL_calloc(1, sizeof(VulkanBuffer));
    if (buffer == NULL) {
        return NULL;
    }

    buffer->size = size;
    buffer->usage = 0;
    buffer->type = VULKAN_BUFFER_TYPE_GPU;
    buffer->markedForDestroy = false;
    buffer->transitioned = false;

    SDL_zero(createinfo);
    createinfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    createinfo.size = size;
    createinfo.usage = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR |
                       VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    createinfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    createinfo.queueFamilyIndexCount = 1;
    createinfo.pQueueFamilyIndices = &renderer->queueFamilyIndex;

    vulkanResult = renderer->vkCreateBuffer(
        renderer->logicalDevice,
        &createinfo,
        NULL,
        &buffer->buffer);
    if (vulkanResult != VK_SUCCESS) {
        SDL_free(buffer);
        CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkCreateBuffer, NULL);
    }

    bindResult = VULKAN_INTERNAL_BindMemoryForBuffer(
        renderer,
        buffer->buffer,
        buffer->size,
        VULKAN_BUFFER_TYPE_GPU,
        false,
        true,
        &buffer->usedRegion);
    if (bindResult != 1) {
        renderer->vkDestroyBuffer(renderer->logicalDevice, buffer->buffer, NULL);
        SDL_free(buffer);
        SET_STRING_ERROR_AND_RETURN("Failed to bind pinned memory for acceleration structure buffer!", NULL);
    }

    buffer->usedRegion->vulkanBuffer = buffer;
    SDL_SetAtomicInt(&buffer->referenceCount, 0);
    SDL_SetAtomicInt(&buffer->resourceTableRefCount, 0);

    if (renderer->debugMode && renderer->supportsDebugUtils && debugName != NULL) {
        VkDebugUtilsObjectNameInfoEXT nameInfo;
        SDL_zero(nameInfo);
        nameInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT;
        nameInfo.pObjectName = debugName;
        nameInfo.objectType = VK_OBJECT_TYPE_BUFFER;
        nameInfo.objectHandle = (uint64_t)buffer->buffer;
        renderer->vkSetDebugUtilsObjectNameEXT(renderer->logicalDevice, &nameInfo);
    }

    return buffer;
}

static VkDeviceAddress VULKAN_INTERNAL_GetBufferDeviceAddress(
    VulkanRenderer *renderer,
    VkBuffer buffer)
{
    VkBufferDeviceAddressInfo info;
    SDL_zero(info);
    info.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
    info.buffer = buffer;
    return renderer->vkGetBufferDeviceAddress(renderer->logicalDevice, &info);
}

static VkBuildAccelerationStructureFlagsKHR SDLToVk_ASBuildFlags(
    SDL_GPUAccelerationStructureBuildFlags flags)
{
    VkBuildAccelerationStructureFlagsKHR out = 0;
    if (flags & SDL_GPU_ACCELERATIONSTRUCTUREBUILD_PREFER_FAST_TRACE) {
        out |= VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    }
    if (flags & SDL_GPU_ACCELERATIONSTRUCTUREBUILD_PREFER_FAST_BUILD) {
        out |= VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR;
    }
    if (flags & SDL_GPU_ACCELERATIONSTRUCTUREBUILD_ALLOW_UPDATE) {
        out |= VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
    }
    if (flags & SDL_GPU_ACCELERATIONSTRUCTUREBUILD_ALLOW_COMPACTION) {
        out |= VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR;
    }
    return out;
}

static VkGeometryFlagsKHR SDLToVk_ASGeometryFlags(
    SDL_GPUAccelerationStructureGeometryFlags flags)
{
    VkGeometryFlagsKHR out = 0;
    if (flags & SDL_GPU_ACCELERATIONSTRUCTUREGEOMETRY_OPAQUE) {
        out |= VK_GEOMETRY_OPAQUE_BIT_KHR;
    }
    if (flags & SDL_GPU_ACCELERATIONSTRUCTUREGEOMETRY_NO_DUPLICATE_ANY_HIT) {
        out |= VK_GEOMETRY_NO_DUPLICATE_ANY_HIT_INVOCATION_BIT_KHR;
    }
    return out;
}

static VkGeometryInstanceFlagsKHR SDLToVk_ASInstanceFlags(
    SDL_GPUAccelerationStructureInstanceFlags flags)
{
    VkGeometryInstanceFlagsKHR out = 0;
    if (flags & SDL_GPU_ACCELERATIONSTRUCTUREINSTANCE_TRIANGLE_FACING_CULL_DISABLE) {
        out |= VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
    }
    if (flags & SDL_GPU_ACCELERATIONSTRUCTUREINSTANCE_TRIANGLE_FLIP_FACING) {
        out |= VK_GEOMETRY_INSTANCE_TRIANGLE_FLIP_FACING_BIT_KHR;
    }
    if (flags & SDL_GPU_ACCELERATIONSTRUCTUREINSTANCE_FORCE_OPAQUE) {
        out |= VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR;
    }
    if (flags & SDL_GPU_ACCELERATIONSTRUCTUREINSTANCE_FORCE_NO_OPAQUE) {
        out |= VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR;
    }
    return out;
}

static void VULKAN_INTERNAL_DestroyAccelerationStructure(
    VulkanRenderer *renderer,
    VulkanAccelerationStructure *as)
{
    if (as == NULL) {
        return;
    }
    if (as->handle != VK_NULL_HANDLE && renderer->vkDestroyAccelerationStructureKHR != NULL) {
        renderer->vkDestroyAccelerationStructureKHR(renderer->logicalDevice, as->handle, NULL);
        as->handle = VK_NULL_HANDLE;
    }
    if (as->backingBuffer != NULL) {
        VULKAN_INTERNAL_DestroyBuffer(renderer, as->backingBuffer);
        as->backingBuffer = NULL;
    }
    SDL_free(as);
}

static bool VULKAN_GetAccelerationStructureBuildSizes(
    SDL_GPURenderer *driverData,
    const SDL_GPUAccelerationStructureBuildInfo *buildinfo,
    SDL_GPUAccelerationStructureSizes *sizes)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    if (!renderer->supportsRayTracing) {
        SET_STRING_ERROR_AND_RETURN("Inline ray tracing is not supported by this Vulkan device", false);
    }

    VkAccelerationStructureBuildGeometryInfoKHR vkBuildInfo;
    SDL_zero(vkBuildInfo);
    vkBuildInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    vkBuildInfo.type = (buildinfo->type == SDL_GPU_ACCELERATIONSTRUCTURETYPE_BOTTOM_LEVEL)
        ? VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR
        : VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    vkBuildInfo.flags = SDLToVk_ASBuildFlags(buildinfo->flags);
    vkBuildInfo.mode = (buildinfo->mode == SDL_GPU_ACCELERATIONSTRUCTUREBUILDMODE_UPDATE)
        ? VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR
        : VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;

    VkAccelerationStructureBuildSizesInfoKHR vkSizes;
    SDL_zero(vkSizes);
    vkSizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;

    if (buildinfo->type == SDL_GPU_ACCELERATIONSTRUCTURETYPE_BOTTOM_LEVEL) {
        const Uint32 count = buildinfo->num_geometries;
        VkAccelerationStructureGeometryKHR *vkGeoms = NULL;
        Uint32 *maxPrimCounts = NULL;
        if (count > 0) {
            vkGeoms = (VkAccelerationStructureGeometryKHR *)SDL_calloc(count, sizeof(VkAccelerationStructureGeometryKHR));
            maxPrimCounts = (Uint32 *)SDL_calloc(count, sizeof(Uint32));
            if (vkGeoms == NULL || maxPrimCounts == NULL) {
                SDL_free(vkGeoms);
                SDL_free(maxPrimCounts);
                return false;
            }
            for (Uint32 i = 0; i < count; i += 1) {
                const SDL_GPUAccelerationStructureGeometryTriangles *src = &buildinfo->geometries[i];
                vkGeoms[i].sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
                vkGeoms[i].geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
                vkGeoms[i].flags = SDLToVk_ASGeometryFlags(src->flags);
                vkGeoms[i].geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
                vkGeoms[i].geometry.triangles.vertexFormat = SDLToVK_VertexFormat[src->vertex_format];
                vkGeoms[i].geometry.triangles.vertexStride = src->vertex_stride;
                vkGeoms[i].geometry.triangles.maxVertex = (src->vertex_count > 0) ? (src->vertex_count - 1) : 0;
                if (src->index_count > 0) {
                    vkGeoms[i].geometry.triangles.indexType =
                        (src->index_element_size == SDL_GPU_INDEXELEMENTSIZE_16BIT) ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
                    maxPrimCounts[i] = src->index_count / 3;
                } else {
                    vkGeoms[i].geometry.triangles.indexType = VK_INDEX_TYPE_NONE_KHR;
                    maxPrimCounts[i] = src->vertex_count / 3;
                }
            }
        }
        vkBuildInfo.geometryCount = count;
        vkBuildInfo.pGeometries = vkGeoms;

        renderer->vkGetAccelerationStructureBuildSizesKHR(
            renderer->logicalDevice,
            VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
            &vkBuildInfo,
            maxPrimCounts,
            &vkSizes);

        SDL_free(vkGeoms);
        SDL_free(maxPrimCounts);
    } else {
        VkAccelerationStructureGeometryKHR vkGeom;
        SDL_zero(vkGeom);
        vkGeom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
        vkGeom.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
        vkGeom.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
        vkGeom.geometry.instances.arrayOfPointers = VK_FALSE;

        Uint32 maxInstances = buildinfo->num_instances;
        vkBuildInfo.geometryCount = 1;
        vkBuildInfo.pGeometries = &vkGeom;

        renderer->vkGetAccelerationStructureBuildSizesKHR(
            renderer->logicalDevice,
            VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
            &vkBuildInfo,
            &maxInstances,
            &vkSizes);
    }

    sizes->acceleration_structure_size = (Uint64)vkSizes.accelerationStructureSize;
    sizes->build_scratch_size = (Uint64)vkSizes.buildScratchSize;
    sizes->update_scratch_size = (Uint64)vkSizes.updateScratchSize;
    return true;
}

static SDL_GPUAccelerationStructure *VULKAN_CreateAccelerationStructure(
    SDL_GPURenderer *driverData,
    const SDL_GPUAccelerationStructureCreateInfo *createinfo)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    if (!renderer->supportsRayTracing) {
        SET_STRING_ERROR_AND_RETURN("Inline ray tracing is not supported by this Vulkan device", NULL);
    }

    const char *debugName = (renderer->debugMode &&
                             SDL_HasProperty(createinfo->props, SDL_PROP_GPU_ACCELERATIONSTRUCTURE_CREATE_NAME_STRING))
        ? SDL_GetStringProperty(createinfo->props, SDL_PROP_GPU_ACCELERATIONSTRUCTURE_CREATE_NAME_STRING, NULL)
        : NULL;

    VulkanBuffer *backingBuffer = VULKAN_INTERNAL_CreateAccelerationStructureBackingBuffer(
        renderer,
        (VkDeviceSize)createinfo->size,
        debugName);
    if (backingBuffer == NULL) {
        return NULL;
    }

    VkAccelerationStructureCreateInfoKHR vkCreateInfo;
    SDL_zero(vkCreateInfo);
    vkCreateInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
    vkCreateInfo.buffer = backingBuffer->buffer;
    vkCreateInfo.offset = 0;
    vkCreateInfo.size = (VkDeviceSize)createinfo->size;
    vkCreateInfo.type = (createinfo->type == SDL_GPU_ACCELERATIONSTRUCTURETYPE_BOTTOM_LEVEL)
        ? VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR
        : VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;

    VkAccelerationStructureKHR handle = VK_NULL_HANDLE;
    VkResult vulkanResult = renderer->vkCreateAccelerationStructureKHR(
        renderer->logicalDevice,
        &vkCreateInfo,
        NULL,
        &handle);
    if (vulkanResult != VK_SUCCESS) {
        VULKAN_INTERNAL_DestroyBuffer(renderer, backingBuffer);
        CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkCreateAccelerationStructureKHR, NULL);
    }

    VkAccelerationStructureDeviceAddressInfoKHR addrInfo;
    SDL_zero(addrInfo);
    addrInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
    addrInfo.accelerationStructure = handle;
    VkDeviceAddress deviceAddress = renderer->vkGetAccelerationStructureDeviceAddressKHR(
        renderer->logicalDevice,
        &addrInfo);

    VulkanAccelerationStructure *as =
        (VulkanAccelerationStructure *)SDL_calloc(1, sizeof(VulkanAccelerationStructure));
    if (as == NULL) {
        renderer->vkDestroyAccelerationStructureKHR(renderer->logicalDevice, handle, NULL);
        VULKAN_INTERNAL_DestroyBuffer(renderer, backingBuffer);
        return NULL;
    }

    as->header.type = createinfo->type;
    as->header.size = createinfo->size;
    as->handle = handle;
    as->backingBuffer = backingBuffer;
    as->deviceAddress = deviceAddress;
    SDL_SetAtomicInt(&as->referenceCount, 0);

    if (renderer->debugMode && renderer->supportsDebugUtils && debugName != NULL) {
        VkDebugUtilsObjectNameInfoEXT nameInfo;
        SDL_zero(nameInfo);
        nameInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT;
        nameInfo.pObjectName = debugName;
        nameInfo.objectType = VK_OBJECT_TYPE_ACCELERATION_STRUCTURE_KHR;
        nameInfo.objectHandle = (uint64_t)handle;
        renderer->vkSetDebugUtilsObjectNameEXT(renderer->logicalDevice, &nameInfo);
    }

    return (SDL_GPUAccelerationStructure *)as;
}

static void VULKAN_ReleaseAccelerationStructure(
    SDL_GPURenderer *driverData,
    SDL_GPUAccelerationStructure *accelerationStructure)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    VulkanAccelerationStructure *as = (VulkanAccelerationStructure *)accelerationStructure;

    SDL_LockMutex(renderer->disposeLock);
    EXPAND_ARRAY_IF_NEEDED(
        renderer->accelerationStructuresToDestroy,
        VulkanAccelerationStructure *,
        renderer->accelerationStructuresToDestroyCount + 1,
        renderer->accelerationStructuresToDestroyCapacity,
        renderer->accelerationStructuresToDestroyCapacity ? renderer->accelerationStructuresToDestroyCapacity * 2 : 4);
    renderer->accelerationStructuresToDestroy[renderer->accelerationStructuresToDestroyCount] = as;
    renderer->accelerationStructuresToDestroyCount += 1;
    SDL_UnlockMutex(renderer->disposeLock);
}

static void VULKAN_BeginAccelerationStructurePass(
    SDL_GPUCommandBuffer *commandBuffer)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;

    VULKAN_INTERNAL_BeginPassTimestamps(renderer, vulkanCommandBuffer);

    VkMemoryBarrier barrier;
    SDL_zero(barrier);
    barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT |
                            VK_ACCESS_SHADER_WRITE_BIT |
                            VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    barrier.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR |
                            VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR |
                            VK_ACCESS_SHADER_READ_BIT;

    renderer->vkCmdPipelineBarrier(
        vulkanCommandBuffer->commandBuffer,
        VK_PIPELINE_STAGE_TRANSFER_BIT |
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
            VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
        VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
        0,
        1,
        &barrier,
        0,
        NULL,
        0,
        NULL);

    vulkanCommandBuffer->asPassHasPendingWrite = false;
    vulkanCommandBuffer->asPassScratchRangeCount = 0;
    vulkanCommandBuffer->asPassWrittenBlasCount = 0;
}

static inline Uint32 VULKAN_INTERNAL_HashPointer(const void *ptr)
{
    Uint64 x = (Uint64)(uintptr_t)ptr;
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    return (Uint32)x;
}

static void VULKAN_INTERNAL_EmitASBuildBarrier(
    VulkanRenderer *renderer,
    VulkanCommandBuffer *vulkanCommandBuffer)
{
    VkMemoryBarrier barrier;
    SDL_zero(barrier);
    barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    barrier.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    barrier.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR |
                            VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    renderer->vkCmdPipelineBarrier(
        vulkanCommandBuffer->commandBuffer,
        VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
        VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
        0,
        1,
        &barrier,
        0,
        NULL,
        0,
        NULL);
    vulkanCommandBuffer->asPassScratchRangeCount = 0;
    vulkanCommandBuffer->asPassWrittenBlasCount = 0;
}

// Returns 1 if inserted, 0 if already present, -1 on allocation failure.
static int VULKAN_INTERNAL_InsertTrackedBlasHash(
    VulkanAccelerationStructure ***tablePtr,
    Uint32 *capacityPtr,
    Uint32 *countPtr,
    bool *heapAllocatedPtr,
    VulkanAccelerationStructure *blas)
{
    Uint32 capacity = *capacityPtr;
    VulkanAccelerationStructure **table = *tablePtr;

    if ((*countPtr + 1) * 2 > capacity) {
        const Uint32 newCap = capacity * 2;
        VulkanAccelerationStructure **newTable =
            (VulkanAccelerationStructure **)SDL_calloc(newCap, sizeof(VulkanAccelerationStructure *));
        if (newTable == NULL) {
            return -1;
        }
        const Uint32 newMask = newCap - 1;
        for (Uint32 i = 0; i < capacity; i += 1) {
            if (table[i] != NULL) {
                Uint32 slot = VULKAN_INTERNAL_HashPointer(table[i]) & newMask;
                while (newTable[slot] != NULL) {
                    slot = (slot + 1) & newMask;
                }
                newTable[slot] = table[i];
            }
        }
        if (*heapAllocatedPtr) {
            SDL_free(table);
        }
        table = newTable;
        capacity = newCap;
        *tablePtr = table;
        *capacityPtr = capacity;
        *heapAllocatedPtr = true;
    }

    const Uint32 mask = capacity - 1;
    Uint32 slot = VULKAN_INTERNAL_HashPointer(blas) & mask;
    while (table[slot] != NULL) {
        if (table[slot] == blas) {
            return 0;
        }
        slot = (slot + 1) & mask;
    }
    table[slot] = blas;
    *countPtr += 1;
    return 1;
}

static bool VULKAN_BuildAccelerationStructure(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_GPUAccelerationStructureBuildInfo *buildinfo,
    SDL_GPUAccelerationStructure *src,
    SDL_GPUAccelerationStructure *dst,
    SDL_GPUBuffer *scratchBuffer,
    Uint64 scratchOffset)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;
    VulkanAccelerationStructure *dstAS = (VulkanAccelerationStructure *)dst;
    VulkanAccelerationStructure *srcAS = (VulkanAccelerationStructure *)(src != NULL ? src : dst);
    VulkanBuffer *vkScratch = (scratchBuffer != NULL) ? ((VulkanBufferContainer *)scratchBuffer)->activeBuffer : NULL;

    VkAccelerationStructureBuildGeometryInfoKHR vkBuildInfo;
    SDL_zero(vkBuildInfo);
    vkBuildInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    vkBuildInfo.type = (buildinfo->type == SDL_GPU_ACCELERATIONSTRUCTURETYPE_BOTTOM_LEVEL)
        ? VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR
        : VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    vkBuildInfo.flags = SDLToVk_ASBuildFlags(buildinfo->flags);
    vkBuildInfo.mode = (buildinfo->mode == SDL_GPU_ACCELERATIONSTRUCTUREBUILDMODE_UPDATE)
        ? VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR
        : VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    vkBuildInfo.srcAccelerationStructure =
        (buildinfo->mode == SDL_GPU_ACCELERATIONSTRUCTUREBUILDMODE_UPDATE) ? srcAS->handle : VK_NULL_HANDLE;
    vkBuildInfo.dstAccelerationStructure = dstAS->handle;
    if (vkScratch != NULL) {
        vkBuildInfo.scratchData.deviceAddress =
            VULKAN_INTERNAL_GetBufferDeviceAddress(renderer, vkScratch->buffer) + scratchOffset;
        VULKAN_INTERNAL_TrackBuffer(vulkanCommandBuffer, vkScratch);
    }

    VULKAN_INTERNAL_TrackAccelerationStructure(vulkanCommandBuffer, dstAS);
    if (srcAS != dstAS) {
        VULKAN_INTERNAL_TrackAccelerationStructure(vulkanCommandBuffer, srcAS);
    }

    if (buildinfo->type == SDL_GPU_ACCELERATIONSTRUCTURETYPE_BOTTOM_LEVEL) {
        const Uint32 count = buildinfo->num_geometries;
        VkAccelerationStructureGeometryKHR stackGeoms[16];
        VkAccelerationStructureBuildRangeInfoKHR stackRanges[16];
        Uint32 stackPrimCounts[16];
        VkAccelerationStructureGeometryKHR *vkGeoms = NULL;
        VkAccelerationStructureBuildRangeInfoKHR *vkRanges = NULL;
        Uint32 *maxPrimCounts = NULL;
        bool heapGeoms = false;

        if (count > 0) {
            if (count <= SDL_arraysize(stackGeoms)) {
                vkGeoms = stackGeoms;
                vkRanges = stackRanges;
                maxPrimCounts = stackPrimCounts;
                SDL_memset(vkGeoms, 0, count * sizeof(*vkGeoms));
                SDL_memset(vkRanges, 0, count * sizeof(*vkRanges));
            } else {
                vkGeoms = (VkAccelerationStructureGeometryKHR *)SDL_calloc(count, sizeof(VkAccelerationStructureGeometryKHR));
                vkRanges = (VkAccelerationStructureBuildRangeInfoKHR *)SDL_calloc(count, sizeof(VkAccelerationStructureBuildRangeInfoKHR));
                maxPrimCounts = (Uint32 *)SDL_calloc(count, sizeof(Uint32));
                heapGeoms = true;
                if (vkGeoms == NULL || vkRanges == NULL || maxPrimCounts == NULL) {
                    SDL_free(vkGeoms);
                    SDL_free(vkRanges);
                    SDL_free(maxPrimCounts);
                    return false;
                }
            }
            for (Uint32 i = 0; i < count; i += 1) {
                const SDL_GPUAccelerationStructureGeometryTriangles *g = &buildinfo->geometries[i];
                VulkanBuffer *vb = ((VulkanBufferContainer *)g->vertex_buffer)->activeBuffer;
                VULKAN_INTERNAL_TrackBuffer(vulkanCommandBuffer, vb);

                vkGeoms[i].sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
                vkGeoms[i].geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
                vkGeoms[i].flags = SDLToVk_ASGeometryFlags(g->flags);
                vkGeoms[i].geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
                vkGeoms[i].geometry.triangles.vertexFormat = SDLToVK_VertexFormat[g->vertex_format];
                vkGeoms[i].geometry.triangles.vertexData.deviceAddress =
                    VULKAN_INTERNAL_GetBufferDeviceAddress(renderer, vb->buffer) + g->vertex_offset;
                vkGeoms[i].geometry.triangles.vertexStride = g->vertex_stride;
                vkGeoms[i].geometry.triangles.maxVertex = (g->vertex_count > 0) ? (g->vertex_count - 1) : 0;

                if (g->index_count > 0) {
                    VulkanBuffer *ib = ((VulkanBufferContainer *)g->index_buffer)->activeBuffer;
                    VULKAN_INTERNAL_TrackBuffer(vulkanCommandBuffer, ib);
                    vkGeoms[i].geometry.triangles.indexType =
                        (g->index_element_size == SDL_GPU_INDEXELEMENTSIZE_16BIT) ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
                    vkGeoms[i].geometry.triangles.indexData.deviceAddress =
                        VULKAN_INTERNAL_GetBufferDeviceAddress(renderer, ib->buffer) + g->index_offset;
                    vkRanges[i].primitiveCount = g->index_count / 3;
                } else {
                    vkGeoms[i].geometry.triangles.indexType = VK_INDEX_TYPE_NONE_KHR;
                    vkRanges[i].primitiveCount = g->vertex_count / 3;
                }
                maxPrimCounts[i] = vkRanges[i].primitiveCount;
            }
        }
        vkBuildInfo.geometryCount = count;
        vkBuildInfo.pGeometries = vkGeoms;

        Uint64 scratchSize = 0;
        if (vkScratch != NULL) {
            VkAccelerationStructureBuildSizesInfoKHR vkSizes;
            SDL_zero(vkSizes);
            vkSizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
            renderer->vkGetAccelerationStructureBuildSizesKHR(
                renderer->logicalDevice,
                VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
                &vkBuildInfo,
                maxPrimCounts,
                &vkSizes);
            scratchSize = (buildinfo->mode == SDL_GPU_ACCELERATIONSTRUCTUREBUILDMODE_UPDATE)
                ? (Uint64)vkSizes.updateScratchSize
                : (Uint64)vkSizes.buildScratchSize;
            if (scratchSize == 0 && scratchOffset < (Uint64)vkScratch->size) {
                scratchSize = (Uint64)vkScratch->size - scratchOffset;
            }
        }

        if (vulkanCommandBuffer->asPassHasPendingWrite) {
            bool needsBarrier = false;
            if (vulkanCommandBuffer->asPassWrittenBlasCount >= SDL_arraysize(vulkanCommandBuffer->asPassWrittenBlases) ||
                vulkanCommandBuffer->asPassScratchRangeCount >= SDL_arraysize(vulkanCommandBuffer->asPassScratchRanges)) {
                needsBarrier = true;
            }
            if (!needsBarrier) {
                for (Uint32 i = 0; i < vulkanCommandBuffer->asPassWrittenBlasCount; i += 1) {
                    if (vulkanCommandBuffer->asPassWrittenBlases[i] == dstAS ||
                        vulkanCommandBuffer->asPassWrittenBlases[i] == srcAS) {
                        needsBarrier = true;
                        break;
                    }
                }
            }
            if (!needsBarrier && vkScratch != NULL) {
                if (scratchSize == 0) {
                    needsBarrier = true;
                } else {
                    const Uint64 reqEnd = (scratchOffset <= UINT64_MAX - scratchSize)
                        ? (scratchOffset + scratchSize)
                        : UINT64_MAX;
                    for (Uint32 i = 0; i < vulkanCommandBuffer->asPassScratchRangeCount; i += 1) {
                        if (vulkanCommandBuffer->asPassScratchRanges[i].buffer == vkScratch->buffer) {
                            const Uint64 rStart = vulkanCommandBuffer->asPassScratchRanges[i].offset;
                            const Uint64 rSize = vulkanCommandBuffer->asPassScratchRanges[i].size;
                            const Uint64 rEnd = (rStart <= UINT64_MAX - rSize) ? (rStart + rSize) : UINT64_MAX;
                            if (rStart < reqEnd && scratchOffset < rEnd) {
                                needsBarrier = true;
                                break;
                            }
                        }
                    }
                }
            }
            if (needsBarrier) {
                VULKAN_INTERNAL_EmitASBuildBarrier(renderer, vulkanCommandBuffer);
            }
        }

        const VkAccelerationStructureBuildRangeInfoKHR *pRanges = vkRanges;
        renderer->vkCmdBuildAccelerationStructuresKHR(
            vulkanCommandBuffer->commandBuffer,
            1,
            &vkBuildInfo,
            &pRanges);

        if (vkScratch != NULL && scratchSize > 0 &&
            vulkanCommandBuffer->asPassScratchRangeCount < SDL_arraysize(vulkanCommandBuffer->asPassScratchRanges)) {
            const Uint32 idx = vulkanCommandBuffer->asPassScratchRangeCount;
            vulkanCommandBuffer->asPassScratchRanges[idx].buffer = vkScratch->buffer;
            vulkanCommandBuffer->asPassScratchRanges[idx].offset = scratchOffset;
            vulkanCommandBuffer->asPassScratchRanges[idx].size = scratchSize;
            vulkanCommandBuffer->asPassScratchRangeCount += 1;
        }
        if (vulkanCommandBuffer->asPassWrittenBlasCount < SDL_arraysize(vulkanCommandBuffer->asPassWrittenBlases)) {
            vulkanCommandBuffer->asPassWrittenBlases[vulkanCommandBuffer->asPassWrittenBlasCount] = dstAS;
            vulkanCommandBuffer->asPassWrittenBlasCount += 1;
        }

        if (heapGeoms) {
            SDL_free(vkGeoms);
            SDL_free(vkRanges);
            SDL_free(maxPrimCounts);
        }
    } else {
        if (vulkanCommandBuffer->asPassHasPendingWrite) {
            VULKAN_INTERNAL_EmitASBuildBarrier(renderer, vulkanCommandBuffer);
        }

        VkDeviceAddress instanceAddr = 0;
        if (buildinfo->num_instances > 0) {
            const VkDeviceSize stagingSize =
                (VkDeviceSize)buildinfo->num_instances * sizeof(VkAccelerationStructureInstanceKHR);
            RESERVE_ARRAY_SLOT_OR_RETURN_FALSE(
                vulkanCommandBuffer->transientRTStagingBuffers,
                vulkanCommandBuffer->transientRTStagingBufferCount,
                vulkanCommandBuffer->transientRTStagingBufferCapacity);
            VulkanBuffer *staging = VULKAN_INTERNAL_AcquireRTStagingBuffer(
                renderer,
                stagingSize);
            if (staging == NULL) {
                return false;
            }
            vulkanCommandBuffer->transientRTStagingBuffers[vulkanCommandBuffer->transientRTStagingBufferCount] = staging;
            vulkanCommandBuffer->transientRTStagingBufferCount += 1;

            // O(1) BLAS deduplication hash table seeded with currently tracked AS entries
            // so TLAS builds avoid O(instances * uniqueBLASes) scans in TRACK_RESOURCE.
            VulkanAccelerationStructure *stackHash[1024];
            SDL_zeroa(stackHash);
            VulkanAccelerationStructure **hashTable = stackHash;
            Uint32 hashCapacity = SDL_arraysize(stackHash);
            Uint32 hashCount = 0;
            bool hashHeapAllocated = false;
            bool hashOk = true;

            for (Sint32 i = 0; i < vulkanCommandBuffer->usedAccelerationStructureCount; i += 1) {
                VulkanAccelerationStructure *existing = vulkanCommandBuffer->usedAccelerationStructures[i];
                if (VULKAN_INTERNAL_InsertTrackedBlasHash(&hashTable, &hashCapacity, &hashCount, &hashHeapAllocated, existing) < 0) {
                    hashOk = false;
                    break;
                }
            }

            VkAccelerationStructureInstanceKHR *dstInsts =
                (VkAccelerationStructureInstanceKHR *)VULKAN_INTERNAL_GetMappedPointer(staging->usedRegion);
            VulkanAccelerationStructure *lastTrackedBlas = NULL;
            for (Uint32 i = 0; i < buildinfo->num_instances; i += 1) {
                const SDL_GPUAccelerationStructureInstance *inst = &buildinfo->instances[i];
                VulkanAccelerationStructure *blas = (VulkanAccelerationStructure *)inst->blas;
                if (blas != lastTrackedBlas) {
                    if (hashOk) {
                        const int ins = VULKAN_INTERNAL_InsertTrackedBlasHash(
                            &hashTable, &hashCapacity, &hashCount, &hashHeapAllocated, blas);
                        if (ins < 0) {
                            hashOk = false;
                            VULKAN_INTERNAL_TrackAccelerationStructure(vulkanCommandBuffer, blas);
                        } else if (ins > 0) {
                            if (vulkanCommandBuffer->usedAccelerationStructureCount == vulkanCommandBuffer->usedAccelerationStructureCapacity) {
                                const Sint32 newCap = (vulkanCommandBuffer->usedAccelerationStructureCapacity > 0)
                                    ? (vulkanCommandBuffer->usedAccelerationStructureCapacity * 2)
                                    : 64;
                                VulkanAccelerationStructure **resized = (VulkanAccelerationStructure **)SDL_realloc(
                                    vulkanCommandBuffer->usedAccelerationStructures,
                                    (size_t)newCap * sizeof(VulkanAccelerationStructure *));
                                if (resized == NULL) {
                                    if (hashHeapAllocated) {
                                        SDL_free(hashTable);
                                    }
                                    return false;
                                }
                                vulkanCommandBuffer->usedAccelerationStructures = resized;
                                vulkanCommandBuffer->usedAccelerationStructureCapacity = newCap;
                            }
                            vulkanCommandBuffer->usedAccelerationStructures[vulkanCommandBuffer->usedAccelerationStructureCount] = blas;
                            vulkanCommandBuffer->usedAccelerationStructureCount += 1;
                            SDL_AtomicIncRef(&blas->referenceCount);
                        }
                    } else {
                        VULKAN_INTERNAL_TrackAccelerationStructure(vulkanCommandBuffer, blas);
                    }
                    lastTrackedBlas = blas;
                }

                SDL_zero(dstInsts[i]);
                SDL_memcpy(dstInsts[i].transform.matrix, inst->transform, sizeof(inst->transform));
                dstInsts[i].instanceCustomIndex = inst->instance_id & 0xFFFFFFu;
                dstInsts[i].mask = inst->mask;
                dstInsts[i].instanceShaderBindingTableRecordOffset = 0;
                dstInsts[i].flags = SDLToVk_ASInstanceFlags(inst->flags);
                dstInsts[i].accelerationStructureReference = blas->deviceAddress;
            }
            if (hashHeapAllocated) {
                SDL_free(hashTable);
            }
            if (!VULKAN_INTERNAL_FlushBufferRange(renderer, staging->usedRegion, 0, stagingSize)) {
                return false;
            }
            instanceAddr = VULKAN_INTERNAL_GetBufferDeviceAddress(renderer, staging->buffer);
        }

        VkAccelerationStructureGeometryKHR vkGeom;
        SDL_zero(vkGeom);
        vkGeom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
        vkGeom.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
        vkGeom.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
        vkGeom.geometry.instances.arrayOfPointers = VK_FALSE;
        vkGeom.geometry.instances.data.deviceAddress = instanceAddr;

        VkAccelerationStructureBuildRangeInfoKHR vkRange;
        SDL_zero(vkRange);
        vkRange.primitiveCount = buildinfo->num_instances;

        vkBuildInfo.geometryCount = 1;
        vkBuildInfo.pGeometries = &vkGeom;
        const VkAccelerationStructureBuildRangeInfoKHR *pRange = &vkRange;

        renderer->vkCmdBuildAccelerationStructuresKHR(
            vulkanCommandBuffer->commandBuffer,
            1,
            &vkBuildInfo,
            &pRange);

        if (vkScratch != NULL && scratchOffset < (Uint64)vkScratch->size) {
            vulkanCommandBuffer->asPassScratchRanges[0].buffer = vkScratch->buffer;
            vulkanCommandBuffer->asPassScratchRanges[0].offset = scratchOffset;
            vulkanCommandBuffer->asPassScratchRanges[0].size = (Uint64)vkScratch->size - scratchOffset;
            vulkanCommandBuffer->asPassScratchRangeCount = 1;
        }
        vulkanCommandBuffer->asPassWrittenBlases[0] = dstAS;
        vulkanCommandBuffer->asPassWrittenBlasCount = 1;
    }

    vulkanCommandBuffer->asPassHasPendingWrite = true;
    return true;
}

static void VULKAN_CopyAccelerationStructure(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUAccelerationStructure *src,
    SDL_GPUAccelerationStructure *dst,
    SDL_GPUAccelerationStructureCopyMode mode)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;
    VulkanAccelerationStructure *srcAS = (VulkanAccelerationStructure *)src;
    VulkanAccelerationStructure *dstAS = (VulkanAccelerationStructure *)dst;

    if (vulkanCommandBuffer->asPassHasPendingWrite) {
        VULKAN_INTERNAL_EmitASBuildBarrier(renderer, vulkanCommandBuffer);
    }

    VULKAN_INTERNAL_TrackAccelerationStructure(vulkanCommandBuffer, srcAS);
    VULKAN_INTERNAL_TrackAccelerationStructure(vulkanCommandBuffer, dstAS);

    VkCopyAccelerationStructureInfoKHR copyInfo;
    SDL_zero(copyInfo);
    copyInfo.sType = VK_STRUCTURE_TYPE_COPY_ACCELERATION_STRUCTURE_INFO_KHR;
    copyInfo.src = srcAS->handle;
    copyInfo.dst = dstAS->handle;
    copyInfo.mode = (mode == SDL_GPU_ACCELERATIONSTRUCTURECOPYMODE_COMPACT)
        ? VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR
        : VK_COPY_ACCELERATION_STRUCTURE_MODE_CLONE_KHR;

    renderer->vkCmdCopyAccelerationStructureKHR(vulkanCommandBuffer->commandBuffer, &copyInfo);
    vulkanCommandBuffer->asPassWrittenBlases[0] = dstAS;
    vulkanCommandBuffer->asPassWrittenBlasCount = 1;
    vulkanCommandBuffer->asPassHasPendingWrite = true;
}

static bool VULKAN_INTERNAL_AcquireASCompactionQuerySlot(
    VulkanRenderer *renderer,
    VulkanCommandBuffer *commandBuffer,
    VkQueryPool *outPool,
    Uint32 *outIndex)
{
    if (commandBuffer->asCompactionActivePoolIndex < commandBuffer->asCompactionQueryPoolCount &&
        commandBuffer->asCompactionNextQueryIndex >=
            commandBuffer->asCompactionQueryPoolCapacities[commandBuffer->asCompactionActivePoolIndex]) {
        commandBuffer->asCompactionActivePoolIndex += 1;
        commandBuffer->asCompactionNextQueryIndex = 0;
    }

    if (commandBuffer->asCompactionActivePoolIndex >= commandBuffer->asCompactionQueryPoolCount) {
        Uint32 newQueryCount = 64;
        if (commandBuffer->asCompactionQueryPoolCount > 0) {
            const Uint32 prevCount = commandBuffer->asCompactionQueryPoolCapacities[commandBuffer->asCompactionQueryPoolCount - 1];
            newQueryCount = (prevCount < 2048u) ? (prevCount * 2u) : 4096u;
        }

        if (commandBuffer->asCompactionQueryPoolCount >= commandBuffer->asCompactionQueryPoolCapacity) {
            const Uint32 newCap = commandBuffer->asCompactionQueryPoolCapacity
                ? (commandBuffer->asCompactionQueryPoolCapacity * 2u)
                : 4u;
            VkQueryPool *newPools = (VkQueryPool *)SDL_realloc(
                commandBuffer->asCompactionQueryPools,
                (size_t)newCap * sizeof(VkQueryPool));
            if (newPools == NULL) {
                return false;
            }
            commandBuffer->asCompactionQueryPools = newPools;
            Uint32 *newCaps = (Uint32 *)SDL_realloc(
                commandBuffer->asCompactionQueryPoolCapacities,
                (size_t)newCap * sizeof(Uint32));
            if (newCaps == NULL) {
                return false;
            }
            commandBuffer->asCompactionQueryPoolCapacities = newCaps;
            commandBuffer->asCompactionQueryPoolCapacity = newCap;
        }

        VkQueryPoolCreateInfo poolInfo;
        SDL_zero(poolInfo);
        poolInfo.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
        poolInfo.queryType = VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR;
        poolInfo.queryCount = newQueryCount;

        VkQueryPool newPool = VK_NULL_HANDLE;
        VkResult vkResult = renderer->vkCreateQueryPool(
            renderer->logicalDevice,
            &poolInfo,
            NULL,
            &newPool);
        CHECK_VULKAN_ERROR_AND_RETURN(vkResult, vkCreateQueryPool, false);

        const Uint32 poolIdx = commandBuffer->asCompactionQueryPoolCount;
        commandBuffer->asCompactionQueryPools[poolIdx] = newPool;
        commandBuffer->asCompactionQueryPoolCapacities[poolIdx] = newQueryCount;
        commandBuffer->asCompactionQueryPoolCount += 1;
        commandBuffer->asCompactionActivePoolIndex = poolIdx;
        commandBuffer->asCompactionNextQueryIndex = 0;
    }

    *outPool = commandBuffer->asCompactionQueryPools[commandBuffer->asCompactionActivePoolIndex];
    *outIndex = commandBuffer->asCompactionNextQueryIndex;
    commandBuffer->asCompactionNextQueryIndex += 1;
    return true;
}

static bool VULKAN_WriteAccelerationStructureCompactedSize(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUAccelerationStructure *source,
    SDL_GPUBuffer *dstBuffer,
    Uint32 dstOffset)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;
    VulkanAccelerationStructure *srcAS = (VulkanAccelerationStructure *)source;
    VulkanBuffer *dstVkBuffer = ((VulkanBufferContainer *)dstBuffer)->activeBuffer;

    if (!renderer->supportsRayTracingCompaction ||
        renderer->vkCmdWriteAccelerationStructuresPropertiesKHR == NULL ||
        renderer->vkCmdCopyQueryPoolResults == NULL) {
        return SDL_SetError("Vulkan acceleration structure compaction query is not supported on this device");
    }

    VkQueryPool queryPool = VK_NULL_HANDLE;
    Uint32 queryIndex = 0;
    if (!VULKAN_INTERNAL_AcquireASCompactionQuerySlot(renderer, vulkanCommandBuffer, &queryPool, &queryIndex)) {
        return false;
    }

    if (vulkanCommandBuffer->asPassHasPendingWrite) {
        VULKAN_INTERNAL_EmitASBuildBarrier(renderer, vulkanCommandBuffer);
        vulkanCommandBuffer->asPassHasPendingWrite = false;
    }

    VULKAN_INTERNAL_TrackAccelerationStructure(vulkanCommandBuffer, srcAS);
    VULKAN_INTERNAL_TrackBuffer(vulkanCommandBuffer, dstVkBuffer);
    VULKAN_INTERNAL_TrackBufferMemory(vulkanCommandBuffer, dstVkBuffer);

    renderer->vkCmdResetQueryPool(
        vulkanCommandBuffer->commandBuffer,
        queryPool,
        queryIndex,
        1);

    renderer->vkCmdWriteAccelerationStructuresPropertiesKHR(
        vulkanCommandBuffer->commandBuffer,
        1,
        &srcAS->handle,
        VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR,
        queryPool,
        queryIndex);

    VULKAN_INTERNAL_BufferTransitionFromDefaultUsage(
        renderer,
        vulkanCommandBuffer,
        VULKAN_BUFFER_USAGE_MODE_COPY_DESTINATION,
        dstVkBuffer);

    renderer->vkCmdCopyQueryPoolResults(
        vulkanCommandBuffer->commandBuffer,
        queryPool,
        queryIndex,
        1,
        dstVkBuffer->buffer,
        (VkDeviceSize)dstOffset,
        (VkDeviceSize)sizeof(Uint64),
        VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);

    VULKAN_INTERNAL_BufferTransitionToDefaultUsage(
        renderer,
        vulkanCommandBuffer,
        VULKAN_BUFFER_USAGE_MODE_COPY_DESTINATION,
        dstVkBuffer);

    return true;
}

static void VULKAN_EndAccelerationStructurePass(
    SDL_GPUCommandBuffer *commandBuffer)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;

    VkMemoryBarrier barrier;
    SDL_zero(barrier);
    barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    barrier.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    barrier.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR |
                            VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR |
                            VK_ACCESS_SHADER_READ_BIT;

    renderer->vkCmdPipelineBarrier(
        vulkanCommandBuffer->commandBuffer,
        VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
            VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
        0,
        1,
        &barrier,
        0,
        NULL,
        0,
        NULL);

    vulkanCommandBuffer->asPassHasPendingWrite = false;
    vulkanCommandBuffer->asPassScratchRangeCount = 0;
    vulkanCommandBuffer->asPassWrittenBlasCount = 0;

    VULKAN_INTERNAL_EndPassTimestamps(renderer, vulkanCommandBuffer);
}

static void VULKAN_BindComputeAccelerationStructures(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 firstSlot,
    SDL_GPUAccelerationStructure *const *accelerationStructures,
    Uint32 numBindings)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    for (Uint32 i = 0; i < numBindings; i += 1) {
        VulkanAccelerationStructure *as = (VulkanAccelerationStructure *)accelerationStructures[i];
        VULKAN_INTERNAL_TrackAccelerationStructure(vulkanCommandBuffer, as);
        if (vulkanCommandBuffer->computeAccelerationStructureBindings[firstSlot + i] != as->handle) {
            vulkanCommandBuffer->computeAccelerationStructureBindings[firstSlot + i] = as->handle;
            vulkanCommandBuffer->needNewComputeReadOnlyDescriptorSet = true;
        }
    }
}

static void VULKAN_INTERNAL_ReturnFenceToPool(
    VulkanRenderer *renderer,
    VulkanFenceHandle *fenceHandle)
{
    SDL_LockMutex(renderer->fencePool.lock);

    if (fenceHandle->timingSlot != NULL) {
        VULKAN_INTERNAL_ReturnTimingSlotLocked(renderer, fenceHandle->timingSlot);
        fenceHandle->timingSlot = NULL;
    }
    fenceHandle->timingEnabled = false;

    EXPAND_ARRAY_IF_NEEDED(
        renderer->fencePool.availableFences,
        VulkanFenceHandle *,
        renderer->fencePool.availableFenceCount + 1,
        renderer->fencePool.availableFenceCapacity,
        renderer->fencePool.availableFenceCapacity * 2);

    renderer->fencePool.availableFences[renderer->fencePool.availableFenceCount] = fenceHandle;
    renderer->fencePool.availableFenceCount += 1;

    SDL_UnlockMutex(renderer->fencePool.lock);
}

static void VULKAN_ReleaseFence(
    SDL_GPURenderer *driverData,
    SDL_GPUFence *fence)
{
    VulkanFenceHandle *handle = (VulkanFenceHandle *)fence;

    if (SDL_AtomicDecRef(&handle->referenceCount)) {
        VULKAN_INTERNAL_ReturnFenceToPool((VulkanRenderer *)driverData, handle);
    }
}

static WindowData *VULKAN_INTERNAL_FetchWindowData(
    SDL_Window *window)
{
    SDL_PropertiesID properties = SDL_GetWindowProperties(window);
    return (WindowData *)SDL_GetPointerProperty(properties, WINDOW_PROPERTY_DATA, NULL);
}

static bool VULKAN_INTERNAL_OnWindowResize(void *userdata, SDL_Event *e)
{
    SDL_Window *w = (SDL_Window *)userdata;
    WindowData *data;
    if (e->type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED && e->window.windowID == SDL_GetWindowID(w)) {
        data = VULKAN_INTERNAL_FetchWindowData(w);
        data->needsSwapchainRecreate = true;
        data->swapchainCreateWidth = e->window.data1;
        data->swapchainCreateHeight = e->window.data2;
    }

    return true;
}

static bool VULKAN_SupportsSwapchainComposition(
    SDL_GPURenderer *driverData,
    SDL_Window *window,
    SDL_GPUSwapchainComposition swapchainComposition)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    WindowData *windowData = VULKAN_INTERNAL_FetchWindowData(window);
    VkSurfaceKHR surface;
    SwapchainSupportDetails supportDetails;
    bool result = false;

    if (windowData == NULL) {
        SET_STRING_ERROR_AND_RETURN("Must claim window before querying swapchain composition support!", false);
    }

    surface = windowData->surface;
    if (!surface) {
        SET_STRING_ERROR_AND_RETURN("Window has no Vulkan surface", false);
    }

    if (VULKAN_INTERNAL_QuerySwapchainSupport(
            renderer,
            renderer->physicalDevice,
            surface,
            &supportDetails)) {

        result = VULKAN_INTERNAL_VerifySwapSurfaceFormat(
            SwapchainCompositionToFormat[swapchainComposition],
            SwapchainCompositionToColorSpace[swapchainComposition],
            supportDetails.formats,
            supportDetails.formatsLength);

        if (!result) {
            // Let's try again with the fallback format...
            result = VULKAN_INTERNAL_VerifySwapSurfaceFormat(
                SwapchainCompositionToFallbackFormat[swapchainComposition],
                SwapchainCompositionToColorSpace[swapchainComposition],
                supportDetails.formats,
                supportDetails.formatsLength);
        }

        SDL_free(supportDetails.formats);
        SDL_free(supportDetails.presentModes);
    }

    return result;
}

static bool VULKAN_SupportsPresentMode(
    SDL_GPURenderer *driverData,
    SDL_Window *window,
    SDL_GPUPresentMode presentMode)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    WindowData *windowData = VULKAN_INTERNAL_FetchWindowData(window);
    VkSurfaceKHR surface;
    SwapchainSupportDetails supportDetails;
    bool result = false;

    if (windowData == NULL) {
        SET_STRING_ERROR_AND_RETURN("Must claim window before querying present mode support!", false);
    }

    surface = windowData->surface;
    if (!surface) {
        SET_STRING_ERROR_AND_RETURN("Window has no Vulkan surface", false);
    }

    if (VULKAN_INTERNAL_QuerySwapchainSupport(
            renderer,
            renderer->physicalDevice,
            surface,
            &supportDetails)) {

        result = VULKAN_INTERNAL_VerifySwapPresentMode(
            SDLToVK_PresentMode[presentMode],
            supportDetails.presentModes,
            supportDetails.presentModesLength);

        SDL_free(supportDetails.formats);
        SDL_free(supportDetails.presentModes);
    }

    return result;
}

static bool VULKAN_ClaimWindow(
    SDL_GPURenderer *driverData,
    SDL_Window *window)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    WindowData *windowData = VULKAN_INTERNAL_FetchWindowData(window);

    if (windowData == NULL) {
        windowData = (WindowData *)SDL_calloc(1, sizeof(WindowData));
        if (!windowData) {
            return false;
        }
        windowData->window = window;
        windowData->renderer = renderer;
        windowData->refcount = 1;
        windowData->presentMode = SDL_GPU_PRESENTMODE_VSYNC;
        windowData->swapchainComposition = SDL_GPU_SWAPCHAINCOMPOSITION_SDR;

        // On non-Apple platforms the swapchain capability currentExtent can be different from the window,
        // so we have to query the window size.
#ifndef SDL_PLATFORM_APPLE
        int w, h;
        SDL_SyncWindow(window);
        SDL_GetWindowSizeInPixels(window, &w, &h);
        windowData->swapchainCreateWidth = w;
        windowData->swapchainCreateHeight = h;
#endif

        SDL_VideoDevice *videoDevice = SDL_GetVideoDevice();
        if (!videoDevice) {
            SDL_free(windowData);
            return SDL_SetError("No video device found");
        }

        if (!videoDevice->Vulkan_CreateSurface) {
            SDL_free(windowData);
            return SDL_SetError("Video device does not implement Vulkan_CreateSurface");
        }

        // Each window must have its own surface.
        if (!videoDevice->Vulkan_CreateSurface(
                videoDevice,
                windowData->window,
                renderer->instance,
                NULL, // FIXME: VAllocationCallbacks
                &windowData->surface)) {
            SDL_free(windowData);
            return false;
        }

        Uint32 createSwapchainResult = VULKAN_INTERNAL_CreateSwapchain(renderer, windowData);
        if (createSwapchainResult == 1 ||
            createSwapchainResult == VULKAN_INTERNAL_TRY_AGAIN) {
            SDL_SetPointerProperty(SDL_GetWindowProperties(window), WINDOW_PROPERTY_DATA, windowData);

            SDL_LockMutex(renderer->windowLock);
            if (renderer->claimedWindowCount >= renderer->claimedWindowCapacity) {
                renderer->claimedWindowCapacity *= 2;
                renderer->claimedWindows = SDL_realloc(
                    renderer->claimedWindows,
                    renderer->claimedWindowCapacity * sizeof(WindowData *));
            }

            renderer->claimedWindows[renderer->claimedWindowCount] = windowData;
            renderer->claimedWindowCount += 1;
            SDL_UnlockMutex(renderer->windowLock);

            SDL_AddWindowEventWatch(SDL_WINDOW_EVENT_WATCH_NORMAL, VULKAN_INTERNAL_OnWindowResize, window);

            if (createSwapchainResult == VULKAN_INTERNAL_TRY_AGAIN) {
                // We successfully claimed the window, but we'll need to recreate the swap chain
                windowData->needsSwapchainRecreate = true;
            }
            return true;
        } else {
            // Failed to create swapchain, destroy surface and free data
            renderer->vkDestroySurfaceKHR(
                renderer->instance,
                windowData->surface,
                NULL);
            SDL_free(windowData);
            return false;
        }
    } else if (windowData->renderer == renderer) {
        ++windowData->refcount;
        return true;
    } else {
        SET_STRING_ERROR_AND_RETURN("Window already claimed", false);
    }
}

static void VULKAN_ReleaseWindow(
    SDL_GPURenderer *driverData,
    SDL_Window *window)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    WindowData *windowData = VULKAN_INTERNAL_FetchWindowData(window);
    Uint32 i;

    if (windowData == NULL) {
        return;
    }
    if (windowData->renderer != renderer) {
        SDL_SetError("Window not claimed by this device");
        return;
    }
    if (windowData->refcount > 1) {
        --windowData->refcount;
        return;
    }

    VULKAN_Wait(driverData);

    for (i = 0; i < MAX_FRAMES_IN_FLIGHT; i += 1) {
        if (windowData->inFlightFences[i] != NULL) {
            VULKAN_ReleaseFence(
                driverData,
                windowData->inFlightFences[i]);
        }
    }

    VULKAN_INTERNAL_DestroySwapchain(
        (VulkanRenderer *)driverData,
        windowData);

    renderer->vkDestroySurfaceKHR(
        renderer->instance,
        windowData->surface,
        NULL);
    windowData->surface = VK_NULL_HANDLE;

    SDL_LockMutex(renderer->windowLock);
    for (i = 0; i < renderer->claimedWindowCount; i += 1) {
        if (renderer->claimedWindows[i]->window == window) {
            renderer->claimedWindows[i] = renderer->claimedWindows[renderer->claimedWindowCount - 1];
            renderer->claimedWindowCount -= 1;
            break;
        }
    }
    SDL_UnlockMutex(renderer->windowLock);

    SDL_free(windowData);

    SDL_ClearProperty(SDL_GetWindowProperties(window), WINDOW_PROPERTY_DATA);
    SDL_RemoveWindowEventWatch(SDL_WINDOW_EVENT_WATCH_NORMAL, VULKAN_INTERNAL_OnWindowResize, window);
}

static Uint32 VULKAN_INTERNAL_RecreateSwapchain(
    VulkanRenderer *renderer,
    WindowData *windowData)
{
    Uint32 i;

    if (!VULKAN_Wait((SDL_GPURenderer *)renderer)) {
        return false;
    }

    for (i = 0; i < MAX_FRAMES_IN_FLIGHT; i += 1) {
        if (windowData->inFlightFences[i] != NULL) {
            VULKAN_ReleaseFence(
                (SDL_GPURenderer *)renderer,
                windowData->inFlightFences[i]);
            windowData->inFlightFences[i] = NULL;
        }
    }

#ifdef SDL_VIDEO_DRIVER_PRIVATE
    // Private platforms also invalidate the window, so don't try to preserve the surface/swapchain
    VULKAN_INTERNAL_DestroySwapchain(renderer, windowData);
#else
    VULKAN_INTERNAL_DestroySwapchainImage(renderer, windowData);
#endif
    return VULKAN_INTERNAL_CreateSwapchain(renderer, windowData);
}

static bool VULKAN_WaitForSwapchain(
    SDL_GPURenderer *driverData,
    SDL_Window *window)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    WindowData *windowData = VULKAN_INTERNAL_FetchWindowData(window);

    if (windowData == NULL) {
        SET_STRING_ERROR_AND_RETURN("Cannot wait for a swapchain from an unclaimed window!", false);
    }

    if (windowData->inFlightFences[windowData->frameCounter] != NULL) {
        if (!VULKAN_WaitForFences(
            driverData,
            true,
            &windowData->inFlightFences[windowData->frameCounter],
            1)) {
            return false;
        }
    }

    return true;
}

static bool VULKAN_INTERNAL_AcquireSwapchainTexture(
    bool block,
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_Window *window,
    SDL_GPUTexture **swapchainTexture,
    Uint32 *swapchainTextureWidth,
    Uint32 *swapchainTextureHeight)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;
    Uint32 swapchainImageIndex;
    WindowData *windowData;
    VkResult acquireResult = VK_SUCCESS;
    VulkanTextureContainer *swapchainTextureContainer = NULL;
    VulkanPresentData *presentData;

    *swapchainTexture = NULL;
    if (swapchainTextureWidth) {
        *swapchainTextureWidth = 0;
    }
    if (swapchainTextureHeight) {
        *swapchainTextureHeight = 0;
    }

    windowData = VULKAN_INTERNAL_FetchWindowData(window);
    if (windowData == NULL) {
        SET_STRING_ERROR_AND_RETURN("Cannot acquire a swapchain texture from an unclaimed window!", false);
    }

    // The command buffer is flagged for cleanup when the swapchain is requested as a cleanup timing mechanism
    vulkanCommandBuffer->swapchainRequested = true;

    if (window->flags & SDL_WINDOW_HIDDEN) {
        // Edge case, texture is filled in with NULL but not an error
        return true;
    }

    if (SDL_GetBooleanProperty(
            SDL_GetWindowProperties(window),
            SDL_PROP_GPU_SWAPCHAIN_ALLOW_PRETRANSFORM_BOOLEAN,
            false) != windowData->allowPreTransform) {
        windowData->needsSwapchainRecreate = true;
    }

    if (windowData->needsSurfaceRecreate) {
        SDL_VideoDevice *videoDevice = SDL_GetVideoDevice();
        SDL_assert(videoDevice);
        SDL_assert(videoDevice->Vulkan_CreateSurface);
        renderer->vkDestroySurfaceKHR(
                renderer->instance,
                windowData->surface,
                NULL);
        if (!videoDevice->Vulkan_CreateSurface(
                videoDevice,
                windowData->window,
                renderer->instance,
                NULL, // FIXME: VAllocationCallbacks
                &windowData->surface)) {
            SET_STRING_ERROR_AND_RETURN("Failed to recreate Vulkan surface!", false);
        }
    }

    // If window data marked as needing swapchain recreate, try to recreate
    if (windowData->needsSwapchainRecreate) {
        Uint32 recreateSwapchainResult = VULKAN_INTERNAL_RecreateSwapchain(renderer, windowData);
        if (!recreateSwapchainResult) {
            return false;
        } else if (recreateSwapchainResult == VULKAN_INTERNAL_TRY_AGAIN) {
            // Edge case, texture is filled in with NULL but not an error
            if (windowData->inFlightFences[windowData->frameCounter] != NULL) {
                VULKAN_ReleaseFence(
                    (SDL_GPURenderer *)renderer,
                    windowData->inFlightFences[windowData->frameCounter]);
                windowData->inFlightFences[windowData->frameCounter] = NULL;
            }
            return true;
        }

        // Unset this flag until after the swapchain has been recreated to let VULKAN_INTERNAL_CreateSwapchain()
        // know whether it needs to pass the old swapchain or not.
        windowData->needsSurfaceRecreate = false;
    }

    if (windowData->inFlightFences[windowData->frameCounter] != NULL) {
        if (block) {
            // If we are blocking, just wait for the fence!
            if (!VULKAN_WaitForFences(
                (SDL_GPURenderer *)renderer,
                true,
                &windowData->inFlightFences[windowData->frameCounter],
                1)) {
                return false;
            }
        } else {
            // If we are not blocking and the least recent fence is not signaled,
            // return true to indicate that there is no error but rendering should be skipped.
            if (!VULKAN_QueryFence(
                    (SDL_GPURenderer *)renderer,
                    windowData->inFlightFences[windowData->frameCounter])) {
                return true;
            }
        }

        VULKAN_ReleaseFence(
            (SDL_GPURenderer *)renderer,
            windowData->inFlightFences[windowData->frameCounter]);

        windowData->inFlightFences[windowData->frameCounter] = NULL;
    }

    // Finally, try to acquire!
    while (true) {
        acquireResult = renderer->vkAcquireNextImageKHR(
            renderer->logicalDevice,
            windowData->swapchain,
            SDL_MAX_UINT64,
            windowData->imageAvailableSemaphore[windowData->frameCounter],
            VK_NULL_HANDLE,
            &swapchainImageIndex);

        if (acquireResult == VK_SUCCESS || acquireResult == VK_SUBOPTIMAL_KHR) {
            if (acquireResult == VK_SUBOPTIMAL_KHR &&
                VULKAN_INTERNAL_ShouldRecreateOnSuboptimal(
#if defined(SDL_PLATFORM_ANDROID) || defined(SDL_PLATFORM_OPENHARMONY)
                    true,
#else
                    false,
#endif
                    windowData->allowPreTransform,
                    windowData->preTransformMatchedSurface)) {
                windowData->needsSwapchainRecreate = true;
            }
            break;  // we got the next image!
        }

        // Surface lost — flag for surface + swapchain recreation on next call
        if (acquireResult == VK_ERROR_SURFACE_LOST_KHR) {
            windowData->needsSurfaceRecreate = true;
            windowData->needsSwapchainRecreate = true;
            return true;
        }

        // If acquisition is invalid, let's try to recreate
        Uint32 recreateSwapchainResult = VULKAN_INTERNAL_RecreateSwapchain(renderer, windowData);
        if (!recreateSwapchainResult) {
            return false;
        } else if (recreateSwapchainResult == VULKAN_INTERNAL_TRY_AGAIN) {
            // Edge case, texture is filled in with NULL but not an error
            return true;
        }
    }

    if (swapchainTextureWidth) {
        *swapchainTextureWidth = windowData->width;
    }

    if (swapchainTextureHeight) {
        *swapchainTextureHeight = windowData->height;
    }

    swapchainTextureContainer = &windowData->textureContainers[swapchainImageIndex];

    // We need a special execution dependency with pWaitDstStageMask or image transition can start before acquire finishes

    VkImageMemoryBarrier imageBarrier;
    imageBarrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    imageBarrier.pNext = NULL;
    imageBarrier.srcAccessMask = 0;
    imageBarrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    imageBarrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    imageBarrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    imageBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    imageBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    imageBarrier.image = swapchainTextureContainer->activeTexture->image;
    imageBarrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    imageBarrier.subresourceRange.baseMipLevel = 0;
    imageBarrier.subresourceRange.levelCount = 1;
    imageBarrier.subresourceRange.baseArrayLayer = 0;
    imageBarrier.subresourceRange.layerCount = 1;

    renderer->vkCmdPipelineBarrier(
        vulkanCommandBuffer->commandBuffer,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        0,
        0,
        NULL,
        0,
        NULL,
        1,
        &imageBarrier);

    // Set up present struct

    if (vulkanCommandBuffer->presentDataCount == vulkanCommandBuffer->presentDataCapacity) {
        vulkanCommandBuffer->presentDataCapacity += 1;
        vulkanCommandBuffer->presentDatas = SDL_realloc(
            vulkanCommandBuffer->presentDatas,
            vulkanCommandBuffer->presentDataCapacity * sizeof(VulkanPresentData));
    }

    presentData = &vulkanCommandBuffer->presentDatas[vulkanCommandBuffer->presentDataCount];
    vulkanCommandBuffer->presentDataCount += 1;

    presentData->windowData = windowData;
    presentData->swapchainImageIndex = swapchainImageIndex;

    // Set up present semaphores

    if (vulkanCommandBuffer->waitSemaphoreCount == vulkanCommandBuffer->waitSemaphoreCapacity) {
        vulkanCommandBuffer->waitSemaphoreCapacity += 1;
        vulkanCommandBuffer->waitSemaphores = SDL_realloc(
            vulkanCommandBuffer->waitSemaphores,
            vulkanCommandBuffer->waitSemaphoreCapacity * sizeof(VkSemaphore));
    }

    vulkanCommandBuffer->waitSemaphores[vulkanCommandBuffer->waitSemaphoreCount] =
        windowData->imageAvailableSemaphore[windowData->frameCounter];
    vulkanCommandBuffer->waitSemaphoreCount += 1;

    if (vulkanCommandBuffer->signalSemaphoreCount == vulkanCommandBuffer->signalSemaphoreCapacity) {
        vulkanCommandBuffer->signalSemaphoreCapacity += 1;
        vulkanCommandBuffer->signalSemaphores = SDL_realloc(
            vulkanCommandBuffer->signalSemaphores,
            vulkanCommandBuffer->signalSemaphoreCapacity * sizeof(VkSemaphore));
    }

    vulkanCommandBuffer->signalSemaphores[vulkanCommandBuffer->signalSemaphoreCount] =
        windowData->renderFinishedSemaphore[swapchainImageIndex];
    vulkanCommandBuffer->signalSemaphoreCount += 1;

    *swapchainTexture = (SDL_GPUTexture *)swapchainTextureContainer;
    return true;
}

static bool VULKAN_AcquireSwapchainTexture(
    SDL_GPUCommandBuffer *command_buffer,
    SDL_Window *window,
    SDL_GPUTexture **swapchain_texture,
    Uint32 *swapchain_texture_width,
    Uint32 *swapchain_texture_height
) {
    return VULKAN_INTERNAL_AcquireSwapchainTexture(
        false,
        command_buffer,
        window,
        swapchain_texture,
        swapchain_texture_width,
        swapchain_texture_height);
}

static bool VULKAN_WaitAndAcquireSwapchainTexture(
    SDL_GPUCommandBuffer *command_buffer,
    SDL_Window *window,
    SDL_GPUTexture **swapchain_texture,
    Uint32 *swapchain_texture_width,
    Uint32 *swapchain_texture_height
) {
    return VULKAN_INTERNAL_AcquireSwapchainTexture(
        true,
        command_buffer,
        window,
        swapchain_texture,
        swapchain_texture_width,
        swapchain_texture_height);
}

static SDL_GPUTextureFormat VULKAN_GetSwapchainTextureFormat(
    SDL_GPURenderer *driverData,
    SDL_Window *window)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    WindowData *windowData = VULKAN_INTERNAL_FetchWindowData(window);

    if (windowData == NULL) {
        SET_STRING_ERROR_AND_RETURN("Cannot get swapchain format, window has not been claimed!", SDL_GPU_TEXTUREFORMAT_INVALID);
    }

    return SwapchainCompositionToSDLFormat(
        windowData->swapchainComposition,
        windowData->usingFallbackFormat);
}

static SDL_GPUSwapchainTransform VULKAN_GetSwapchainTransform(
    SDL_GPURenderer *driverData,
    SDL_Window *window)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    WindowData *windowData = VULKAN_INTERNAL_FetchWindowData(window);

    if (windowData == NULL) {
        SET_STRING_ERROR_AND_RETURN("Cannot get swapchain transform, window has not been claimed!", SDL_GPU_SWAPCHAINTRANSFORM_IDENTITY);
    }

    return windowData->swapchainTransform;
}

static bool VULKAN_SetSwapchainParameters(
    SDL_GPURenderer *driverData,
    SDL_Window *window,
    SDL_GPUSwapchainComposition swapchainComposition,
    SDL_GPUPresentMode presentMode)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    WindowData *windowData = VULKAN_INTERNAL_FetchWindowData(window);

    if (windowData == NULL) {
        SET_STRING_ERROR_AND_RETURN("Cannot set swapchain parameters on unclaimed window!", false);
    }

    if (!VULKAN_SupportsSwapchainComposition(driverData, window, swapchainComposition)) {
        SET_STRING_ERROR_AND_RETURN("Swapchain composition not supported!", false);
    }

    if (!VULKAN_SupportsPresentMode(driverData, window, presentMode)) {
        SET_STRING_ERROR_AND_RETURN("Present mode not supported!", false);
    }

    windowData->presentMode = presentMode;
    windowData->swapchainComposition = swapchainComposition;

    Uint32 recreateSwapchainResult = VULKAN_INTERNAL_RecreateSwapchain(renderer, windowData);
    if (!recreateSwapchainResult) {
        return false;
    } else if (recreateSwapchainResult == VULKAN_INTERNAL_TRY_AGAIN) {
        // Edge case, swapchain extent is (0, 0) but this is not an error
        windowData->needsSwapchainRecreate = true;
        return true;
    }

    return true;
}

static bool VULKAN_SetAllowedFramesInFlight(
    SDL_GPURenderer *driverData,
    Uint32 allowedFramesInFlight)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;

    renderer->allowedFramesInFlight = allowedFramesInFlight;

    for (Uint32 i = 0; i < renderer->claimedWindowCount; i += 1) {
        WindowData *windowData = renderer->claimedWindows[i];

        Uint32 recreateResult = VULKAN_INTERNAL_RecreateSwapchain(renderer, windowData);
        if (!recreateResult) {
            return false;
        } else if (recreateResult == VULKAN_INTERNAL_TRY_AGAIN) {
            // Edge case, swapchain extent is (0, 0) but this is not an error
            windowData->needsSwapchainRecreate = true;
        }
    }

    return true;
}

// Submission structure

static VulkanFenceHandle *VULKAN_INTERNAL_AcquireFenceFromPool(
    VulkanRenderer *renderer)
{
    VulkanFenceHandle *handle;
    VkFenceCreateInfo fenceCreateInfo;
    VkFence fence;
    VkResult vulkanResult;

    if (renderer->fencePool.availableFenceCount == 0) {
        // Create fence
        fenceCreateInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        fenceCreateInfo.pNext = NULL;
        fenceCreateInfo.flags = 0;

        vulkanResult = renderer->vkCreateFence(
            renderer->logicalDevice,
            &fenceCreateInfo,
            NULL,
            &fence);

        CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkCreateFence, NULL);

        handle = SDL_malloc(sizeof(VulkanFenceHandle));
        handle->fence = fence;
        handle->timingSlot = NULL;
        handle->timingEnabled = false;
        SDL_SetAtomicInt(&handle->referenceCount, 0);
        return handle;
    }

    SDL_LockMutex(renderer->fencePool.lock);

    handle = renderer->fencePool.availableFences[renderer->fencePool.availableFenceCount - 1];
    renderer->fencePool.availableFenceCount -= 1;
    handle->timingSlot = NULL;
    handle->timingEnabled = false;

    vulkanResult = renderer->vkResetFences(
        renderer->logicalDevice,
        1,
        &handle->fence);

    SDL_UnlockMutex(renderer->fencePool.lock);

    CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkResetFences, NULL);

    return handle;
}

static void VULKAN_INTERNAL_DrainRetiredBindlessResources(
    VulkanRenderer *renderer,
    bool forceAll)
{
    // Destroy ready resource tables first without holding disposeLock while unpinning memory regions.
    for (;;) {
        VulkanResourceTable *tables[64];
        Uint32 tableCount = 0;

        SDL_LockMutex(renderer->disposeLock);
        for (Sint32 i = (Sint32)renderer->resourceTablesToDestroyCount - 1; i >= 0 && tableCount < SDL_arraysize(tables); i -= 1) {
            if (forceAll || SDL_GetAtomicInt(&renderer->resourceTablesToDestroy[i]->referenceCount) == 0) {
                tables[tableCount] = renderer->resourceTablesToDestroy[i];
                tableCount += 1;

                renderer->resourceTablesToDestroy[i] =
                    renderer->resourceTablesToDestroy[renderer->resourceTablesToDestroyCount - 1];
                renderer->resourceTablesToDestroyCount -= 1;
            }
        }
        SDL_UnlockMutex(renderer->disposeLock);

        if (tableCount == 0) {
            break;
        }

        for (Uint32 i = 0; i < tableCount; i += 1) {
            VULKAN_INTERNAL_DestroyResourceTable(renderer, tables[i]);
        }
    }

    Uint64 minActiveSerial = SDL_MAX_UINT64;
    if (!forceAll) {
        SDL_LockMutex(renderer->acquireCommandBufferLock);
        for (Uint32 i = 0; i < renderer->activeCommandBufferCount; i += 1) {
            if (renderer->activeCommandBuffers[i]->commandBufferSerial < minActiveSerial) {
                minActiveSerial = renderer->activeCommandBuffers[i]->commandBufferSerial;
            }
        }
        SDL_UnlockMutex(renderer->acquireCommandBufferLock);
    }

    for (;;) {
        VulkanTexture *textures[64];
        Uint32 textureCount = 0;

        SDL_LockMutex(renderer->disposeLock);
        for (Sint32 i = (Sint32)renderer->retiredBindlessTextureCount - 1; i >= 0 && textureCount < SDL_arraysize(textures); i -= 1) {
            if (forceAll || renderer->retiredBindlessTextures[i].retireSerial < minActiveSerial) {
                textures[textureCount] = renderer->retiredBindlessTextures[i].texture;
                textureCount += 1;

                renderer->retiredBindlessTextures[i] =
                    renderer->retiredBindlessTextures[renderer->retiredBindlessTextureCount - 1];
                renderer->retiredBindlessTextureCount -= 1;
            }
        }
        SDL_UnlockMutex(renderer->disposeLock);

        if (textureCount == 0) {
            break;
        }

        for (Uint32 i = 0; i < textureCount; i += 1) {
            VULKAN_INTERNAL_UnpinMemoryUsedRegion(renderer, textures[i]->usedRegion);
            (void)SDL_AtomicDecRef(&textures[i]->resourceTableRefCount);
        }
    }

    for (;;) {
        VulkanSampler *samplers[64];
        Uint32 samplerCount = 0;

        SDL_LockMutex(renderer->disposeLock);
        for (Sint32 i = (Sint32)renderer->retiredBindlessSamplerCount - 1; i >= 0 && samplerCount < SDL_arraysize(samplers); i -= 1) {
            if (forceAll || renderer->retiredBindlessSamplers[i].retireSerial < minActiveSerial) {
                samplers[samplerCount] = renderer->retiredBindlessSamplers[i].sampler;
                samplerCount += 1;

                renderer->retiredBindlessSamplers[i] =
                    renderer->retiredBindlessSamplers[renderer->retiredBindlessSamplerCount - 1];
                renderer->retiredBindlessSamplerCount -= 1;
            }
        }
        SDL_UnlockMutex(renderer->disposeLock);

        if (samplerCount == 0) {
            break;
        }

        for (Uint32 i = 0; i < samplerCount; i += 1) {
            (void)SDL_AtomicDecRef(&samplers[i]->resourceTableRefCount);
        }
    }

    for (;;) {
        VulkanBuffer *buffers[64];
        Uint32 bufferCount = 0;

        SDL_LockMutex(renderer->disposeLock);
        for (Sint32 i = (Sint32)renderer->retiredBindlessBufferCount - 1; i >= 0 && bufferCount < SDL_arraysize(buffers); i -= 1) {
            if (forceAll || renderer->retiredBindlessBuffers[i].retireSerial < minActiveSerial) {
                buffers[bufferCount] = renderer->retiredBindlessBuffers[i].buffer;
                bufferCount += 1;

                renderer->retiredBindlessBuffers[i] =
                    renderer->retiredBindlessBuffers[renderer->retiredBindlessBufferCount - 1];
                renderer->retiredBindlessBufferCount -= 1;
            }
        }
        SDL_UnlockMutex(renderer->disposeLock);

        if (bufferCount == 0) {
            break;
        }

        for (Uint32 i = 0; i < bufferCount; i += 1) {
            VULKAN_INTERNAL_UnpinMemoryUsedRegion(renderer, buffers[i]->usedRegion);
            (void)SDL_AtomicDecRef(&buffers[i]->resourceTableRefCount);
        }
    }
}

static void VULKAN_INTERNAL_PerformPendingDestroys(
    VulkanRenderer *renderer)
{
    VULKAN_INTERNAL_DrainRetiredBindlessResources(renderer, false);

    SDL_LockMutex(renderer->disposeLock);

    for (Sint32 i = renderer->texturesToDestroyCount - 1; i >= 0; i -= 1) {
        if (SDL_GetAtomicInt(&renderer->texturesToDestroy[i]->referenceCount) == 0 &&
            SDL_GetAtomicInt(&renderer->texturesToDestroy[i]->resourceTableRefCount) == 0) {
            VULKAN_INTERNAL_DestroyTexture(
                renderer,
                renderer->texturesToDestroy[i]);

            renderer->texturesToDestroy[i] = renderer->texturesToDestroy[renderer->texturesToDestroyCount - 1];
            renderer->texturesToDestroyCount -= 1;
        }
    }

    for (Sint32 i = renderer->buffersToDestroyCount - 1; i >= 0; i -= 1) {
        if (SDL_GetAtomicInt(&renderer->buffersToDestroy[i]->referenceCount) == 0 &&
            SDL_GetAtomicInt(&renderer->buffersToDestroy[i]->resourceTableRefCount) == 0) {
            VULKAN_INTERNAL_DestroyBuffer(
                renderer,
                renderer->buffersToDestroy[i]);

            renderer->buffersToDestroy[i] = renderer->buffersToDestroy[renderer->buffersToDestroyCount - 1];
            renderer->buffersToDestroyCount -= 1;
        }
    }

    for (Sint32 i = renderer->graphicsPipelinesToDestroyCount - 1; i >= 0; i -= 1) {
        if (SDL_GetAtomicInt(&renderer->graphicsPipelinesToDestroy[i]->referenceCount) == 0) {
            VULKAN_INTERNAL_DestroyGraphicsPipeline(
                renderer,
                renderer->graphicsPipelinesToDestroy[i]);

            renderer->graphicsPipelinesToDestroy[i] = renderer->graphicsPipelinesToDestroy[renderer->graphicsPipelinesToDestroyCount - 1];
            renderer->graphicsPipelinesToDestroyCount -= 1;
        }
    }

    for (Sint32 i = renderer->computePipelinesToDestroyCount - 1; i >= 0; i -= 1) {
        if (SDL_GetAtomicInt(&renderer->computePipelinesToDestroy[i]->referenceCount) == 0) {
            VULKAN_INTERNAL_DestroyComputePipeline(
                renderer,
                renderer->computePipelinesToDestroy[i]);

            renderer->computePipelinesToDestroy[i] = renderer->computePipelinesToDestroy[renderer->computePipelinesToDestroyCount - 1];
            renderer->computePipelinesToDestroyCount -= 1;
        }
    }

    for (Sint32 i = renderer->shadersToDestroyCount - 1; i >= 0; i -= 1) {
        if (SDL_GetAtomicInt(&renderer->shadersToDestroy[i]->referenceCount) == 0) {
            VULKAN_INTERNAL_DestroyShader(
                renderer,
                renderer->shadersToDestroy[i]);

            renderer->shadersToDestroy[i] = renderer->shadersToDestroy[renderer->shadersToDestroyCount - 1];
            renderer->shadersToDestroyCount -= 1;
        }
    }

    for (Sint32 i = renderer->samplersToDestroyCount - 1; i >= 0; i -= 1) {
        if (SDL_GetAtomicInt(&renderer->samplersToDestroy[i]->referenceCount) == 0 &&
            SDL_GetAtomicInt(&renderer->samplersToDestroy[i]->resourceTableRefCount) == 0) {
            VULKAN_INTERNAL_DestroySampler(
                renderer,
                renderer->samplersToDestroy[i]);

            renderer->samplersToDestroy[i] = renderer->samplersToDestroy[renderer->samplersToDestroyCount - 1];
            renderer->samplersToDestroyCount -= 1;
        }
    }

    for (Sint32 i = renderer->timestampQueryPoolsToDestroyCount - 1; i >= 0; i -= 1) {
        if (SDL_GetAtomicInt(&renderer->timestampQueryPoolsToDestroy[i]->referenceCount) == 0) {
            VULKAN_INTERNAL_DestroyTimestampQueryPool(
                renderer,
                renderer->timestampQueryPoolsToDestroy[i]);

            renderer->timestampQueryPoolsToDestroy[i] =
                renderer->timestampQueryPoolsToDestroy[renderer->timestampQueryPoolsToDestroyCount - 1];
            renderer->timestampQueryPoolsToDestroyCount -= 1;
        }
    }

    for (Sint32 i = renderer->accelerationStructuresToDestroyCount - 1; i >= 0; i -= 1) {
        if (SDL_GetAtomicInt(&renderer->accelerationStructuresToDestroy[i]->referenceCount) == 0) {
            VULKAN_INTERNAL_DestroyAccelerationStructure(
                renderer,
                renderer->accelerationStructuresToDestroy[i]);

            renderer->accelerationStructuresToDestroy[i] =
                renderer->accelerationStructuresToDestroy[renderer->accelerationStructuresToDestroyCount - 1];
            renderer->accelerationStructuresToDestroyCount -= 1;
        }
    }

    for (Sint32 i = renderer->framebuffersToDestroyCount - 1; i >= 0; i -= 1) {
        if (SDL_GetAtomicInt(&renderer->framebuffersToDestroy[i]->referenceCount) == 0) {
            VULKAN_INTERNAL_DestroyFramebuffer(
                renderer,
                renderer->framebuffersToDestroy[i]);

            renderer->framebuffersToDestroy[i] = renderer->framebuffersToDestroy[renderer->framebuffersToDestroyCount - 1];
            renderer->framebuffersToDestroyCount -= 1;
        }
    }

    SDL_UnlockMutex(renderer->disposeLock);
}

static void VULKAN_INTERNAL_CleanCommandBuffer(
    VulkanRenderer *renderer,
    VulkanCommandBuffer *commandBuffer,
    bool cancel)
{
    if (commandBuffer->inFlightFence) {
        VULKAN_ReleaseFence(
            (SDL_GPURenderer *)renderer,
            (SDL_GPUFence *)commandBuffer->inFlightFence);

        commandBuffer->inFlightFence = NULL;
    }

    if (commandBuffer->timingSlot != NULL) {
        VULKAN_INTERNAL_ReturnTimingSlot(renderer, commandBuffer->timingSlot);
        commandBuffer->timingSlot = NULL;
    }
    commandBuffer->timingEnabled = false;
    SDL_GPU_ClearPreSubmitCallbacks((SDL_GPUCommandBuffer *)commandBuffer);

    // Uniform buffers are now available

    SDL_LockMutex(renderer->acquireUniformBufferLock);

    for (Sint32 i = 0; i < commandBuffer->usedUniformBufferCount; i += 1) {
        VULKAN_INTERNAL_ReturnUniformBufferToPool(
            renderer,
            commandBuffer->usedUniformBuffers[i]);
    }
    commandBuffer->usedUniformBufferCount = 0;

    SDL_UnlockMutex(renderer->acquireUniformBufferLock);

    // Decrement reference counts

    for (Sint32 i = 0; i < commandBuffer->usedBufferCount; i += 1) {
        (void)SDL_AtomicDecRef(&commandBuffer->usedBuffers[i]->referenceCount);
    }
    commandBuffer->usedBufferCount = 0;

    for (Sint32 i = 0; i < commandBuffer->buffersUsedInPendingTransfersCount; i += 1) {
        (void)SDL_AtomicDecRef(&commandBuffer->buffersUsedInPendingTransfers[i]->usedRegion->allocation->referenceCount);
    }
    commandBuffer->buffersUsedInPendingTransfersCount = 0;

    for (Sint32 i = 0; i < commandBuffer->usedTextureCount; i += 1) {
        (void)SDL_AtomicDecRef(&commandBuffer->usedTextures[i]->referenceCount);
    }
    commandBuffer->usedTextureCount = 0;

    for (Sint32 i = 0; i < commandBuffer->texturesUsedInPendingTransfersCount; i += 1){
        (void)SDL_AtomicDecRef(&commandBuffer->texturesUsedInPendingTransfers[i]->usedRegion->allocation->referenceCount);
    }
    commandBuffer->texturesUsedInPendingTransfersCount = 0;

    for (Sint32 i = 0; i < commandBuffer->usedSamplerCount; i += 1) {
        (void)SDL_AtomicDecRef(&commandBuffer->usedSamplers[i]->referenceCount);
    }
    commandBuffer->usedSamplerCount = 0;

    for (Sint32 i = 0; i < commandBuffer->usedTimestampQueryPoolCount; i += 1) {
        (void)SDL_AtomicDecRef(&commandBuffer->usedTimestampQueryPools[i]->referenceCount);
    }
    commandBuffer->usedTimestampQueryPoolCount = 0;
    for (Sint32 i = 0; i < commandBuffer->usedResourceTableCount; i += 1) {
        (void)SDL_AtomicDecRef(&commandBuffer->usedResourceTables[i]->referenceCount);
    }
    commandBuffer->usedResourceTableCount = 0;
    commandBuffer->boundRenderResourceTable = NULL;
    commandBuffer->boundComputeResourceTable = NULL;
    commandBuffer->activeRenderResourceTable = NULL;
    commandBuffer->activeRenderResourceTableLayout = VK_NULL_HANDLE;
    commandBuffer->activeComputeResourceTable = NULL;
    commandBuffer->activeComputeResourceTableLayout = VK_NULL_HANDLE;
    commandBuffer->needBindRenderResourceTable = false;
    commandBuffer->needBindComputeResourceTable = false;
    commandBuffer->asPassHasPendingWrite = false;
    commandBuffer->asPassScratchRangeCount = 0;
    commandBuffer->asPassWrittenBlasCount = 0;
    commandBuffer->asCompactionActivePoolIndex = 0;
    commandBuffer->asCompactionNextQueryIndex = 0;

    for (Sint32 i = 0; i < commandBuffer->usedAccelerationStructureCount; i += 1) {
        (void)SDL_AtomicDecRef(&commandBuffer->usedAccelerationStructures[i]->referenceCount);
    }
    commandBuffer->usedAccelerationStructureCount = 0;
    for (Sint32 i = 0; i < commandBuffer->transientRTStagingBufferCount; i += 1) {
        VULKAN_INTERNAL_ReturnRTStagingBufferToPool(renderer, commandBuffer->transientRTStagingBuffers[i]);
    }
    commandBuffer->transientRTStagingBufferCount = 0;
    for (Uint32 i = 0; i < MAX_COMPUTE_ACCELERATION_STRUCTURES; i += 1) {
        commandBuffer->computeAccelerationStructureBindings[i] = VK_NULL_HANDLE;
    }
    commandBuffer->pendingTimestampPool = NULL;
    commandBuffer->pendingTimestampBegin = SDL_GPU_TIMESTAMP_DONT_SAMPLE;
    commandBuffer->pendingTimestampEnd = SDL_GPU_TIMESTAMP_DONT_SAMPLE;
    commandBuffer->activePassTimestampPool = NULL;
    commandBuffer->activePassTimestampEnd = SDL_GPU_TIMESTAMP_DONT_SAMPLE;

    for (Sint32 i = 0; i < commandBuffer->usedGraphicsPipelineCount; i += 1) {
        (void)SDL_AtomicDecRef(&commandBuffer->usedGraphicsPipelines[i]->referenceCount);
    }
    commandBuffer->usedGraphicsPipelineCount = 0;

    for (Sint32 i = 0; i < commandBuffer->usedComputePipelineCount; i += 1) {
        (void)SDL_AtomicDecRef(&commandBuffer->usedComputePipelines[i]->referenceCount);
    }
    commandBuffer->usedComputePipelineCount = 0;

    for (Sint32 i = 0; i < commandBuffer->usedFramebufferCount; i += 1) {
        (void)SDL_AtomicDecRef(&commandBuffer->usedFramebuffers[i]->referenceCount);
    }
    commandBuffer->usedFramebufferCount = 0;

    // Reset presentation data

    commandBuffer->presentDataCount = 0;
    commandBuffer->waitSemaphoreCount = 0;
    commandBuffer->signalSemaphoreCount = 0;
    commandBuffer->swapchainRequested = false;

    // Reset defrag state

    if (commandBuffer->isDefrag) {
        renderer->defragInProgress = 0;
    }

    // Return command buffer to pool

    SDL_LockMutex(renderer->acquireCommandBufferLock);

    for (Uint32 i = 0; i < renderer->activeCommandBufferCount; i += 1) {
        if (renderer->activeCommandBuffers[i] == commandBuffer) {
            renderer->activeCommandBuffers[i] =
                renderer->activeCommandBuffers[renderer->activeCommandBufferCount - 1];
            renderer->activeCommandBufferCount -= 1;
            break;
        }
    }

    if (commandBuffer->commandPool->inactiveCommandBufferCount == commandBuffer->commandPool->inactiveCommandBufferCapacity) {
        commandBuffer->commandPool->inactiveCommandBufferCapacity += 1;
        commandBuffer->commandPool->inactiveCommandBuffers = SDL_realloc(
            commandBuffer->commandPool->inactiveCommandBuffers,
            commandBuffer->commandPool->inactiveCommandBufferCapacity * sizeof(VulkanCommandBuffer *));
    }

    commandBuffer->commandPool->inactiveCommandBuffers[commandBuffer->commandPool->inactiveCommandBufferCount] = commandBuffer;
    commandBuffer->commandPool->inactiveCommandBufferCount += 1;

    // Release descriptor set cache

    VULKAN_INTERNAL_ReturnDescriptorSetCacheToPool(
        renderer,
        commandBuffer->descriptorSetCache);

    commandBuffer->descriptorSetCache = NULL;

    SDL_UnlockMutex(renderer->acquireCommandBufferLock);

    // Remove this command buffer from the submitted list
    if (!cancel) {
        for (Uint32 i = 0; i < renderer->submittedCommandBufferCount; i += 1) {
            if (renderer->submittedCommandBuffers[i] == commandBuffer) {
                renderer->submittedCommandBuffers[i] = renderer->submittedCommandBuffers[renderer->submittedCommandBufferCount - 1];
                renderer->submittedCommandBufferCount -= 1;
            }
        }
    }
}

static bool VULKAN_WaitForFences(
    SDL_GPURenderer *driverData,
    bool waitAll,
    SDL_GPUFence *const *fences,
    Uint32 numFences)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    VkFence *vkFences = SDL_stack_alloc(VkFence, numFences);
    VkResult result;

    for (Uint32 i = 0; i < numFences; i += 1) {
        vkFences[i] = ((VulkanFenceHandle *)fences[i])->fence;
    }

    result = renderer->vkWaitForFences(
        renderer->logicalDevice,
        numFences,
        vkFences,
        waitAll,
        SDL_MAX_UINT64);

    CHECK_VULKAN_ERROR_AND_RETURN(result, vkWaitForFences, false);

    SDL_stack_free(vkFences);

    SDL_LockMutex(renderer->submitLock);

    for (Sint32 i = renderer->submittedCommandBufferCount - 1; i >= 0; i -= 1) {
        result = renderer->vkGetFenceStatus(
            renderer->logicalDevice,
            renderer->submittedCommandBuffers[i]->inFlightFence->fence);

        if (result == VK_SUCCESS) {
            VULKAN_INTERNAL_CleanCommandBuffer(
                renderer,
                renderer->submittedCommandBuffers[i],
                false);
        }
    }

    VULKAN_INTERNAL_PerformPendingDestroys(renderer);

    SDL_UnlockMutex(renderer->submitLock);

    return true;
}

static bool VULKAN_Wait(
    SDL_GPURenderer *driverData)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    VulkanCommandBuffer *commandBuffer;
    VkResult result;
    Sint32 i;

    SDL_LockMutex(renderer->submitLock);

    result = renderer->vkDeviceWaitIdle(renderer->logicalDevice);

    if (result != VK_SUCCESS) {
        if (renderer->debugMode) {
            SDL_LogError(SDL_LOG_CATEGORY_GPU, "%s %s", "vkDeviceWaitIdle", VkErrorMessages(result));
        }
        SDL_SetError("%s %s", "vkDeviceWaitIdle", VkErrorMessages(result));
        SDL_UnlockMutex(renderer->submitLock);
        return false;
    }

    for (i = renderer->submittedCommandBufferCount - 1; i >= 0; i -= 1) {
        commandBuffer = renderer->submittedCommandBuffers[i];
        VULKAN_INTERNAL_CleanCommandBuffer(renderer, commandBuffer, false);
    }

    VULKAN_INTERNAL_PerformPendingDestroys(renderer);

    SDL_UnlockMutex(renderer->submitLock);

    return true;
}

static bool VULKAN_INTERNAL_Submit(SDL_GPUCommandBuffer *commandBuffer, SDL_GPUFence **acquiredFence);

static SDL_GPUFence *VULKAN_SubmitAndAcquireFence(
    SDL_GPUCommandBuffer *commandBuffer)
{
    SDL_GPUFence *fence = NULL;
    return VULKAN_INTERNAL_Submit(commandBuffer, &fence) ? fence : NULL;
}

static bool VULKAN_Submit(SDL_GPUCommandBuffer *commandBuffer)
{
    return VULKAN_INTERNAL_Submit(commandBuffer, NULL);
}

static void VULKAN_INTERNAL_ReleaseCommandBuffer(VulkanCommandBuffer *vulkanCommandBuffer)
{
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;

    if (renderer->submittedCommandBufferCount + 1 >= renderer->submittedCommandBufferCapacity) {
        renderer->submittedCommandBufferCapacity = renderer->submittedCommandBufferCount + 1;

        renderer->submittedCommandBuffers = SDL_realloc(
            renderer->submittedCommandBuffers,
            sizeof(VulkanCommandBuffer *) * renderer->submittedCommandBufferCapacity);
    }

    renderer->submittedCommandBuffers[renderer->submittedCommandBufferCount] = vulkanCommandBuffer;
    renderer->submittedCommandBufferCount += 1;
}

static bool VULKAN_INTERNAL_Submit(
    SDL_GPUCommandBuffer *commandBuffer, SDL_GPUFence **acquiredFence)
{
    VulkanCommandBuffer *vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    VulkanRenderer *renderer = vulkanCommandBuffer->renderer;
    VkSubmitInfo submitInfo;
    VkPresentInfoKHR presentInfo;
    VulkanPresentData *presentData;
    VkResult vulkanResult, presentResult = VK_SUCCESS;
    VkPipelineStageFlags waitStages[MAX_PRESENT_COUNT];
    Uint32 swapchainImageIndex;
    VulkanTextureSubresource *swapchainTextureSubresource;
    VulkanMemorySubAllocator *allocator;
    bool performCleanups =
        (renderer->claimedWindowCount > 0 && vulkanCommandBuffer->swapchainRequested) ||
        renderer->claimedWindowCount == 0;

    SDL_LockMutex(renderer->submitLock);

    // FIXME: Can this just be permanent?
    for (Uint32 i = 0; i < MAX_PRESENT_COUNT; i += 1) {
        waitStages[i] = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    }

    for (Uint32 j = 0; j < vulkanCommandBuffer->presentDataCount; j += 1) {
        swapchainImageIndex = vulkanCommandBuffer->presentDatas[j].swapchainImageIndex;
        swapchainTextureSubresource = VULKAN_INTERNAL_FetchTextureSubresource(
            &vulkanCommandBuffer->presentDatas[j].windowData->textureContainers[swapchainImageIndex],
            0,
            0);

        VULKAN_INTERNAL_TextureSubresourceTransitionFromDefaultUsage(
            renderer,
            vulkanCommandBuffer,
            VULKAN_TEXTURE_USAGE_MODE_PRESENT,
            swapchainTextureSubresource);
    }

    if (performCleanups &&
        renderer->allocationsToDefragCount > 0 &&
        !renderer->defragInProgress) {
        if (!VULKAN_INTERNAL_DefragmentMemory(renderer, vulkanCommandBuffer))
        {
            SDL_LogError(SDL_LOG_CATEGORY_GPU, "%s", "Failed to defragment memory, likely OOM!");
        }
    }

    if (vulkanCommandBuffer->timingSlot != NULL) {
        renderer->vkCmdWriteTimestamp(
            vulkanCommandBuffer->commandBuffer,
            VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
            vulkanCommandBuffer->timingSlot->pool,
            1);
    }

    if (!VULKAN_INTERNAL_EndCommandBuffer(renderer, vulkanCommandBuffer)) {
        SDL_GPU_ClearPreSubmitCallbacks(commandBuffer);
        SDL_UnlockMutex(renderer->submitLock);
        return false;
    }

    vulkanCommandBuffer->inFlightFence = VULKAN_INTERNAL_AcquireFenceFromPool(renderer);
    if (vulkanCommandBuffer->inFlightFence == NULL) {
        SDL_GPU_ClearPreSubmitCallbacks(commandBuffer);
        SDL_UnlockMutex(renderer->submitLock);
        return false;
    }

    vulkanCommandBuffer->inFlightFence->timingSlot = vulkanCommandBuffer->timingSlot;
    vulkanCommandBuffer->inFlightFence->timingEnabled = vulkanCommandBuffer->timingEnabled;
    vulkanCommandBuffer->timingSlot = NULL;
    vulkanCommandBuffer->timingEnabled = false;

    // Command buffer has a reference to the in-flight fence
    (void)SDL_AtomicIncRef(&vulkanCommandBuffer->inFlightFence->referenceCount);

    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submitInfo.pNext = NULL;
    submitInfo.commandBufferCount = 1;
    submitInfo.pCommandBuffers = &vulkanCommandBuffer->commandBuffer;

    submitInfo.pWaitDstStageMask = waitStages;
    submitInfo.pWaitSemaphores = vulkanCommandBuffer->waitSemaphores;
    submitInfo.waitSemaphoreCount = vulkanCommandBuffer->waitSemaphoreCount;
    submitInfo.pSignalSemaphores = vulkanCommandBuffer->signalSemaphores;
    submitInfo.signalSemaphoreCount = vulkanCommandBuffer->signalSemaphoreCount;

    // Run pre-submit callbacks immediately before hardware queue submission
    SDL_GPU_RunPreSubmitCallbacks(commandBuffer);

    vulkanResult = renderer->vkQueueSubmit(
        renderer->unifiedQueue,
        1,
        &submitInfo,
        vulkanCommandBuffer->inFlightFence->fence);

    if (vulkanResult != VK_SUCCESS) {
        VULKAN_ReleaseFence((SDL_GPURenderer *)renderer, (SDL_GPUFence *)vulkanCommandBuffer->inFlightFence);
        vulkanCommandBuffer->inFlightFence = NULL;
        SDL_UnlockMutex(renderer->submitLock);
        CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkQueueSubmit, false);
    }

    // Present, if applicable
    for (Uint32 j = 0; j < vulkanCommandBuffer->presentDataCount; j += 1) {
        presentData = &vulkanCommandBuffer->presentDatas[j];

        presentInfo.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
        presentInfo.pNext = NULL;
        presentInfo.pWaitSemaphores =
            &presentData->windowData->renderFinishedSemaphore[presentData->swapchainImageIndex];
        presentInfo.waitSemaphoreCount = 1;
        presentInfo.pSwapchains = &presentData->windowData->swapchain;
        presentInfo.swapchainCount = 1;
        presentInfo.pImageIndices = &presentData->swapchainImageIndex;
        presentInfo.pResults = NULL;

        presentResult = renderer->vkQueuePresentKHR(
            renderer->unifiedQueue,
            &presentInfo);

        if (presentResult == VK_SUCCESS || presentResult == VK_SUBOPTIMAL_KHR || presentResult == VK_ERROR_OUT_OF_DATE_KHR) {
            // If presenting, the swapchain is using the in-flight fence
            presentData->windowData->inFlightFences[presentData->windowData->frameCounter] = (SDL_GPUFence *)vulkanCommandBuffer->inFlightFence;
            (void)SDL_AtomicIncRef(&vulkanCommandBuffer->inFlightFence->referenceCount);

            // On Android/OpenHarmony without pre-transform opt-in, VK_SUBOPTIMAL_KHR is returned
            // whenever the device is rotated; only recreate when pre-transform is active and matched.
            if (presentResult == VK_SUBOPTIMAL_KHR &&
                VULKAN_INTERNAL_ShouldRecreateOnSuboptimal(
#if defined(SDL_PLATFORM_ANDROID) || defined(SDL_PLATFORM_OPENHARMONY)
                    true,
#else
                    false,
#endif
                    presentData->windowData->allowPreTransform,
                    presentData->windowData->preTransformMatchedSurface)) {
                presentData->windowData->needsSwapchainRecreate = true;
            }
            if (presentResult == VK_ERROR_OUT_OF_DATE_KHR) {
                presentData->windowData->needsSwapchainRecreate = true;
            }
        } else if (presentResult == VK_ERROR_SURFACE_LOST_KHR) {
            // Android can destroy the surface at any time when the app goes into the background,
            // even after successfully acquiring a swapchain texture and before presenting it.
            presentData->windowData->needsSwapchainRecreate = true;
            presentData->windowData->needsSurfaceRecreate = true;
        } else {
            VULKAN_INTERNAL_ReleaseCommandBuffer(vulkanCommandBuffer);
            SDL_UnlockMutex(renderer->submitLock);

            CHECK_VULKAN_ERROR_AND_RETURN(presentResult, vkQueuePresentKHR, false);
        }

        presentData->windowData->frameCounter =
            (presentData->windowData->frameCounter + 1) % renderer->allowedFramesInFlight;
    }

    if (acquiredFence) {
        // The submitted list still needs a signal even when the caller releases its fence immediately.
        (void)SDL_AtomicIncRef(&vulkanCommandBuffer->inFlightFence->referenceCount);
        *acquiredFence = (SDL_GPUFence *)vulkanCommandBuffer->inFlightFence;
    }

    if (performCleanups) {
        for (Sint32 i = renderer->submittedCommandBufferCount - 1; i >= 0; i -= 1) {
            vulkanResult = renderer->vkGetFenceStatus(
                renderer->logicalDevice,
                renderer->submittedCommandBuffers[i]->inFlightFence->fence);

            if (vulkanResult == VK_SUCCESS) {
                VULKAN_INTERNAL_CleanCommandBuffer(
                    renderer,
                    renderer->submittedCommandBuffers[i],
                    false);
            }
        }

        if (renderer->checkEmptyAllocations) {
            SDL_LockMutex(renderer->allocatorLock);

            for (Uint32 i = 0; i < VK_MAX_MEMORY_TYPES; i += 1) {
                allocator = &renderer->memoryAllocator->subAllocators[i];

                for (Sint32 j = allocator->allocationCount - 1; j >= 0; j -= 1) {
                    if (allocator->allocations[j]->usedRegionCount == 0) {
                        VULKAN_INTERNAL_DeallocateMemory(
                            renderer,
                            allocator,
                            j);
                    }
                }
            }

            renderer->checkEmptyAllocations = false;

            SDL_UnlockMutex(renderer->allocatorLock);
        }

        VULKAN_INTERNAL_PerformPendingDestroys(renderer);
    }

    // Mark command buffer as submitted
    VULKAN_INTERNAL_ReleaseCommandBuffer(vulkanCommandBuffer);

    SDL_UnlockMutex(renderer->submitLock);

    return true;
}

static bool VULKAN_Cancel(
    SDL_GPUCommandBuffer *commandBuffer)
{
    VulkanRenderer *renderer;
    VulkanCommandBuffer *vulkanCommandBuffer;
    VkResult result;

    vulkanCommandBuffer = (VulkanCommandBuffer *)commandBuffer;
    renderer = vulkanCommandBuffer->renderer;

    result = renderer->vkResetCommandBuffer(
        vulkanCommandBuffer->commandBuffer,
        VK_COMMAND_BUFFER_RESET_RELEASE_RESOURCES_BIT);
    CHECK_VULKAN_ERROR_AND_RETURN(result, vkResetCommandBuffer, false);

    SDL_LockMutex(renderer->submitLock);
    VULKAN_INTERNAL_CleanCommandBuffer(renderer, vulkanCommandBuffer, true);
    SDL_UnlockMutex(renderer->submitLock);

    return true;
}

static float VULKAN_GetTimestampFrequency(SDL_GPURenderer *driverData)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    return renderer->timestampPeriodNs;
}

static bool VULKAN_INTERNAL_DefragmentMemory(
    VulkanRenderer *renderer,
    VulkanCommandBuffer *commandBuffer)
{
    renderer->defragInProgress = 1;
    commandBuffer->isDefrag = 1;

    SDL_LockMutex(renderer->disposeLock);
    SDL_LockMutex(renderer->allocatorLock);

    // Find an allocation that doesn't have any pinned regions or pending transfer operations
    Sint32 indexToDefrag = -1;
    for (Sint32 i = renderer->allocationsToDefragCount - 1; i >= 0; i -= 1) {
        if (renderer->allocationsToDefrag[i]->pinnedRegionCount > 0) {
            VulkanMemoryAllocation *pinnedAllocation = renderer->allocationsToDefrag[i];
            renderer->allocationsToDefrag[i] =
                renderer->allocationsToDefrag[renderer->allocationsToDefragCount - 1];
            renderer->allocationsToDefragCount -= 1;
            VULKAN_INTERNAL_MakeMemoryAvailable(pinnedAllocation);
            continue;
        }
        if (SDL_GetAtomicInt(&renderer->allocationsToDefrag[i]->referenceCount) == 0) {
            indexToDefrag = i;
            break;
        }
    }

    if (indexToDefrag == -1) {
        // Nothing is available to defrag, but it's not an error
        SDL_UnlockMutex(renderer->allocatorLock);
        SDL_UnlockMutex(renderer->disposeLock);
        return true;
    }

    VulkanMemoryAllocation *allocation = renderer->allocationsToDefrag[indexToDefrag];

    // Plug the hole
    if ((Uint32) indexToDefrag != renderer->allocationsToDefragCount - 1) {
        renderer->allocationsToDefrag[indexToDefrag] = renderer->allocationsToDefrag[renderer->allocationsToDefragCount - 1];
    }
    renderer->allocationsToDefragCount -= 1;

    /* For each used region in the allocation
     * create a new resource, copy the data
     * and re-point the resource containers
     */
    for (Uint32 i = 0; i < allocation->usedRegionCount; i += 1) {
        VulkanMemoryUsedRegion *currentRegion = allocation->usedRegions[i];

        if (currentRegion->isBuffer && !currentRegion->vulkanBuffer->markedForDestroy) {
            VulkanBuffer *newBuffer = VULKAN_INTERNAL_CreateBuffer(
                renderer,
                currentRegion->vulkanBuffer->size,
                currentRegion->vulkanBuffer->usage,
                currentRegion->vulkanBuffer->type,
                false,
                currentRegion->vulkanBuffer->container != NULL ? currentRegion->vulkanBuffer->container->debugName : NULL);

            if (newBuffer == NULL) {
                SDL_UnlockMutex(renderer->allocatorLock);
                SDL_UnlockMutex(renderer->disposeLock);
                SDL_LogError(SDL_LOG_CATEGORY_GPU, "%s", "Failed to allocate defrag buffer!");
                return false;
            }

            // Copy buffer contents if necessary
            if (
                currentRegion->vulkanBuffer->type == VULKAN_BUFFER_TYPE_GPU && currentRegion->vulkanBuffer->transitioned) {
                VULKAN_INTERNAL_BufferTransitionFromDefaultUsage(
                    renderer,
                    commandBuffer,
                    VULKAN_BUFFER_USAGE_MODE_COPY_SOURCE,
                    currentRegion->vulkanBuffer);

                VULKAN_INTERNAL_BufferTransitionFromDefaultUsage(
                    renderer,
                    commandBuffer,
                    VULKAN_BUFFER_USAGE_MODE_COPY_DESTINATION,
                    newBuffer);

                VkBufferCopy bufferCopy;
                bufferCopy.srcOffset = 0;
                bufferCopy.dstOffset = 0;
                bufferCopy.size = currentRegion->resourceSize;

                renderer->vkCmdCopyBuffer(
                    commandBuffer->commandBuffer,
                    currentRegion->vulkanBuffer->buffer,
                    newBuffer->buffer,
                    1,
                    &bufferCopy);

                VULKAN_INTERNAL_BufferTransitionToDefaultUsage(
                    renderer,
                    commandBuffer,
                    VULKAN_BUFFER_USAGE_MODE_COPY_DESTINATION,
                    newBuffer);

                // Need to transition the old buffer in case it is read by a separate command buffer.
                VULKAN_INTERNAL_BufferTransitionToDefaultUsage(
                    renderer,
                    commandBuffer,
                    VULKAN_BUFFER_USAGE_MODE_COPY_SOURCE,
                    currentRegion->vulkanBuffer);

                VULKAN_INTERNAL_TrackBuffer(commandBuffer, currentRegion->vulkanBuffer);
                VULKAN_INTERNAL_TrackBuffer(commandBuffer, newBuffer);
            }

            // re-point original container to new buffer
            newBuffer->container = currentRegion->vulkanBuffer->container;
            newBuffer->containerIndex = currentRegion->vulkanBuffer->containerIndex;
            if (newBuffer->type == VULKAN_BUFFER_TYPE_UNIFORM) {
                currentRegion->vulkanBuffer->uniformBufferForDefrag->buffer = newBuffer;
            } else {
                newBuffer->container->buffers[newBuffer->containerIndex] = newBuffer;
                if (newBuffer->container->activeBuffer == currentRegion->vulkanBuffer) {
                    newBuffer->container->activeBuffer = newBuffer;
                }
            }

            if (currentRegion->vulkanBuffer->uniformBufferForDefrag) {
                newBuffer->uniformBufferForDefrag = currentRegion->vulkanBuffer->uniformBufferForDefrag;
            }

            VULKAN_INTERNAL_ReleaseBuffer(renderer, currentRegion->vulkanBuffer);
        } else if (!currentRegion->isBuffer && !currentRegion->vulkanTexture->markedForDestroy) {
            VulkanTexture *newTexture = VULKAN_INTERNAL_CreateTexture(
                renderer,
                &currentRegion->vulkanTexture->container->header.info,
                currentRegion->vulkanTexture->container->debugName);

            if (newTexture == NULL) {
                SDL_UnlockMutex(renderer->allocatorLock);
                SDL_UnlockMutex(renderer->disposeLock);
                SDL_LogError(SDL_LOG_CATEGORY_GPU, "%s", "Failed to allocate defrag buffer!");
                return false;
            }

            SDL_GPUTextureCreateInfo info = currentRegion->vulkanTexture->container->header.info;

            VULKAN_INTERNAL_TextureTransitionFromDefaultUsage(
                renderer,
                commandBuffer,
                VULKAN_TEXTURE_USAGE_MODE_COPY_SOURCE,
                currentRegion->vulkanTexture);

            VULKAN_INTERNAL_FullTextureMemoryBarrier(
                renderer,
                commandBuffer,
                VULKAN_TEXTURE_USAGE_MODE_UNINITIALIZED,
                VULKAN_TEXTURE_USAGE_MODE_COPY_DESTINATION,
                newTexture
            );

            // Can only copy one mip level at a time
            for (Uint32 subresourceIndex = 0; subresourceIndex < currentRegion->vulkanTexture->subresourceCount; subresourceIndex += 1) {
                VulkanTextureSubresource *srcSubresource = &currentRegion->vulkanTexture->subresources[subresourceIndex];
                VulkanTextureSubresource *dstSubresource = &newTexture->subresources[subresourceIndex];

                VkImageCopy imageCopy;
                imageCopy.srcOffset.x = 0;
                imageCopy.srcOffset.y = 0;
                imageCopy.srcOffset.z = 0;
                imageCopy.srcSubresource.aspectMask = srcSubresource->parent->aspectFlags;
                imageCopy.srcSubresource.baseArrayLayer = srcSubresource->layer;
                imageCopy.srcSubresource.layerCount = 1;
                imageCopy.srcSubresource.mipLevel = srcSubresource->level;
                imageCopy.extent.width = SDL_max(1, info.width >> srcSubresource->level);
                imageCopy.extent.height = SDL_max(1, info.height >> srcSubresource->level);
                imageCopy.extent.depth = info.type == SDL_GPU_TEXTURETYPE_3D ? SDL_max(1, info.layer_count_or_depth >> srcSubresource->level) : 1;
                imageCopy.dstOffset.x = 0;
                imageCopy.dstOffset.y = 0;
                imageCopy.dstOffset.z = 0;
                imageCopy.dstSubresource.aspectMask = dstSubresource->parent->aspectFlags;
                imageCopy.dstSubresource.baseArrayLayer = dstSubresource->layer;
                imageCopy.dstSubresource.layerCount = 1;
                imageCopy.dstSubresource.mipLevel = dstSubresource->level;

                renderer->vkCmdCopyImage(
                    commandBuffer->commandBuffer,
                    currentRegion->vulkanTexture->image,
                    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                    newTexture->image,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    1,
                    &imageCopy);

                VULKAN_INTERNAL_TrackTexture(commandBuffer, srcSubresource->parent);
                VULKAN_INTERNAL_TrackTexture(commandBuffer, dstSubresource->parent);
            }

            VULKAN_INTERNAL_TextureTransitionToDefaultUsage(
                renderer,
                commandBuffer,
                VULKAN_TEXTURE_USAGE_MODE_COPY_DESTINATION,
                newTexture);

            // Need to transition the old texture in case it is read by a separate command buffer.
            VULKAN_INTERNAL_TextureTransitionToDefaultUsage(
                renderer,
                commandBuffer,
                VULKAN_TEXTURE_USAGE_MODE_COPY_SOURCE,
                currentRegion->vulkanTexture);

            // re-point original container to new texture
            newTexture->container = currentRegion->vulkanTexture->container;
            newTexture->containerIndex = currentRegion->vulkanTexture->containerIndex;
            newTexture->container->textures[currentRegion->vulkanTexture->containerIndex] = newTexture;
            if (currentRegion->vulkanTexture == currentRegion->vulkanTexture->container->activeTexture) {
                newTexture->container->activeTexture = newTexture;
            }

            VULKAN_INTERNAL_ReleaseTexture(renderer, currentRegion->vulkanTexture);
        }
    }

    SDL_UnlockMutex(renderer->allocatorLock);
    SDL_UnlockMutex(renderer->disposeLock);

    return true;
}

// Format Info

static bool VULKAN_SupportsTextureFormat(
    SDL_GPURenderer *driverData,
    SDL_GPUTextureFormat format,
    SDL_GPUTextureType type,
    SDL_GPUTextureUsageFlags usage)
{
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    VkFormat vulkanFormat = SDLToVK_TextureFormat[format];
    VkImageUsageFlags vulkanUsage = 0;
    VkImageCreateFlags createFlags = 0;
    VkImageFormatProperties properties;
    VkResult vulkanResult;

    if (usage & SDL_GPU_TEXTUREUSAGE_SAMPLER) {
        vulkanUsage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    }
    if (usage & SDL_GPU_TEXTUREUSAGE_COLOR_TARGET) {
        vulkanUsage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    }
    if (usage & SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET) {
        vulkanUsage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    }
    if (usage & (SDL_GPU_TEXTUREUSAGE_GRAPHICS_STORAGE_READ |
                 SDL_GPU_TEXTUREUSAGE_GRAPHICS_STORAGE_WRITE |
                 SDL_GPU_TEXTUREUSAGE_GRAPHICS_STORAGE_SIMULTANEOUS_READ_WRITE |
                 SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_READ |
                 SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE |
                 SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_SIMULTANEOUS_READ_WRITE)) {
        vulkanUsage |= VK_IMAGE_USAGE_STORAGE_BIT;
    }
    if (usage & SDL_GPU_TEXTUREUSAGE_TRANSIENT) {
        vulkanUsage |= VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;
    }
    if (usage & SDL_GPU_TEXTUREUSAGE_SUBSAMPLED) {
        if (!renderer->foveationState.caps.supports_subsampled_attachments ||
            (type != SDL_GPU_TEXTURETYPE_2D && type != SDL_GPU_TEXTURETYPE_2D_ARRAY)) {
            return false;
        }
        createFlags |= VK_IMAGE_CREATE_SUBSAMPLED_BIT_EXT;
    }
    if (usage & SDL_GPU_TEXTUREUSAGE_FOVEATION_MAP) {
        const SDL_GPUFoveationCapabilities *fovCaps = &renderer->foveationState.caps;
        if ((fovCaps->method != SDL_GPU_FOVEATIONMETHOD_FRAGMENT_DENSITY_MAP &&
             fovCaps->method != SDL_GPU_FOVEATIONMETHOD_SHADING_RATE_IMAGE) ||
            format != fovCaps->map_format) {
            return false;
        }
        vulkanUsage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT |
            ((fovCaps->method == SDL_GPU_FOVEATIONMETHOD_FRAGMENT_DENSITY_MAP)
                 ? VK_IMAGE_USAGE_FRAGMENT_DENSITY_MAP_BIT_EXT
                 : VK_IMAGE_USAGE_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR);
    }

    if (type == SDL_GPU_TEXTURETYPE_CUBE || type == SDL_GPU_TEXTURETYPE_CUBE_ARRAY) {
        createFlags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    }

    vulkanResult = renderer->vkGetPhysicalDeviceImageFormatProperties(
        renderer->physicalDevice,
        vulkanFormat,
        (type == SDL_GPU_TEXTURETYPE_3D) ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D,
        VK_IMAGE_TILING_OPTIMAL,
        vulkanUsage,
        createFlags,
        &properties);

    return vulkanResult == VK_SUCCESS;
}

// Device instantiation

static inline Uint8 CheckDeviceExtensions(
    VkExtensionProperties *extensions,
    Uint32 numExtensions,
    VulkanExtensions *supports)
{
    Uint32 i;

    SDL_memset(supports, '\0', sizeof(VulkanExtensions));
    for (i = 0; i < numExtensions; i += 1) {
        const char *name = extensions[i].extensionName;
#define CHECK(ext)                           \
    if (SDL_strcmp(name, "VK_" #ext) == 0) { \
        supports->ext = 1;                   \
    }
        CHECK(KHR_swapchain)
        else CHECK(KHR_create_renderpass2) else CHECK(KHR_fragment_shading_rate) else CHECK(EXT_fragment_density_map) else CHECK(EXT_fragment_density_map2) else CHECK(EXT_fragment_density_map_offset) else CHECK(QCOM_fragment_density_map_offset) else CHECK(KHR_maintenance2)
        else CHECK(KHR_maintenance1) else CHECK(KHR_multiview) else CHECK(KHR_driver_properties) else CHECK(MSFT_layered_driver) else CHECK(EXT_texture_compression_astc_hdr) else CHECK(KHR_draw_indirect_count) else CHECK(KHR_shader_float16_int8)
        else CHECK(KHR_acceleration_structure) else CHECK(KHR_ray_query) else CHECK(KHR_deferred_host_operations)
#undef CHECK
    }

    return (supports->KHR_swapchain &&
            supports->KHR_maintenance1);
}

static inline Uint32 GetDeviceExtensionCount(VulkanExtensions *supports)
{
    return (
        supports->KHR_swapchain +
        supports->KHR_maintenance1 +
        supports->KHR_driver_properties +
        supports->MSFT_layered_driver +
        supports->EXT_texture_compression_astc_hdr);
}

static inline void CreateDeviceExtensionArray(
    VulkanExtensions *supports,
    const char **extensions)
{
    Uint8 cur = 0;
#define CHECK(ext)                      \
    if (supports->ext) {                \
        extensions[cur++] = "VK_" #ext; \
    }
    CHECK(KHR_swapchain)
    CHECK(KHR_maintenance1)
    CHECK(KHR_driver_properties)
    CHECK(MSFT_layered_driver)
    CHECK(EXT_texture_compression_astc_hdr)
#undef CHECK
}

static void VULKAN_INTERNAL_AppendDeviceExtension(
    const char **extensions,
    Uint32 *count,
    const char *name)
{
    for (Uint32 i = 0; i < *count; i += 1) {
        if (SDL_strcmp(extensions[i], name) == 0) {
            return;
        }
    }
    extensions[(*count)++] = name;
}

static inline Uint8 SupportsInstanceExtension(
    const char *ext,
    VkExtensionProperties *availableExtensions,
    Uint32 numAvailableExtensions)
{
    Uint32 i;
    for (i = 0; i < numAvailableExtensions; i += 1) {
        if (SDL_strcmp(ext, availableExtensions[i].extensionName) == 0) {
            return 1;
        }
    }
    return 0;
}

static Uint8 VULKAN_INTERNAL_CheckInstanceExtensions(
    const char **requiredExtensions,
    Uint32 requiredExtensionsLength,
    bool *supportsDebugUtils,
    bool *supportsColorspace,
    bool *supportsPhysicalDeviceProperties2,
    int *firstUnsupportedExtensionIndex)
{
    Uint32 extensionCount, i;
    VkExtensionProperties *availableExtensions;
    Uint8 allExtensionsSupported = 1;

    vkEnumerateInstanceExtensionProperties(
        NULL,
        &extensionCount,
        NULL);
    availableExtensions = SDL_malloc(
        extensionCount * sizeof(VkExtensionProperties));
    vkEnumerateInstanceExtensionProperties(
        NULL,
        &extensionCount,
        availableExtensions);

    for (i = 0; i < requiredExtensionsLength; i += 1) {
        if (!SupportsInstanceExtension(
                requiredExtensions[i],
                availableExtensions,
                extensionCount)) {
            allExtensionsSupported = 0;
            *firstUnsupportedExtensionIndex = i;
            break;
        }
    }

    // This is optional, but nice to have!
    *supportsDebugUtils = SupportsInstanceExtension(
        VK_EXT_DEBUG_UTILS_EXTENSION_NAME,
        availableExtensions,
        extensionCount);

    // Also optional and nice to have!
    *supportsColorspace = SupportsInstanceExtension(
        VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME,
        availableExtensions,
        extensionCount);

    // Only needed for KHR_driver_properties!
    *supportsPhysicalDeviceProperties2 = SupportsInstanceExtension(
        VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME,
        availableExtensions,
        extensionCount);

    SDL_free(availableExtensions);
    return allExtensionsSupported;
}

static Uint8 CheckOptInDeviceExtensions(VulkanFeatures *features,
                                        Uint32 numExtensions,
                                        VkExtensionProperties *availableExtensions,
                                        const char **missingExtensionName) {
    Uint8 supportsAll = 1;
    for (Uint32 extensionIdx = 0; extensionIdx < features->additionalDeviceExtensionCount; extensionIdx++) {
        bool found = false;
        for (Uint32 searchIdx = 0; searchIdx < numExtensions; searchIdx++) {
            if (SDL_strcmp(features->additionalDeviceExtensionNames[extensionIdx], availableExtensions[searchIdx].extensionName) == 0) {
                found = true;
                break;
            }
        }
        if (!found) {
            supportsAll = 0;
            *missingExtensionName = features->additionalDeviceExtensionNames[extensionIdx];
            break;
        }
    }

    return supportsAll;
}

static Uint8 VULKAN_INTERNAL_CheckDeviceExtensions(
    VulkanRenderer *renderer,
    VulkanFeatures *features,
    VkPhysicalDevice physicalDevice,
    VulkanExtensions *physicalDeviceExtensions)
{
    Uint32 extensionCount;
    VkExtensionProperties *availableExtensions;
    Uint8 allExtensionsSupported;

    renderer->vkEnumerateDeviceExtensionProperties(
        physicalDevice,
        NULL,
        &extensionCount,
        NULL);
    availableExtensions = (VkExtensionProperties *)SDL_malloc(
        extensionCount * sizeof(VkExtensionProperties));
    renderer->vkEnumerateDeviceExtensionProperties(
        physicalDevice,
        NULL,
        &extensionCount,
        availableExtensions);

    allExtensionsSupported = CheckDeviceExtensions(
        availableExtensions,
        extensionCount,
        physicalDeviceExtensions);

    if (features->usesCustomVulkanOptions) {
        const char *missingExtensionName;
        if (!CheckOptInDeviceExtensions(features, extensionCount, availableExtensions, &missingExtensionName)) {
            SDL_assert(missingExtensionName);
            if (renderer->debugMode) {
                SDL_LogError(SDL_LOG_CATEGORY_GPU,
                             "Required Vulkan device extension '%s' not supported",
                             missingExtensionName);
            }
            allExtensionsSupported = 0;
        }
    }

    SDL_free(availableExtensions);
    return allExtensionsSupported;
}

static Uint8 VULKAN_INTERNAL_CheckValidationLayers(
    const char **validationLayers,
    Uint32 validationLayersLength)
{
    Uint32 layerCount;
    VkLayerProperties *availableLayers;
    Uint32 i, j;
    Uint8 layerFound = 0;

    vkEnumerateInstanceLayerProperties(&layerCount, NULL);
    availableLayers = (VkLayerProperties *)SDL_malloc(
        layerCount * sizeof(VkLayerProperties));
    vkEnumerateInstanceLayerProperties(&layerCount, availableLayers);

    for (i = 0; i < validationLayersLength; i += 1) {
        layerFound = 0;

        for (j = 0; j < layerCount; j += 1) {
            if (SDL_strcmp(validationLayers[i], availableLayers[j].layerName) == 0) {
                layerFound = 1;
                break;
            }
        }

        if (!layerFound) {
            break;
        }
    }

    SDL_free(availableLayers);
    return layerFound;
}

#define CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, feature, result)                             \
    if (requested->feature && !supported->feature) {                                                     \
        SDL_LogVerbose(                                                                                  \
            SDL_LOG_CATEGORY_GPU,                                                                        \
            "SDL GPU Vulkan: Application requested unsupported physical device feature '" #feature "'"); \
        result = false;                                                                                  \
    }

static bool VULKAN_INTERNAL_ValidateOptInVulkan10Features(VkPhysicalDeviceFeatures *requested, VkPhysicalDeviceFeatures *supported)
{
    if (requested && supported) {
        bool result = true;

        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, robustBufferAccess, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, fullDrawIndexUint32, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, imageCubeArray, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, independentBlend, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, geometryShader, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, tessellationShader, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, sampleRateShading, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, dualSrcBlend, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, logicOp, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, multiDrawIndirect, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, drawIndirectFirstInstance, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, depthClamp, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, depthBiasClamp, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, fillModeNonSolid, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, depthBounds, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, wideLines, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, largePoints, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, alphaToOne, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, multiViewport, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, samplerAnisotropy, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, textureCompressionETC2, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, textureCompressionASTC_LDR, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, textureCompressionBC, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, occlusionQueryPrecise, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, pipelineStatisticsQuery, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, vertexPipelineStoresAndAtomics, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, fragmentStoresAndAtomics, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderTessellationAndGeometryPointSize, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderImageGatherExtended, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderStorageImageExtendedFormats, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderStorageImageMultisample, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderStorageImageReadWithoutFormat, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderStorageImageWriteWithoutFormat, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderUniformBufferArrayDynamicIndexing, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderSampledImageArrayDynamicIndexing, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderStorageBufferArrayDynamicIndexing, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderStorageImageArrayDynamicIndexing, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderClipDistance, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderCullDistance, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderFloat64, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderInt64, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderInt16, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderResourceResidency, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderResourceMinLod, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, sparseBinding, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, sparseResidencyBuffer, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, sparseResidencyImage2D, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, sparseResidencyImage3D, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, sparseResidency2Samples, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, sparseResidency4Samples, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, sparseResidency8Samples, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, sparseResidency16Samples, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, sparseResidencyAliased, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, variableMultisampleRate, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, inheritedQueries, result)

        return result;
    } else {
        return false;
    }
}

static bool VULKAN_INTERNAL_ValidateOptInVulkan11Features(VkPhysicalDeviceVulkan11Features *requested, VkPhysicalDeviceVulkan11Features *supported)
{
    if (requested && supported) {
        bool result = true;

        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, storageBuffer16BitAccess, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, uniformAndStorageBuffer16BitAccess, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, storagePushConstant16, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, storageInputOutput16, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, multiview, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, multiviewGeometryShader, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, multiviewTessellationShader, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, variablePointersStorageBuffer, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, variablePointers, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, protectedMemory, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, samplerYcbcrConversion, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderDrawParameters, result)

        return result;
    } else {
        return false;
    }
}

static bool VULKAN_INTERNAL_ValidateOptInVulkan12Features(VkPhysicalDeviceVulkan12Features *requested, VkPhysicalDeviceVulkan12Features *supported)
{
    if (requested && supported) {
        bool result = true;

        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, samplerMirrorClampToEdge, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, drawIndirectCount, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, storageBuffer8BitAccess, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, uniformAndStorageBuffer8BitAccess, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, storagePushConstant8, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderBufferInt64Atomics, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderSharedInt64Atomics, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderFloat16, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderInt8, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, descriptorIndexing, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderInputAttachmentArrayDynamicIndexing, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderUniformTexelBufferArrayDynamicIndexing, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderStorageTexelBufferArrayDynamicIndexing, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderUniformBufferArrayNonUniformIndexing, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderSampledImageArrayNonUniformIndexing, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderStorageBufferArrayNonUniformIndexing, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderStorageImageArrayNonUniformIndexing, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderInputAttachmentArrayNonUniformIndexing, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderUniformTexelBufferArrayNonUniformIndexing, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderStorageTexelBufferArrayNonUniformIndexing, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, descriptorBindingUniformBufferUpdateAfterBind, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, descriptorBindingSampledImageUpdateAfterBind, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, descriptorBindingStorageImageUpdateAfterBind, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, descriptorBindingStorageBufferUpdateAfterBind, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, descriptorBindingUniformTexelBufferUpdateAfterBind, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, descriptorBindingStorageTexelBufferUpdateAfterBind, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, descriptorBindingUpdateUnusedWhilePending, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, descriptorBindingPartiallyBound, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, descriptorBindingVariableDescriptorCount, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, runtimeDescriptorArray, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, samplerFilterMinmax, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, scalarBlockLayout, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, imagelessFramebuffer, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, uniformBufferStandardLayout, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderSubgroupExtendedTypes, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, separateDepthStencilLayouts, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, hostQueryReset, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, timelineSemaphore, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, bufferDeviceAddress, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, bufferDeviceAddressCaptureReplay, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, bufferDeviceAddressMultiDevice, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, vulkanMemoryModel, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, vulkanMemoryModelDeviceScope, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, vulkanMemoryModelAvailabilityVisibilityChains, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderOutputViewportIndex, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderOutputLayer, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, subgroupBroadcastDynamicId, result)

        return result;
    } else {
        return false;
    }
}

static bool VULKAN_INTERNAL_ValidateOptInVulkan13Features(VkPhysicalDeviceVulkan13Features *requested, VkPhysicalDeviceVulkan13Features *supported)
{
    if (requested && supported) {
        bool result = true;

        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, robustImageAccess, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, inlineUniformBlock, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, descriptorBindingInlineUniformBlockUpdateAfterBind, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, pipelineCreationCacheControl, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, privateData, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderDemoteToHelperInvocation, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderTerminateInvocation, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, subgroupSizeControl, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, computeFullSubgroups, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, synchronization2, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, textureCompressionASTC_HDR, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderZeroInitializeWorkgroupMemory, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, dynamicRendering, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, shaderIntegerDotProduct, result)
        CHECK_OPTIONAL_DEVICE_FEATURE(requested, supported, maintenance4, result)

        return result;
    } else {
        return false;
    }
}

#undef CHECK_OPTIONAL_DEVICE_FEATURE

static bool VULKAN_INTERNAL_ValidateOptInFeatures(VulkanRenderer *renderer, VulkanFeatures *features, VkPhysicalDevice physicalDevice, VkPhysicalDeviceFeatures *vk10Features)
{
    bool supportsAllFeatures = true;

    int minorVersion = VK_API_VERSION_MINOR(features->desiredApiVersion);

    if (minorVersion < 1) {
        supportsAllFeatures &= VULKAN_INTERNAL_ValidateOptInVulkan10Features(&features->desiredVulkan10DeviceFeatures, vk10Features);
    } else if (minorVersion < 2) {
        // Query device features using the pre-1.2 structures
        VkPhysicalDevice16BitStorageFeatures storage = { 0 };
        storage.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES;

        VkPhysicalDeviceMultiviewFeatures multiview = { 0 };
        multiview.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES;

        VkPhysicalDeviceProtectedMemoryFeatures protectedMem = { 0 };
        protectedMem.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROTECTED_MEMORY_FEATURES;

        VkPhysicalDeviceSamplerYcbcrConversionFeatures ycbcr = { 0 };
        ycbcr.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_YCBCR_CONVERSION_FEATURES;

        VkPhysicalDeviceShaderDrawParametersFeatures drawParams = { 0 };
        drawParams.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES;

        VkPhysicalDeviceVariablePointersFeatures varPointers = { 0 };
        varPointers.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VARIABLE_POINTERS_FEATURES;

        VkPhysicalDeviceFeatures2 supportedFeatureList = { 0 };
        supportedFeatureList.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        supportedFeatureList.pNext = &storage;
        storage.pNext = &multiview;
        multiview.pNext = &protectedMem;
        protectedMem.pNext = &ycbcr;
        ycbcr.pNext = &drawParams;
        drawParams.pNext = &varPointers;

        renderer->vkGetPhysicalDeviceFeatures2(physicalDevice, &supportedFeatureList);

        // Pack the results into the post-1.2 structure for easier checking
        VkPhysicalDeviceVulkan11Features vk11Features = { 0 };
        vk11Features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
        vk11Features.storageBuffer16BitAccess = storage.storageBuffer16BitAccess;
        vk11Features.uniformAndStorageBuffer16BitAccess = storage.uniformAndStorageBuffer16BitAccess;
        vk11Features.storagePushConstant16 = storage.storagePushConstant16;
        vk11Features.storageInputOutput16 = storage.storageInputOutput16;
        vk11Features.multiview = multiview.multiview;
        vk11Features.multiviewGeometryShader = multiview.multiviewGeometryShader;
        vk11Features.multiviewTessellationShader = multiview.multiviewTessellationShader;
        vk11Features.protectedMemory = protectedMem.protectedMemory;
        vk11Features.samplerYcbcrConversion = ycbcr.samplerYcbcrConversion;
        vk11Features.shaderDrawParameters = drawParams.shaderDrawParameters;
        vk11Features.variablePointers = varPointers.variablePointers;
        vk11Features.variablePointersStorageBuffer = varPointers.variablePointersStorageBuffer;

        // Check support
        supportsAllFeatures &= VULKAN_INTERNAL_ValidateOptInVulkan10Features(&features->desiredVulkan10DeviceFeatures, vk10Features);
        supportsAllFeatures &= VULKAN_INTERNAL_ValidateOptInVulkan11Features(&features->desiredVulkan11DeviceFeatures, &vk11Features);
    } else {
        VkPhysicalDeviceVulkan11Features vk11Features = { 0 };
        vk11Features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;

        VkPhysicalDeviceVulkan12Features vk12Features = { 0 };
        vk12Features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;

        VkPhysicalDeviceVulkan13Features vk13Features = { 0 };
        vk13Features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;

        VkPhysicalDeviceFeatures2 supportedFeatureList = { 0 };
        supportedFeatureList.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        supportedFeatureList.pNext = &vk11Features;
        vk11Features.pNext = &vk12Features;
        vk12Features.pNext = &vk13Features;

        renderer->vkGetPhysicalDeviceFeatures2(physicalDevice, &supportedFeatureList);

        supportsAllFeatures &= VULKAN_INTERNAL_ValidateOptInVulkan10Features(&features->desiredVulkan10DeviceFeatures, vk10Features);
        supportsAllFeatures &= VULKAN_INTERNAL_ValidateOptInVulkan11Features(&features->desiredVulkan11DeviceFeatures, &vk11Features);
        supportsAllFeatures &= VULKAN_INTERNAL_ValidateOptInVulkan12Features(&features->desiredVulkan12DeviceFeatures, &vk12Features);
        supportsAllFeatures &= VULKAN_INTERNAL_ValidateOptInVulkan13Features(&features->desiredVulkan13DeviceFeatures, &vk13Features);
    }

    return supportsAllFeatures;
}

static void VULKAN_INTERNAL_AddDeviceFeatures(VkBool32 *firstFeature, VkBool32 *lastFeature, VkBool32 *firstFeatureToAdd)
{
    while (firstFeature <= lastFeature) {
        *firstFeature = (*firstFeature | *firstFeatureToAdd);
        firstFeature++;
        firstFeatureToAdd++;
    }
}

static bool VULKAN_INTERNAL_TryAddDeviceFeatures_Vulkan_11(VkPhysicalDeviceFeatures *dst10,
                                                           VkPhysicalDeviceVulkan11Features *dst11,
                                                           VkBaseOutStructure *src)
{
    bool hasAdded = false;
    switch (src->sType) {
    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2:
    {
        VkPhysicalDeviceFeatures2 *newFeatures = (VkPhysicalDeviceFeatures2 *)src;
        VULKAN_INTERNAL_AddDeviceFeatures(&dst10->robustBufferAccess,
                                          &dst10->inheritedQueries,
                                          &newFeatures->features.robustBufferAccess);
        hasAdded = true;
    } break;

    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES:
    {
        VkPhysicalDevice16BitStorageFeatures *newFeatures = (VkPhysicalDevice16BitStorageFeatures *)src;
        dst11->storageBuffer16BitAccess |= newFeatures->storageBuffer16BitAccess;
        dst11->uniformAndStorageBuffer16BitAccess |= newFeatures->uniformAndStorageBuffer16BitAccess;
        dst11->storagePushConstant16 |= newFeatures->storagePushConstant16;
        dst11->storageInputOutput16 |= newFeatures->storageInputOutput16;
        hasAdded = true;
    } break;

    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES:
    {
        VkPhysicalDeviceMultiviewFeatures *newFeatures = (VkPhysicalDeviceMultiviewFeatures *)src;
        dst11->multiview |= newFeatures->multiview;
        dst11->multiviewGeometryShader |= newFeatures->multiviewGeometryShader;
        dst11->multiviewTessellationShader |= newFeatures->multiviewTessellationShader;
        hasAdded = true;
    } break;

    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROTECTED_MEMORY_FEATURES:
    {
        VkPhysicalDeviceProtectedMemoryFeatures *newFeatures = (VkPhysicalDeviceProtectedMemoryFeatures *)src;
        dst11->protectedMemory |= newFeatures->protectedMemory;
        hasAdded = true;
    } break;

    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_YCBCR_CONVERSION_FEATURES:
    {
        VkPhysicalDeviceSamplerYcbcrConversionFeatures *newFeatures = (VkPhysicalDeviceSamplerYcbcrConversionFeatures *)src;
        dst11->samplerYcbcrConversion |= newFeatures->samplerYcbcrConversion;
        hasAdded = true;
    } break;

    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES:
    {
        VkPhysicalDeviceShaderDrawParametersFeatures *newFeatures = (VkPhysicalDeviceShaderDrawParametersFeatures *)src;
        dst11->shaderDrawParameters |= newFeatures->shaderDrawParameters;
        hasAdded = true;
    } break;

    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VARIABLE_POINTERS_FEATURES:
    {
        VkPhysicalDeviceVariablePointersFeatures *newFeatures = (VkPhysicalDeviceVariablePointersFeatures *)src;
        dst11->variablePointers |= newFeatures->variablePointers;
        dst11->variablePointersStorageBuffer |= newFeatures->variablePointersStorageBuffer;
        hasAdded = true;
    } break;

    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES:
    {
        VkPhysicalDeviceVulkan11Features *newFeatures = (VkPhysicalDeviceVulkan11Features *)src;
        VULKAN_INTERNAL_AddDeviceFeatures(&dst11->storageBuffer16BitAccess,
                                          &dst11->shaderDrawParameters,
                                          &newFeatures->storageBuffer16BitAccess);
        hasAdded = true;
    } break;

    default:
        break;
    }

    return hasAdded;
}

static bool VULKAN_INTERNAL_TryAddDeviceFeatures_Vulkan_12_Or_Later(VkPhysicalDeviceFeatures *dst10,
                                                                    VkPhysicalDeviceVulkan11Features *dst11,
                                                                    VkPhysicalDeviceVulkan12Features *dst12,
                                                                    VkPhysicalDeviceVulkan13Features *dst13,
                                                                    Uint32 apiVersion,
                                                                    VkBaseOutStructure *src)
{
    int minorVersion = VK_API_VERSION_MINOR(apiVersion);
    SDL_assert(minorVersion >= 2);
    bool hasAdded = VULKAN_INTERNAL_TryAddDeviceFeatures_Vulkan_11(dst10, dst11, src);
    if (!hasAdded) {
        switch (src->sType) {
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES:
        {
            VkPhysicalDeviceVulkan12Features *newFeatures = (VkPhysicalDeviceVulkan12Features *)src;
            VULKAN_INTERNAL_AddDeviceFeatures(&dst12->samplerMirrorClampToEdge,
                                              &dst12->subgroupBroadcastDynamicId,
                                              &newFeatures->samplerMirrorClampToEdge);
            hasAdded = true;
        } break;

        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES:
        {
            if (minorVersion >= 3) {
                VkPhysicalDeviceVulkan13Features *newFeatures = (VkPhysicalDeviceVulkan13Features *)src;
                VULKAN_INTERNAL_AddDeviceFeatures(&dst13->robustImageAccess,
                                                  &dst13->maintenance4,
                                                  &newFeatures->robustImageAccess);
                hasAdded = true;
            }
        } break;

        default:
            break;
        }
    }

    return hasAdded;
}

static void VULKAN_INTERNAL_AddOptInVulkanOptions(SDL_PropertiesID props, VulkanRenderer *renderer, VulkanFeatures *features)
{
    if (SDL_HasProperty(props, SDL_PROP_GPU_DEVICE_CREATE_VULKAN_OPTIONS_POINTER)) {
        SDL_GPUVulkanOptions *options = (SDL_GPUVulkanOptions *)SDL_GetPointerProperty(props, SDL_PROP_GPU_DEVICE_CREATE_VULKAN_OPTIONS_POINTER, NULL);
        if (options) {
            features->usesCustomVulkanOptions = true;
            features->desiredApiVersion = options->vulkan_api_version;

            SDL_zero(features->desiredVulkan11DeviceFeatures);
            SDL_zero(features->desiredVulkan12DeviceFeatures);
            SDL_zero(features->desiredVulkan13DeviceFeatures);
            features->desiredVulkan11DeviceFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
            features->desiredVulkan12DeviceFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
            features->desiredVulkan13DeviceFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;

            // Handle requested device features
            VkPhysicalDeviceFeatures *vk10Features = &features->desiredVulkan10DeviceFeatures;
            VkPhysicalDeviceVulkan11Features *vk11Features = &features->desiredVulkan11DeviceFeatures;
            VkPhysicalDeviceVulkan12Features *vk12Features = &features->desiredVulkan12DeviceFeatures;
            VkPhysicalDeviceVulkan13Features *vk13Features = &features->desiredVulkan13DeviceFeatures;

            if (options->vulkan_10_physical_device_features) {
                VkPhysicalDeviceFeatures *deviceFeatures = (VkPhysicalDeviceFeatures *)options->vulkan_10_physical_device_features;
                VULKAN_INTERNAL_AddDeviceFeatures(&vk10Features->robustBufferAccess,
                                                  &vk10Features->inheritedQueries,
                                                  &deviceFeatures->robustBufferAccess);
            }

            int minorVersion = VK_API_VERSION_MINOR(features->desiredApiVersion);
            bool supportsHigherLevelFeatures = minorVersion > 0;
            if (supportsHigherLevelFeatures && options->feature_list) {
                if (minorVersion < 2) {
                    // Iterate through the entire list and combine all requested features
                    VkBaseOutStructure *nextStructure = (VkBaseOutStructure *)options->feature_list;
                    while (nextStructure) {
                        VULKAN_INTERNAL_TryAddDeviceFeatures_Vulkan_11(vk10Features, vk11Features, nextStructure);
                        nextStructure = nextStructure->pNext;
                    }
                } else {
                    // Iterate through the entire list and combine all requested features
                    VkBaseOutStructure *nextStructure = (VkBaseOutStructure *)options->feature_list;
                    while (nextStructure) {
                        VULKAN_INTERNAL_TryAddDeviceFeatures_Vulkan_12_Or_Later(vk10Features,
                                                                                vk11Features,
                                                                                vk12Features,
                                                                                vk13Features,
                                                                                features->desiredApiVersion,
                                                                                nextStructure);
                        nextStructure = nextStructure->pNext;
                    }
                }
            }

            features->additionalDeviceExtensionCount = options->device_extension_count;
            features->additionalDeviceExtensionNames = options->device_extension_names;
            features->additionalInstanceExtensionCount = options->instance_extension_count;
            features->additionalInstanceExtensionNames = options->instance_extension_names;
        } else if (renderer->debugMode) {
            SDL_LogWarn(SDL_LOG_CATEGORY_GPU,
                        "VULKAN_INTERNAL_AddOptInVulkanOptions: Additional options property was set, but value was null. This may be a bug.");
        }
    }
}

static Uint8 VULKAN_INTERNAL_CreateInstance(VulkanRenderer *renderer, VulkanFeatures *features)
{
    VkResult vulkanResult;
    VkApplicationInfo appInfo;
    VkInstanceCreateFlags createFlags;
    const char *const *originalInstanceExtensionNames;
    const char **instanceExtensionNames;
    Uint32 instanceExtensionCount;
    VkInstanceCreateInfo createInfo;
    static const char *layerNames[] = { "VK_LAYER_KHRONOS_validation" };

    appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    appInfo.pNext = NULL;
    appInfo.pApplicationName = NULL;
    appInfo.applicationVersion = 0;
    appInfo.pEngineName = "SDLGPU";
    appInfo.engineVersion = SDL_VERSION;
    appInfo.apiVersion = SDL_max(features->desiredApiVersion, renderer->minimumVkVersion);
    if (!features->usesCustomVulkanOptions &&
        (features->requestBindless || features->requestRayTracing) &&
        renderer->xrAllowsVulkan12 &&
        appInfo.apiVersion < VK_API_VERSION_1_2) {
        PFN_vkEnumerateInstanceVersion enumerateVersion =
            (PFN_vkEnumerateInstanceVersion)vkGetInstanceProcAddr(NULL, "vkEnumerateInstanceVersion");
        if (enumerateVersion != NULL) {
            Uint32 loaderVersion = VK_API_VERSION_1_0;
            if (enumerateVersion(&loaderVersion) == VK_SUCCESS && loaderVersion >= VK_API_VERSION_1_2) {
                appInfo.apiVersion = VK_API_VERSION_1_2;
            }
        }
    }
    renderer->instanceApiVersion = appInfo.apiVersion;

    createFlags = 0;

    originalInstanceExtensionNames = SDL_Vulkan_GetInstanceExtensions(&instanceExtensionCount);
    if (!originalInstanceExtensionNames) {
        SDL_LogError(
            SDL_LOG_CATEGORY_GPU,
            "SDL_Vulkan_GetInstanceExtensions(): getExtensionCount: %s",
            SDL_GetError());

        return 0;
    }

    Uint32 extraInstanceExtensionCount = features->additionalInstanceExtensionCount;
    const char** extraInstanceExtensionNames = features->additionalInstanceExtensionNames;

    /* Extra space for the following extensions:
     * VK_KHR_get_physical_device_properties2
     * VK_EXT_swapchain_colorspace
     * VK_EXT_debug_utils
     *
     * Plus additional opt-in extensions.
     */
    instanceExtensionNames = SDL_stack_alloc(
        const char *,
        instanceExtensionCount + 3 + extraInstanceExtensionCount);
    const char** nextInstanceExtensionNamePtr = instanceExtensionNames;
    SDL_memcpy((void *)nextInstanceExtensionNamePtr, originalInstanceExtensionNames, instanceExtensionCount * sizeof(const char *));
    nextInstanceExtensionNamePtr += instanceExtensionCount;

    if (extraInstanceExtensionCount > 0) {
        SDL_memcpy((void *)nextInstanceExtensionNamePtr, extraInstanceExtensionNames, extraInstanceExtensionCount * sizeof(const char *));
        nextInstanceExtensionNamePtr += extraInstanceExtensionCount;
    }

    int firstUnsupportedExtensionIndex = 0;
    if (!VULKAN_INTERNAL_CheckInstanceExtensions(
            instanceExtensionNames,
            instanceExtensionCount + extraInstanceExtensionCount,
            &renderer->supportsDebugUtils,
            &renderer->supportsColorspace,
            &renderer->supportsPhysicalDeviceProperties2,
            &firstUnsupportedExtensionIndex)) {
        if (renderer->debugMode) {
            SDL_LogError(SDL_LOG_CATEGORY_GPU,
                         "Required Vulkan instance extension '%s' not supported",
                         instanceExtensionNames[firstUnsupportedExtensionIndex]);
        }
        SDL_SetError("Required Vulkan instance extension '%s' not supported",
                     instanceExtensionNames[firstUnsupportedExtensionIndex]);
        SDL_stack_free((char *)instanceExtensionNames);
        return false;
    }

    if (renderer->supportsDebugUtils) {
        // Append the debug extension
        *nextInstanceExtensionNamePtr++ = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
        instanceExtensionCount++;
    } else {
        SDL_LogWarn(
            SDL_LOG_CATEGORY_GPU,
            "%s is not supported!",
            VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    }

    if (renderer->supportsColorspace) {
        // Append colorspace extension
        *nextInstanceExtensionNamePtr++ = VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME;
        instanceExtensionCount++;
    }

    if (renderer->supportsPhysicalDeviceProperties2) {
        // Append KHR_physical_device_properties2 extension
        *nextInstanceExtensionNamePtr++ = VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
        instanceExtensionCount++;
    }

    createInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    createInfo.pNext = NULL;
    createInfo.flags = createFlags;
    createInfo.pApplicationInfo = &appInfo;
    createInfo.ppEnabledLayerNames = layerNames;
    createInfo.enabledExtensionCount = instanceExtensionCount + extraInstanceExtensionCount;
    createInfo.ppEnabledExtensionNames = instanceExtensionNames;
    if (renderer->debugMode) {
        createInfo.enabledLayerCount = SDL_arraysize(layerNames);
        if (!VULKAN_INTERNAL_CheckValidationLayers(
                layerNames,
                createInfo.enabledLayerCount)) {
            SDL_LogWarn(SDL_LOG_CATEGORY_GPU, "Validation layers not found, continuing without validation");
            createInfo.enabledLayerCount = 0;
        } else {
            SDL_LogInfo(SDL_LOG_CATEGORY_GPU, "Validation layers enabled, expect debug level performance!");
        }
    } else {
        createInfo.enabledLayerCount = 0;
    }

#ifdef HAVE_GPU_OPENXR
    if (renderer->xrInstance) {
        XrResult xrResult;
        PFN_xrCreateVulkanInstanceKHR xrCreateVulkanInstanceKHR;
        if ((xrResult = xrGetInstanceProcAddr(renderer->xrInstance, "xrCreateVulkanInstanceKHR", (PFN_xrVoidFunction *)&xrCreateVulkanInstanceKHR)) != XR_SUCCESS) {
            SDL_LogDebug(SDL_LOG_CATEGORY_GPU, "Failed to get xrCreateVulkanInstanceKHR");
            SDL_stack_free((char *)instanceExtensionNames);
            return 0;
        }

        XrVulkanInstanceCreateInfoKHR xrCreateInfo;
        SDL_zero(xrCreateInfo);
        xrCreateInfo.type = XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR;
        xrCreateInfo.vulkanCreateInfo = &createInfo;
        xrCreateInfo.systemId = renderer->xrSystemId;
        xrCreateInfo.pfnGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)SDL_Vulkan_GetVkGetInstanceProcAddr();
        SDL_assert(xrCreateInfo.pfnGetInstanceProcAddr);
        if ((xrResult = xrCreateVulkanInstanceKHR(renderer->xrInstance, &xrCreateInfo, &renderer->instance, &vulkanResult)) != XR_SUCCESS) {
            SDL_LogDebug(SDL_LOG_CATEGORY_GPU, "Failed to create vulkan instance, reason %d, %d", xrResult, vulkanResult);
            SDL_stack_free((char *)instanceExtensionNames);
            return 0;
        }
    } else
#endif // HAVE_GPU_OPENXR
    {
        vulkanResult = vkCreateInstance(&createInfo, NULL, &renderer->instance);
    }
    SDL_stack_free((char *)instanceExtensionNames);

    if (vulkanResult != VK_SUCCESS) {
        CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkCreateInstance, 0);
    }

    return 1;
}

static bool VULKAN_INTERNAL_GetDeviceRank(
    VulkanRenderer *renderer,
    VkPhysicalDevice physicalDevice,
    VulkanExtensions *physicalDeviceExtensions,
    Uint64 *deviceRank)
{
    static const Uint8 DEVICE_PRIORITY_HIGHPERFORMANCE[] = {
        0, // VK_PHYSICAL_DEVICE_TYPE_OTHER
        3, // VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU
        4, // VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU
        2, // VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU
        1  // VK_PHYSICAL_DEVICE_TYPE_CPU
    };
    static const Uint8 DEVICE_PRIORITY_LOWPOWER[] = {
        0, // VK_PHYSICAL_DEVICE_TYPE_OTHER
        4, // VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU
        3, // VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU
        2, // VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU
        1  // VK_PHYSICAL_DEVICE_TYPE_CPU
    };
    const Uint8 *devicePriority = renderer->preferLowPower ? DEVICE_PRIORITY_LOWPOWER : DEVICE_PRIORITY_HIGHPERFORMANCE;
    bool isConformant;

    VkPhysicalDeviceType deviceType;
    VkPhysicalDeviceProperties2KHR physicalDeviceProperties;
    if (physicalDeviceExtensions->KHR_driver_properties || physicalDeviceExtensions->MSFT_layered_driver) {
        VkPhysicalDeviceDriverPropertiesKHR physicalDeviceDriverProperties = { 0 };
        VkPhysicalDeviceLayeredDriverPropertiesMSFT physicalDeviceLayeredDriverProperties = { 0 };
        void** ppNext = &physicalDeviceProperties.pNext;

        physicalDeviceProperties.sType =
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;

        if (physicalDeviceExtensions->KHR_driver_properties) {
            *ppNext = &physicalDeviceDriverProperties;
            ppNext = &physicalDeviceDriverProperties.pNext;

            physicalDeviceDriverProperties.sType =
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES_KHR;
        }

        if (physicalDeviceExtensions->MSFT_layered_driver) {
            *ppNext = &physicalDeviceLayeredDriverProperties;
            ppNext = &physicalDeviceLayeredDriverProperties.pNext;

            physicalDeviceLayeredDriverProperties.sType =
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_LAYERED_DRIVER_PROPERTIES_MSFT;
        }

        *ppNext = NULL;
        renderer->vkGetPhysicalDeviceProperties2KHR(
            physicalDevice,
            &physicalDeviceProperties);

        if (physicalDeviceExtensions->KHR_driver_properties) {
            isConformant = (physicalDeviceDriverProperties.conformanceVersion.major >= 1);
        } else {
            isConformant = true; // We can't check this, so just assume it's conformant
        }

        if (physicalDeviceExtensions->MSFT_layered_driver && physicalDeviceLayeredDriverProperties.underlyingAPI != VK_LAYERED_DRIVER_UNDERLYING_API_NONE_MSFT) {
            /* Rank Dozen above CPU, but below INTEGRATED.
             * This is needed for WSL specifically.
             */
            deviceType = VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU;

            /* Dozen hasn't been tested for conformance and it probably won't be,
             * but WSL may need this so let's be generous.
             * -flibit
             */
            isConformant = true;
        } else {
            deviceType = physicalDeviceProperties.properties.deviceType;
        }
    } else {
        renderer->vkGetPhysicalDeviceProperties(
            physicalDevice,
            &physicalDeviceProperties.properties);
        deviceType = physicalDeviceProperties.properties.deviceType;
        isConformant = true; // We can't check this, so just assume it's conformant
    }

    if (renderer->requireHardwareAcceleration) {
        if (deviceType != VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU &&
            deviceType != VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU &&
            deviceType != VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU) {
            // In addition to CPU, "Other" drivers (including layered drivers) don't count as hardware-accelerated
            return 0;
        }
    }

    /* As far as I know, the only drivers available to users that are also
     * non-conformant are incomplete Mesa drivers and Vulkan-on-12. hasvk is one
     * example of a non-conformant driver that's built by default.
     * -flibit
     */
    if (!isConformant) {
        SDL_LogWarn(SDL_LOG_CATEGORY_GPU, "Device %s is not Vulkan-conformant, skipping", physicalDeviceProperties.properties.deviceName);
        return 0;
    }

    /* Apply a large bias on the devicePriority so that we always respect the order in the priority arrays.
     * We also rank by e.g. VRAM which should have less influence than the device type.
     */
    Uint64 devicePriorityValue = devicePriority[deviceType] * 1000000;

    if (*deviceRank < devicePriorityValue) {
        /* This device outranks the best device we've found so far!
         * This includes a dedicated GPU that has less features than an
         * integrated GPU, because this is a freak case that is almost
         * never intentionally desired by the end user
         */
        *deviceRank = devicePriorityValue;
    } else if (*deviceRank > devicePriorityValue) {
        /* Device is outranked by a previous device, don't even try to
         * run a query and reset the rank to avoid overwrites
         */
        *deviceRank = 0;
        return false;
    }

    /* If we prefer high performance, sum up all device local memory (rounded to megabytes)
     * to deviceRank. In the niche case of someone having multiple dedicated GPUs in the same
     * system, this theoretically picks the most powerful one (or at least the one with the
     * most memory!)
     *
     * We do this *after* discarding all non suitable devices, which means if this computer
     * has multiple dedicated GPUs that all meet our criteria, *and* the user asked for high
     * performance, then we always pick the GPU with more VRAM.
     */
    if (!renderer->preferLowPower) {
        Uint32 i;
        Uint64 videoMemory = 0;
        VkPhysicalDeviceMemoryProperties deviceMemory;
        renderer->vkGetPhysicalDeviceMemoryProperties(physicalDevice, &deviceMemory);
        for (i = 0; i < deviceMemory.memoryHeapCount; i++) {
            VkMemoryHeap heap = deviceMemory.memoryHeaps[i];
            if (heap.flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
                videoMemory += heap.size;
            }
        }
        // Round it to megabytes (as per the vulkan spec videoMemory is in bytes)
        Uint64 videoMemoryRounded = videoMemory / 1024 / 1024;
        *deviceRank += videoMemoryRounded;
    }

    return true;
}

static Uint8 VULKAN_INTERNAL_IsDeviceSuitable(
    VulkanRenderer *renderer,
    VulkanFeatures *features,
    VkPhysicalDevice physicalDevice,
    VulkanExtensions *physicalDeviceExtensions,
    Uint32 *queueFamilyIndex)
{
    Uint32 queueFamilyCount, queueFamilyRank, queueFamilyBest;
    VkQueueFamilyProperties *queueProps;
    bool requiresWindowPresent = true;
#ifdef HAVE_GPU_OPENXR
    requiresWindowPresent = renderer->xrInstance == XR_NULL_HANDLE;
#endif
    VkPhysicalDeviceFeatures deviceFeatures;
    Uint32 i;

    renderer->vkGetPhysicalDeviceFeatures(
        physicalDevice,
        &deviceFeatures);

    if ((!deviceFeatures.independentBlend && features->desiredVulkan10DeviceFeatures.independentBlend) ||
        (!deviceFeatures.imageCubeArray && features->desiredVulkan10DeviceFeatures.imageCubeArray) ||
        (!deviceFeatures.depthClamp && features->desiredVulkan10DeviceFeatures.depthClamp) ||
        (!deviceFeatures.shaderClipDistance && features->desiredVulkan10DeviceFeatures.shaderClipDistance) ||
        (!deviceFeatures.drawIndirectFirstInstance && features->desiredVulkan10DeviceFeatures.drawIndirectFirstInstance) ||
        (!deviceFeatures.sampleRateShading && features->desiredVulkan10DeviceFeatures.sampleRateShading) ||
        (!deviceFeatures.samplerAnisotropy && features->desiredVulkan10DeviceFeatures.samplerAnisotropy) ||
        (!deviceFeatures.occlusionQueryPrecise && features->desiredVulkan10DeviceFeatures.occlusionQueryPrecise) ||
        (!deviceFeatures.fragmentStoresAndAtomics && features->desiredVulkan10DeviceFeatures.fragmentStoresAndAtomics) ||
        (!deviceFeatures.vertexPipelineStoresAndAtomics && features->desiredVulkan10DeviceFeatures.vertexPipelineStoresAndAtomics)) {
        return 0;
    }

    // Check opt-in device features
    if (features->usesCustomVulkanOptions) {
        bool supportsAllFeatures = VULKAN_INTERNAL_ValidateOptInFeatures(renderer, features, physicalDevice, &deviceFeatures);
        if (!supportsAllFeatures) {
            return 0;
        }
    }

    if (!VULKAN_INTERNAL_CheckDeviceExtensions(
            renderer,
            features,
            physicalDevice,
            physicalDeviceExtensions)) {
        return 0;
    }

    renderer->vkGetPhysicalDeviceQueueFamilyProperties(
        physicalDevice,
        &queueFamilyCount,
        NULL);

    queueProps = SDL_stack_alloc(
        VkQueueFamilyProperties,
        queueFamilyCount);
    renderer->vkGetPhysicalDeviceQueueFamilyProperties(
        physicalDevice,
        &queueFamilyCount,
        queueProps);

    queueFamilyBest = 0;
    *queueFamilyIndex = SDL_MAX_UINT32;
    for (i = 0; i < queueFamilyCount; i += 1) {
        if (!(queueProps[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) ||
            (requiresWindowPresent && !SDL_Vulkan_GetPresentationSupport(renderer->instance, physicalDevice, i))) {
            // Not a graphics family, ignore.
            continue;
        }

        /* The queue family bitflags are kind of annoying.
         *
         * We of course need a graphics family, but we ideally want the
         * _primary_ graphics family. The spec states that at least one
         * graphics family must also be a compute family, so generally
         * drivers make that the first one. But hey, maybe something
         * genuinely can't do compute or something, and FNA doesn't
         * need it, so we'll be open to a non-compute queue family.
         *
         * Additionally, it's common to see the primary queue family
         * have the transfer bit set, which is great! But this is
         * actually optional; it's impossible to NOT have transfers in
         * graphics/compute but it _is_ possible for a graphics/compute
         * family, even the primary one, to just decide not to set the
         * bitflag. Admittedly, a driver may want to isolate transfer
         * queues to a dedicated family so that queues made solely for
         * transfers can have an optimized DMA queue.
         *
         * That, or the driver author got lazy and decided not to set
         * the bit. Looking at you, Android.
         *
         * -flibit
         */
        if (queueProps[i].queueFlags & VK_QUEUE_COMPUTE_BIT) {
            if (queueProps[i].queueFlags & VK_QUEUE_TRANSFER_BIT) {
                // Has all attribs!
                queueFamilyRank = 3;
            } else {
                // Probably has a DMA transfer queue family
                queueFamilyRank = 2;
            }
        } else {
            // Just a graphics family, probably has something better
            queueFamilyRank = 1;
        }
        if (queueFamilyRank > queueFamilyBest) {
            *queueFamilyIndex = i;
            queueFamilyBest = queueFamilyRank;
        }
    }

    SDL_stack_free(queueProps);

    if (*queueFamilyIndex == SDL_MAX_UINT32) {
        // Somehow no graphics queues existed. Compute-only device?
        return 0;
    }

    // FIXME: Need better structure for checking vs storing swapchain support details
    return 1;
}

static Uint8 VULKAN_INTERNAL_DeterminePhysicalDevice(VulkanRenderer *renderer, VulkanFeatures *features)
{
    VkResult vulkanResult;
    VkPhysicalDevice *physicalDevices;
    VulkanExtensions *physicalDeviceExtensions;
    Uint32 i, physicalDeviceCount;
    Sint32 suitableIndex;
    Uint32 suitableQueueFamilyIndex;
    Uint64 highestRank;

#ifdef HAVE_GPU_OPENXR
    // When XR is enabled, let the OpenXR runtime choose the physical device
    if (renderer->xrInstance) {
        XrResult xrResult;
        VulkanExtensions xrPhysicalDeviceExtensions;
        Uint32 queueFamilyIndex;
        PFN_xrGetVulkanGraphicsDevice2KHR xrGetVulkanGraphicsDevice2KHR;

        xrResult = xrGetInstanceProcAddr(
            renderer->xrInstance,
            "xrGetVulkanGraphicsDevice2KHR",
            (PFN_xrVoidFunction *)&xrGetVulkanGraphicsDevice2KHR);
        if (xrResult != XR_SUCCESS) {
            SDL_LogError(SDL_LOG_CATEGORY_GPU, "Failed to get xrGetVulkanGraphicsDevice2KHR, result: %d", xrResult);
            return 0;
        }

        XrVulkanGraphicsDeviceGetInfoKHR graphicsDeviceGetInfo;
        SDL_zero(graphicsDeviceGetInfo);
        graphicsDeviceGetInfo.type = XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR;
        graphicsDeviceGetInfo.systemId = renderer->xrSystemId;
        graphicsDeviceGetInfo.vulkanInstance = renderer->instance;

        xrResult = xrGetVulkanGraphicsDevice2KHR(
            renderer->xrInstance,
            &graphicsDeviceGetInfo,
            &renderer->physicalDevice);
        if (xrResult != XR_SUCCESS) {
            SDL_LogError(SDL_LOG_CATEGORY_GPU, "xrGetVulkanGraphicsDevice2KHR failed, result: %d", xrResult);
            return 0;
        }

        // Verify the XR-chosen device is suitable
        if (!VULKAN_INTERNAL_IsDeviceSuitable(
                renderer,
                features,
                renderer->physicalDevice,
                &xrPhysicalDeviceExtensions,
                &queueFamilyIndex)) {
            VkPhysicalDeviceProperties properties;
            renderer->vkGetPhysicalDeviceProperties(renderer->physicalDevice, &properties);
            SDL_SetError("The runtime-selected Vulkan GPU '%s' lacks an SDL-required feature, extension or graphics queue", properties.deviceName);
            SDL_LogError(SDL_LOG_CATEGORY_GPU, "%s", SDL_GetError());
            return 0;
        }

        renderer->supports = xrPhysicalDeviceExtensions;
        renderer->queueFamilyIndex = queueFamilyIndex;
    } else
#endif // HAVE_GPU_OPENXR
    {
        vulkanResult = renderer->vkEnumeratePhysicalDevices(
            renderer->instance,
            &physicalDeviceCount,
            NULL);
        CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkEnumeratePhysicalDevices, 0);

        if (physicalDeviceCount == 0) {
            SDL_LogInfo(SDL_LOG_CATEGORY_GPU, "Failed to find any GPUs with Vulkan support");
            return 0;
        }

        physicalDevices = SDL_stack_alloc(VkPhysicalDevice, physicalDeviceCount);
        physicalDeviceExtensions = SDL_stack_alloc(VulkanExtensions, physicalDeviceCount);

        vulkanResult = renderer->vkEnumeratePhysicalDevices(
            renderer->instance,
            &physicalDeviceCount,
            physicalDevices);

        /* This should be impossible to hit, but from what I can tell this can
         * be triggered not because the array is too small, but because there
         * were drivers that turned out to be bogus, so this is the loader's way
         * of telling us that the list is now smaller than expected :shrug:
         */
        if (vulkanResult == VK_INCOMPLETE) {
            SDL_LogWarn(SDL_LOG_CATEGORY_GPU, "vkEnumeratePhysicalDevices returned VK_INCOMPLETE, will keep trying anyway...");
            vulkanResult = VK_SUCCESS;
        }

        if (vulkanResult != VK_SUCCESS) {
            SDL_LogWarn(
                SDL_LOG_CATEGORY_GPU,
                "vkEnumeratePhysicalDevices failed: %s",
                VkErrorMessages(vulkanResult));
            SDL_stack_free(physicalDevices);
            SDL_stack_free(physicalDeviceExtensions);
            return 0;
        }

        // Any suitable device will do, but we'd like the best
        suitableIndex = -1;
        suitableQueueFamilyIndex = 0;
        highestRank = 0;
        for (i = 0; i < physicalDeviceCount; i += 1) {
            Uint32 queueFamilyIndex;
            Uint64 deviceRank;

            if (!VULKAN_INTERNAL_IsDeviceSuitable(
                    renderer,
                    features,
                    physicalDevices[i],
                    &physicalDeviceExtensions[i],
                    &queueFamilyIndex)) {
                // Device does not meet the minimum requirements, skip it entirely
                continue;
            }

            deviceRank = highestRank;
            if (VULKAN_INTERNAL_GetDeviceRank(
                    renderer,
                    physicalDevices[i],
                    &physicalDeviceExtensions[i],
                    &deviceRank)) {
                /* Use this for rendering.
                 * Note that this may override a previous device that
                 * supports rendering, but shares the same device rank.
                 */
                suitableIndex = i;
                suitableQueueFamilyIndex = queueFamilyIndex;
                highestRank = deviceRank;
            }
        }

        if (suitableIndex != -1) {
            renderer->supports = physicalDeviceExtensions[suitableIndex];
            renderer->physicalDevice = physicalDevices[suitableIndex];
            renderer->queueFamilyIndex = suitableQueueFamilyIndex;
        } else {
            SDL_stack_free(physicalDevices);
            SDL_stack_free(physicalDeviceExtensions);
            return 0;
        }

        SDL_stack_free(physicalDevices);
        SDL_stack_free(physicalDeviceExtensions);
    }

    renderer->physicalDeviceProperties.sType =
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    if (renderer->supports.KHR_driver_properties) {
        renderer->physicalDeviceDriverProperties.sType =
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES_KHR;
        renderer->physicalDeviceDriverProperties.pNext = NULL;

        renderer->physicalDeviceProperties.pNext =
            &renderer->physicalDeviceDriverProperties;

        renderer->vkGetPhysicalDeviceProperties2KHR(
            renderer->physicalDevice,
            &renderer->physicalDeviceProperties);
    } else {
        renderer->physicalDeviceProperties.pNext = NULL;

        renderer->vkGetPhysicalDeviceProperties(
            renderer->physicalDevice,
            &renderer->physicalDeviceProperties.properties);
    }

    if (renderer->physicalDeviceProperties.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) {
        SDL_LogWarn(SDL_LOG_CATEGORY_GPU, "Selected Vulkan device is CPU-based, this is rarely intentional");
    }

    renderer->vkGetPhysicalDeviceMemoryProperties(
        renderer->physicalDevice,
        &renderer->memoryProperties);

    return 1;
}

#include "af_vulkan_multiview.h"
#include "sdl_vulkan_foveation.h"

static Uint8 VULKAN_INTERNAL_CreateLogicalDevice(
    VulkanRenderer *renderer,
    VulkanFeatures *features)
{
    VkResult vulkanResult;
    VkDeviceCreateInfo deviceCreateInfo;
    VkPhysicalDeviceFeatures haveDeviceFeatures;
    const char **deviceExtensions;
    Uint32 extensionCount, i;

    VkDeviceQueueCreateInfo queueCreateInfo;
    float queuePriority = 1.0f;

    queueCreateInfo.sType =
        VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queueCreateInfo.pNext = NULL;
    queueCreateInfo.flags = 0;
    queueCreateInfo.queueFamilyIndex = renderer->queueFamilyIndex;
    queueCreateInfo.queueCount = 1;
    queueCreateInfo.pQueuePriorities = &queuePriority;

    // check feature support

    renderer->vkGetPhysicalDeviceFeatures(
        renderer->physicalDevice,
        &haveDeviceFeatures);

    // specifying used device features

    if (haveDeviceFeatures.fillModeNonSolid) {
        features->desiredVulkan10DeviceFeatures.fillModeNonSolid = VK_TRUE;
        renderer->supportsFillModeNonSolid = true;
    }

    if (haveDeviceFeatures.multiDrawIndirect) {
        features->desiredVulkan10DeviceFeatures.multiDrawIndirect = VK_TRUE;
        renderer->supportsMultiDrawIndirect = true;
    }

    if (haveDeviceFeatures.multiViewport) {
        features->desiredVulkan10DeviceFeatures.multiViewport = VK_TRUE;
        renderer->supportsMultiViewport = true;
        renderer->maxViewports = SDL_min(
            renderer->physicalDeviceProperties.properties.limits.maxViewports,
            (Uint32)MAX_VIEWPORT_COUNT);
        if (renderer->maxViewports == 0) {
            renderer->maxViewports = 1;
        }
    } else {
        renderer->supportsMultiViewport = false;
        renderer->maxViewports = 1;
    }

    const Uint32 instanceVersion =
        renderer->instanceApiVersion != 0
            ? renderer->instanceApiVersion
            : SDL_max(features->desiredApiVersion, renderer->minimumVkVersion);
    const Uint32 version = SDL_min(
        instanceVersion,
        renderer->physicalDeviceProperties.properties.apiVersion);
    const bool coreMultiview = version >= VK_API_VERSION_1_1;
    AF_QueryMultiview(renderer, coreMultiview);

    if (features->requestFoveation) {
        VULKAN_INTERNAL_QueryFoveation(renderer, version);
    }

    VkPhysicalDeviceVulkan12Features vk12Supported;
    SDL_zero(vk12Supported);
    bool hasVk12FeatureQuery = false;
    if (version >= VK_API_VERSION_1_2) {
        PFN_vkGetPhysicalDeviceFeatures2 getFeatures2 =
            (PFN_vkGetPhysicalDeviceFeatures2)vkGetInstanceProcAddr(renderer->instance, "vkGetPhysicalDeviceFeatures2");
        if (getFeatures2 != NULL) {
            VkPhysicalDeviceFeatures2 features2;
            SDL_zero(features2);
            vk12Supported.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
            features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
            features2.pNext = &vk12Supported;
            getFeatures2(renderer->physicalDevice, &features2);
            hasVk12FeatureQuery = true;
        }
    }

    renderer->supportsBindless = false;
    renderer->supportsBindlessVariableCount = false;
    renderer->bindlessMaxTextures = 0;
    renderer->bindlessMaxSamplers = 0;
    renderer->bindlessMaxBuffers = 0;
    if (features->requestBindless &&
        hasVk12FeatureQuery &&
        renderer->physicalDeviceProperties.properties.limits.maxBoundDescriptorSets >= 5) {
        PFN_vkGetPhysicalDeviceProperties2 getProperties2 =
            (PFN_vkGetPhysicalDeviceProperties2)vkGetInstanceProcAddr(renderer->instance, "vkGetPhysicalDeviceProperties2");
        if (getProperties2 != NULL) {
            VkPhysicalDeviceDescriptorIndexingProperties diProps;
            VkPhysicalDeviceProperties2 props2;
            SDL_zero(diProps);
            SDL_zero(props2);
            diProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_PROPERTIES;
            props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
            props2.pNext = &diProps;
            getProperties2(renderer->physicalDevice, &props2);

            if (vk12Supported.descriptorIndexing &&
                vk12Supported.descriptorBindingSampledImageUpdateAfterBind &&
                vk12Supported.descriptorBindingStorageBufferUpdateAfterBind &&
                vk12Supported.descriptorBindingPartiallyBound &&
                vk12Supported.runtimeDescriptorArray &&
                vk12Supported.shaderSampledImageArrayNonUniformIndexing &&
                vk12Supported.shaderStorageBufferArrayNonUniformIndexing) {
                const Uint32 maxTex = SDL_min(
                    16384u,
                    SDL_min(diProps.maxDescriptorSetUpdateAfterBindSampledImages,
                            diProps.maxPerStageDescriptorUpdateAfterBindSampledImages));
                const Uint32 maxSmp = SDL_min(
                    256u,
                    SDL_min(diProps.maxDescriptorSetUpdateAfterBindSamplers,
                            diProps.maxPerStageDescriptorUpdateAfterBindSamplers));
                const Uint32 maxBuf = SDL_min(
                    4096u,
                    SDL_min(diProps.maxDescriptorSetUpdateAfterBindStorageBuffers,
                            diProps.maxPerStageDescriptorUpdateAfterBindStorageBuffers));
                if (maxTex >= 256 && maxSmp >= 16 && maxBuf >= 64) {
                    renderer->supportsBindless = true;
                    renderer->supportsBindlessVariableCount = (vk12Supported.descriptorBindingVariableDescriptorCount == VK_TRUE);
                    renderer->bindlessMaxTextures = maxTex;
                    renderer->bindlessMaxSamplers = maxSmp;
                    renderer->bindlessMaxBuffers = maxBuf;
                }
            }
        }
    }

    renderer->supportsRayTracing = false;
    renderer->supportsBufferDeviceAddress = false;
    renderer->rtScratchAlignment = 0;
    if (features->requestRayTracing &&
        hasVk12FeatureQuery &&
        vk12Supported.bufferDeviceAddress &&
        renderer->supports.KHR_acceleration_structure &&
        renderer->supports.KHR_ray_query &&
        renderer->supports.KHR_deferred_host_operations) {
        PFN_vkGetPhysicalDeviceFeatures2 getFeatures2 =
            (PFN_vkGetPhysicalDeviceFeatures2)vkGetInstanceProcAddr(renderer->instance, "vkGetPhysicalDeviceFeatures2");
        PFN_vkGetPhysicalDeviceProperties2 getProperties2 =
            (PFN_vkGetPhysicalDeviceProperties2)vkGetInstanceProcAddr(renderer->instance, "vkGetPhysicalDeviceProperties2");
        if (getFeatures2 != NULL && getProperties2 != NULL) {
            VkPhysicalDeviceAccelerationStructureFeaturesKHR asQuery;
            VkPhysicalDeviceRayQueryFeaturesKHR rqQuery;
            VkPhysicalDeviceFeatures2 features2;
            SDL_zero(asQuery);
            SDL_zero(rqQuery);
            SDL_zero(features2);
            asQuery.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
            rqQuery.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
            features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
            features2.pNext = &asQuery;
            asQuery.pNext = &rqQuery;
            getFeatures2(renderer->physicalDevice, &features2);

            VkPhysicalDeviceAccelerationStructurePropertiesKHR asProps;
            VkPhysicalDeviceProperties2 props2;
            SDL_zero(asProps);
            SDL_zero(props2);
            asProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR;
            props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
            props2.pNext = &asProps;
            getProperties2(renderer->physicalDevice, &props2);

            if (asQuery.accelerationStructure && rqQuery.rayQuery) {
                renderer->supportsRayTracing = true;
                renderer->supportsBufferDeviceAddress = true;
                renderer->rtScratchAlignment =
                    (asProps.minAccelerationStructureScratchOffsetAlignment > 0)
                        ? asProps.minAccelerationStructureScratchOffsetAlignment
                        : 256u;
            }
        }
    }
    // creating the logical device

    deviceCreateInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    deviceCreateInfo.pNext = NULL;
    deviceCreateInfo.flags = 0;
    deviceCreateInfo.queueCreateInfoCount = 1;
    deviceCreateInfo.pQueueCreateInfos = &queueCreateInfo;
    deviceCreateInfo.enabledLayerCount = 0;
    deviceCreateInfo.ppEnabledLayerNames = NULL;

    // Create the list of device extensions to enable (internal extension + opt-in extensions)
    extensionCount = GetDeviceExtensionCount(
        &renderer->supports);

    deviceExtensions = SDL_stack_alloc(
        const char *,
        extensionCount + features->additionalDeviceExtensionCount + 16);

    CreateDeviceExtensionArray(&renderer->supports, deviceExtensions);
    for (i = 0; i < features->additionalDeviceExtensionCount; ++i) {
        deviceExtensions[extensionCount++] = features->additionalDeviceExtensionNames[i];
    }

    const bool usesVulkan12Features =
        (version >= VK_API_VERSION_1_2) &&
        (!features->usesCustomVulkanOptions || VK_VERSION_MINOR(features->desiredApiVersion) >= 2);
    if (usesVulkan12Features && !features->usesCustomVulkanOptions) {
        SDL_zero(features->desiredVulkan11DeviceFeatures);
        SDL_zero(features->desiredVulkan12DeviceFeatures);
        features->desiredVulkan11DeviceFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
        features->desiredVulkan12DeviceFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    }
    if (usesVulkan12Features && hasVk12FeatureQuery && vk12Supported.drawIndirectCount) {
        features->desiredVulkan12DeviceFeatures.drawIndirectCount = VK_TRUE;
    }
    if (usesVulkan12Features && hasVk12FeatureQuery && vk12Supported.shaderFloat16) {
        features->desiredVulkan12DeviceFeatures.shaderFloat16 = VK_TRUE;
    }
    bool enableLegacyShaderFloat16 = false;
    if (!usesVulkan12Features && version >= VK_API_VERSION_1_1 && renderer->supports.KHR_shader_float16_int8) {
        PFN_vkGetPhysicalDeviceFeatures2 getFeatures2 =
            (PFN_vkGetPhysicalDeviceFeatures2)vkGetInstanceProcAddr(renderer->instance, "vkGetPhysicalDeviceFeatures2");
        if (getFeatures2 != NULL) {
            VkPhysicalDeviceShaderFloat16Int8Features float16Int8Supported;
            VkPhysicalDeviceFeatures2 features2;
            SDL_zero(float16Int8Supported);
            SDL_zero(features2);
            float16Int8Supported.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES;
            features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
            features2.pNext = &float16Int8Supported;
            getFeatures2(renderer->physicalDevice, &features2);
            if (float16Int8Supported.shaderFloat16) {
                enableLegacyShaderFloat16 = true;
                VULKAN_INTERNAL_AppendDeviceExtension(
                    deviceExtensions,
                    &extensionCount,
                    VK_KHR_SHADER_FLOAT16_INT8_EXTENSION_NAME);
            }
        }
    }
    if (usesVulkan12Features && renderer->supportsBindless) {
        features->desiredVulkan12DeviceFeatures.descriptorIndexing = VK_TRUE;
        features->desiredVulkan12DeviceFeatures.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
        features->desiredVulkan12DeviceFeatures.descriptorBindingStorageBufferUpdateAfterBind = VK_TRUE;
        features->desiredVulkan12DeviceFeatures.descriptorBindingPartiallyBound = VK_TRUE;
        features->desiredVulkan12DeviceFeatures.runtimeDescriptorArray = VK_TRUE;
        features->desiredVulkan12DeviceFeatures.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
        features->desiredVulkan12DeviceFeatures.shaderStorageBufferArrayNonUniformIndexing = VK_TRUE;
        if (renderer->supportsBindlessVariableCount) {
            features->desiredVulkan12DeviceFeatures.descriptorBindingVariableDescriptorCount = VK_TRUE;
        }
    }
    if (usesVulkan12Features && renderer->supportsRayTracing) {
        features->desiredVulkan12DeviceFeatures.bufferDeviceAddress = VK_TRUE;
    }
    if (renderer->supportsRayTracing) {
        VULKAN_INTERNAL_AppendDeviceExtension(deviceExtensions, &extensionCount, VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
        VULKAN_INTERNAL_AppendDeviceExtension(deviceExtensions, &extensionCount, VK_KHR_RAY_QUERY_EXTENSION_NAME);
        VULKAN_INTERNAL_AppendDeviceExtension(deviceExtensions, &extensionCount, VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
    }
    const bool coreDrawIndirectCount =
        usesVulkan12Features &&
        features->desiredVulkan12DeviceFeatures.drawIndirectCount;
    if (!usesVulkan12Features && renderer->supports.KHR_draw_indirect_count) {
        VULKAN_INTERNAL_AppendDeviceExtension(deviceExtensions, &extensionCount, VK_KHR_DRAW_INDIRECT_COUNT_EXTENSION_NAME);
    }

    if (renderer->supportsMultiview && !coreMultiview) {
        VULKAN_INTERNAL_AppendDeviceExtension(deviceExtensions, &extensionCount, VK_KHR_MULTIVIEW_EXTENSION_NAME);
    }
    const SDL_GPUFoveationMethod fovMethod = renderer->foveationState.caps.method;
    if (fovMethod == SDL_GPU_FOVEATIONMETHOD_FRAGMENT_DENSITY_MAP) {
        VULKAN_INTERNAL_AppendDeviceExtension(deviceExtensions, &extensionCount, VK_EXT_FRAGMENT_DENSITY_MAP_EXTENSION_NAME);
        if (renderer->supports.EXT_fragment_density_map2) {
            VULKAN_INTERNAL_AppendDeviceExtension(deviceExtensions, &extensionCount, VK_EXT_FRAGMENT_DENSITY_MAP_2_EXTENSION_NAME);
        }
        if (renderer->foveationState.caps.supports_offset) {
            VULKAN_INTERNAL_AppendDeviceExtension(
                deviceExtensions,
                &extensionCount,
                renderer->foveationState.usesExtOffsetExtension
                    ? VK_EXT_FRAGMENT_DENSITY_MAP_OFFSET_EXTENSION_NAME
                    : VK_QCOM_FRAGMENT_DENSITY_MAP_OFFSET_EXTENSION_NAME);
            if (version < VK_API_VERSION_1_2) {
                VULKAN_INTERNAL_AppendDeviceExtension(deviceExtensions, &extensionCount, VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME);
            }
            if (version < VK_API_VERSION_1_1) {
                VULKAN_INTERNAL_AppendDeviceExtension(deviceExtensions, &extensionCount, VK_KHR_MAINTENANCE_2_EXTENSION_NAME);
                VULKAN_INTERNAL_AppendDeviceExtension(deviceExtensions, &extensionCount, VK_KHR_MULTIVIEW_EXTENSION_NAME);
            }
        }
    } else if (fovMethod == SDL_GPU_FOVEATIONMETHOD_SHADING_RATE_IMAGE) {
        VULKAN_INTERNAL_AppendDeviceExtension(deviceExtensions, &extensionCount, VK_KHR_FRAGMENT_SHADING_RATE_EXTENSION_NAME);
        if (version < VK_API_VERSION_1_2) {
            VULKAN_INTERNAL_AppendDeviceExtension(deviceExtensions, &extensionCount, VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME);
        }
        if (version < VK_API_VERSION_1_1) {
            VULKAN_INTERNAL_AppendDeviceExtension(deviceExtensions, &extensionCount, VK_KHR_MAINTENANCE_2_EXTENSION_NAME);
            VULKAN_INTERNAL_AppendDeviceExtension(deviceExtensions, &extensionCount, VK_KHR_MULTIVIEW_EXTENSION_NAME);
        }
    }
    deviceCreateInfo.enabledExtensionCount = extensionCount;
    deviceCreateInfo.ppEnabledExtensionNames = deviceExtensions;

    VkPhysicalDeviceFeatures2 featureList;
    int minor = features->usesCustomVulkanOptions
                    ? VK_VERSION_MINOR(features->desiredApiVersion)
                    : VK_VERSION_MINOR(version);

    struct {
        VkPhysicalDevice16BitStorageFeatures storage;
        VkPhysicalDeviceMultiviewFeatures multiview;
        VkPhysicalDeviceProtectedMemoryFeatures protectedMem;
        VkPhysicalDeviceSamplerYcbcrConversionFeatures ycbcr;
        VkPhysicalDeviceShaderDrawParametersFeatures drawParams;
        VkPhysicalDeviceVariablePointersFeatures varPointers;
    } legacyFeatures;

    VkPhysicalDeviceMultiviewFeatures stereoFeatures = { 0 };
    if ((features->usesCustomVulkanOptions && minor > 0) || usesVulkan12Features) {
        void *deviceChain = (void *)deviceCreateInfo.pNext;
        features->desiredVulkan11DeviceFeatures.multiview |= renderer->supportsMultiview;
        featureList.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        featureList.features = features->desiredVulkan10DeviceFeatures;
        if (usesVulkan12Features) {
            featureList.pNext = &features->desiredVulkan11DeviceFeatures;
            features->desiredVulkan11DeviceFeatures.pNext = &features->desiredVulkan12DeviceFeatures;
            if (features->usesCustomVulkanOptions && minor > 2) {
                features->desiredVulkan12DeviceFeatures.pNext = &features->desiredVulkan13DeviceFeatures;
                features->desiredVulkan13DeviceFeatures.pNext = deviceChain;
            } else {
                features->desiredVulkan12DeviceFeatures.pNext = deviceChain;
            }
        } else {
            // Break VkPhysicalDeviceVulkan11Features into pre 1.2 structures for Vulkan 1.1 Support
            SDL_zero(legacyFeatures);

            legacyFeatures.storage.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES;
            legacyFeatures.storage.storageBuffer16BitAccess = features->desiredVulkan11DeviceFeatures.storageBuffer16BitAccess;
            legacyFeatures.storage.storageInputOutput16 = features->desiredVulkan11DeviceFeatures.storageInputOutput16;
            legacyFeatures.storage.storagePushConstant16 = features->desiredVulkan11DeviceFeatures.storagePushConstant16;
            legacyFeatures.storage.uniformAndStorageBuffer16BitAccess = features->desiredVulkan11DeviceFeatures.uniformAndStorageBuffer16BitAccess;

            legacyFeatures.multiview.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES;
            legacyFeatures.multiview.multiview = features->desiredVulkan11DeviceFeatures.multiview;
            legacyFeatures.multiview.multiviewGeometryShader = features->desiredVulkan11DeviceFeatures.multiviewGeometryShader;
            legacyFeatures.multiview.multiviewTessellationShader = features->desiredVulkan11DeviceFeatures.multiviewTessellationShader;

            legacyFeatures.protectedMem.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROTECTED_MEMORY_FEATURES;
            legacyFeatures.protectedMem.protectedMemory = features->desiredVulkan11DeviceFeatures.protectedMemory;

            legacyFeatures.ycbcr.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_YCBCR_CONVERSION_FEATURES;
            legacyFeatures.ycbcr.samplerYcbcrConversion = features->desiredVulkan11DeviceFeatures.samplerYcbcrConversion;

            legacyFeatures.drawParams.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES;
            legacyFeatures.drawParams.shaderDrawParameters = features->desiredVulkan11DeviceFeatures.shaderDrawParameters;

            legacyFeatures.varPointers.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VARIABLE_POINTERS_FEATURES;
            legacyFeatures.varPointers.variablePointers = features->desiredVulkan11DeviceFeatures.variablePointers;
            legacyFeatures.varPointers.variablePointersStorageBuffer = features->desiredVulkan11DeviceFeatures.variablePointersStorageBuffer;

            featureList.pNext = &legacyFeatures.storage;
            legacyFeatures.storage.pNext = &legacyFeatures.multiview;
            legacyFeatures.multiview.pNext = &legacyFeatures.protectedMem;
            legacyFeatures.protectedMem.pNext = &legacyFeatures.ycbcr;
            legacyFeatures.ycbcr.pNext = &legacyFeatures.drawParams;
            legacyFeatures.drawParams.pNext = &legacyFeatures.varPointers;
            legacyFeatures.varPointers.pNext = deviceChain;
        }
        deviceCreateInfo.pEnabledFeatures = NULL;
        deviceCreateInfo.pNext = &featureList;
    } else {
        deviceCreateInfo.pEnabledFeatures = &features->desiredVulkan10DeviceFeatures;
        if (renderer->supportsMultiview) {
            stereoFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES;
            stereoFeatures.multiview = VK_TRUE;
            stereoFeatures.pNext = (void *)deviceCreateInfo.pNext;
            deviceCreateInfo.pNext = &stereoFeatures;
        }
    }

    VkPhysicalDeviceShaderFloat16Int8Features float16Int8EnableFeatures = { 0 };
    if (enableLegacyShaderFloat16) {
        float16Int8EnableFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES;
        float16Int8EnableFeatures.shaderFloat16 = VK_TRUE;
        float16Int8EnableFeatures.pNext = (void *)deviceCreateInfo.pNext;
        deviceCreateInfo.pNext = &float16Int8EnableFeatures;
    }

    VkPhysicalDeviceDescriptorIndexingFeatures bindlessFeatures = { 0 };
    if (renderer->supportsBindless && !usesVulkan12Features) {
        bindlessFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES;
        bindlessFeatures.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
        bindlessFeatures.descriptorBindingStorageBufferUpdateAfterBind = VK_TRUE;
        bindlessFeatures.descriptorBindingPartiallyBound = VK_TRUE;
        bindlessFeatures.runtimeDescriptorArray = VK_TRUE;
        bindlessFeatures.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
        bindlessFeatures.shaderStorageBufferArrayNonUniformIndexing = VK_TRUE;
        if (renderer->supportsBindlessVariableCount) {
            bindlessFeatures.descriptorBindingVariableDescriptorCount = VK_TRUE;
        }
        bindlessFeatures.pNext = (void *)deviceCreateInfo.pNext;
        deviceCreateInfo.pNext = &bindlessFeatures;
    }

    VkPhysicalDeviceBufferDeviceAddressFeatures bdaEnableFeatures = { 0 };
    VkPhysicalDeviceAccelerationStructureFeaturesKHR asEnableFeatures = { 0 };
    VkPhysicalDeviceRayQueryFeaturesKHR rqEnableFeatures = { 0 };
    if (renderer->supportsRayTracing) {
        if (!usesVulkan12Features) {
            bdaEnableFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES;
            bdaEnableFeatures.bufferDeviceAddress = VK_TRUE;
            bdaEnableFeatures.pNext = (void *)deviceCreateInfo.pNext;
            deviceCreateInfo.pNext = &bdaEnableFeatures;
        }
        asEnableFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
        asEnableFeatures.accelerationStructure = VK_TRUE;
        asEnableFeatures.pNext = (void *)deviceCreateInfo.pNext;
        deviceCreateInfo.pNext = &asEnableFeatures;

        rqEnableFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
        rqEnableFeatures.rayQuery = VK_TRUE;
        rqEnableFeatures.pNext = (void *)deviceCreateInfo.pNext;
        deviceCreateInfo.pNext = &rqEnableFeatures;
    }

    VkPhysicalDeviceFragmentDensityMapFeaturesEXT densityFeatures = { 0 };
    VkPhysicalDeviceFragmentDensityMap2FeaturesEXT density2Features = { 0 };
    VkPhysicalDeviceFragmentDensityMapOffsetFeaturesEXT offsetFeatures = { 0 };
    VkPhysicalDeviceFragmentShadingRateFeaturesKHR rateFeatures = { 0 };
    if (fovMethod == SDL_GPU_FOVEATIONMETHOD_FRAGMENT_DENSITY_MAP) {
        densityFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_DENSITY_MAP_FEATURES_EXT;
        densityFeatures.fragmentDensityMap = VK_TRUE;
        densityFeatures.fragmentDensityMapDynamic = renderer->foveationState.supportsDynamic ? VK_TRUE : VK_FALSE;
        densityFeatures.fragmentDensityMapNonSubsampledImages = renderer->foveationState.supportsNonSubsampledImages ? VK_TRUE : VK_FALSE;
        densityFeatures.pNext = (void *)deviceCreateInfo.pNext;
        deviceCreateInfo.pNext = &densityFeatures;

        if (renderer->foveationState.supportsDeferred) {
            density2Features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_DENSITY_MAP_2_FEATURES_EXT;
            density2Features.fragmentDensityMapDeferred = VK_TRUE;
            density2Features.pNext = (void *)deviceCreateInfo.pNext;
            deviceCreateInfo.pNext = &density2Features;
        }
        if (renderer->foveationState.caps.supports_offset) {
            offsetFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_DENSITY_MAP_OFFSET_FEATURES_EXT;
            offsetFeatures.fragmentDensityMapOffset = VK_TRUE;
            offsetFeatures.pNext = (void *)deviceCreateInfo.pNext;
            deviceCreateInfo.pNext = &offsetFeatures;
        }
    } else if (fovMethod == SDL_GPU_FOVEATIONMETHOD_SHADING_RATE_IMAGE) {
        rateFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADING_RATE_FEATURES_KHR;
        rateFeatures.attachmentFragmentShadingRate = VK_TRUE;
        rateFeatures.pNext = (void *)deviceCreateInfo.pNext;
        deviceCreateInfo.pNext = &rateFeatures;
    }

#ifdef HAVE_GPU_OPENXR
    if (renderer->xrInstance) {
        XrResult xrResult;
        PFN_xrCreateVulkanDeviceKHR xrCreateVulkanDeviceKHR;
        if ((xrResult = xrGetInstanceProcAddr(renderer->xrInstance, "xrCreateVulkanDeviceKHR", (PFN_xrVoidFunction *)&xrCreateVulkanDeviceKHR)) != XR_SUCCESS) {
            SDL_LogDebug(SDL_LOG_CATEGORY_GPU, "Failed to get xrCreateVulkanDeviceKHR");
            SDL_stack_free((void *)deviceExtensions);
            return 0;
        }

        XrVulkanDeviceCreateInfoKHR xrDeviceCreateInfo;
        SDL_zero(xrDeviceCreateInfo);
        xrDeviceCreateInfo.type = XR_TYPE_VULKAN_DEVICE_CREATE_INFO_KHR;
        xrDeviceCreateInfo.vulkanCreateInfo = &deviceCreateInfo;
        xrDeviceCreateInfo.systemId = renderer->xrSystemId;
        xrDeviceCreateInfo.vulkanPhysicalDevice = renderer->physicalDevice;
        xrDeviceCreateInfo.pfnGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)SDL_Vulkan_GetVkGetInstanceProcAddr();
        SDL_assert(xrDeviceCreateInfo.pfnGetInstanceProcAddr);
        if ((xrResult = xrCreateVulkanDeviceKHR(renderer->xrInstance, &xrDeviceCreateInfo, &renderer->logicalDevice, &vulkanResult)) != XR_SUCCESS) {
            if (renderer->supportsRayTracing) {
                SDL_LogWarn(SDL_LOG_CATEGORY_GPU, "OpenXR Vulkan ray tracing device creation failed (xrResult=%d, vkResult=%d)", xrResult, vulkanResult);
                SDL_stack_free((void *)deviceExtensions);
                goto retry_without_raytracing;
            }
            if (fovMethod != SDL_GPU_FOVEATIONMETHOD_NONE) {
                SDL_LogWarn(SDL_LOG_CATEGORY_GPU, "OpenXR Vulkan foveation device creation failed (xrResult=%d, vkResult=%d)", xrResult, vulkanResult);
                SDL_stack_free((void *)deviceExtensions);
                goto retry_without_foveation;
            }
            SDL_LogError(SDL_LOG_CATEGORY_GPU, "Failed to create OpenXR Vulkan logical device, result %d, %d", xrResult, vulkanResult);
            SDL_stack_free((void *)deviceExtensions);
            return 0;
        }
    } else
#endif // HAVE_GPU_OPENXR
    {
        vulkanResult = renderer->vkCreateDevice(
            renderer->physicalDevice,
            &deviceCreateInfo,
            NULL,
            &renderer->logicalDevice);
    }
    SDL_stack_free((void *)deviceExtensions);
    if (vulkanResult != VK_SUCCESS && renderer->supportsRayTracing) {
        goto retry_without_raytracing;
    }
    if (vulkanResult != VK_SUCCESS && fovMethod != SDL_GPU_FOVEATIONMETHOD_NONE) {
        goto retry_without_foveation;
    }
    CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkCreateDevice, 0);

    if (renderer->supportsMultiview) {
        SDL_SetPointerProperty(renderer->props, AF_GPU_MULTIVIEW_PROPERTY, (void *)&AF_multiview);
        SDL_SetBooleanProperty(renderer->props, AF_GPU_MULTIVIEW_MSAA_PROPERTY, renderer->supportsMultiviewMSAA);
    }

    if (fovMethod == SDL_GPU_FOVEATIONMETHOD_SHADING_RATE_IMAGE) {
        renderer->createFoveatedRenderPass2 = (PFN_vkCreateRenderPass2)renderer->vkGetDeviceProcAddr(
            renderer->logicalDevice,
            version >= VK_API_VERSION_1_2 ? "vkCreateRenderPass2" : "vkCreateRenderPass2KHR");
        if (!renderer->createFoveatedRenderPass2) {
            SDL_zero(renderer->foveationState);
        }
    } else if (fovMethod == SDL_GPU_FOVEATIONMETHOD_FRAGMENT_DENSITY_MAP &&
               renderer->foveationState.caps.supports_offset) {
        renderer->cmdBeginRenderPass2 = (PFN_vkCmdBeginRenderPass2)renderer->vkGetDeviceProcAddr(
            renderer->logicalDevice,
            version >= VK_API_VERSION_1_2 ? "vkCmdBeginRenderPass2" : "vkCmdBeginRenderPass2KHR");
        renderer->cmdEndRenderPass2 = (PFN_vkCmdEndRenderPass2)renderer->vkGetDeviceProcAddr(
            renderer->logicalDevice,
            version >= VK_API_VERSION_1_2 ? "vkCmdEndRenderPass2" : "vkCmdEndRenderPass2KHR");
        if (!renderer->cmdBeginRenderPass2 || !renderer->cmdEndRenderPass2) {
            renderer->cmdBeginRenderPass2 = NULL;
            renderer->cmdEndRenderPass2 = NULL;
            renderer->foveationState.caps.supports_offset = false;
            renderer->foveationState.caps.offset_granularity_x = 0;
            renderer->foveationState.caps.offset_granularity_y = 0;
        }
    }

    // Populate legacy foveation bridge property until downstream migration completes.
    SDL_zero(renderer->foveation);
    if (renderer->foveationState.caps.method == SDL_GPU_FOVEATIONMETHOD_FRAGMENT_DENSITY_MAP ||
        renderer->foveationState.caps.method == SDL_GPU_FOVEATIONMETHOD_SHADING_RATE_IMAGE) {
        renderer->foveation.method =
            (renderer->foveationState.caps.method == SDL_GPU_FOVEATIONMETHOD_FRAGMENT_DENSITY_MAP)
                ? AF_FOVEATION_DENSITY
                : AF_FOVEATION_RATE;
        renderer->foveation.texelWidth = renderer->foveationState.caps.tile_width;
        renderer->foveation.texelHeight = renderer->foveationState.caps.tile_height;
        renderer->foveation.layered = renderer->foveationState.caps.supports_layered_map;
        SDL_memcpy(renderer->foveation.rateMask, renderer->foveationState.caps.rate_mask, sizeof(renderer->foveation.rateMask));
        renderer->foveation.begin = AF_VulkanBeginFoveated;
        SDL_SetPointerProperty(renderer->props, AF_GPU_FOVEATION_PROPERTY, &renderer->foveation);
    }

    // Load vkDevice entry points

#define VULKAN_DEVICE_FUNCTION(func)                    \
    renderer->func = (PFN_##func)                       \
                         renderer->vkGetDeviceProcAddr( \
                             renderer->logicalDevice,   \
                             #func);
#include "SDL_gpu_vulkan_vkfuncs.h"

    renderer->drawIndirectCount = NULL;
    renderer->drawIndexedIndirectCount = NULL;
    if (coreDrawIndirectCount) {
        renderer->drawIndirectCount = (PFN_vkCmdDrawIndirectCount)renderer->vkGetDeviceProcAddr(
            renderer->logicalDevice,
            "vkCmdDrawIndirectCount");
        renderer->drawIndexedIndirectCount = (PFN_vkCmdDrawIndexedIndirectCount)renderer->vkGetDeviceProcAddr(
            renderer->logicalDevice,
            "vkCmdDrawIndexedIndirectCount");
    } else if (!usesVulkan12Features && renderer->supports.KHR_draw_indirect_count) {
        renderer->drawIndirectCount = (PFN_vkCmdDrawIndirectCount)renderer->vkGetDeviceProcAddr(
            renderer->logicalDevice,
            "vkCmdDrawIndirectCountKHR");
        renderer->drawIndexedIndirectCount = (PFN_vkCmdDrawIndexedIndirectCount)renderer->vkGetDeviceProcAddr(
            renderer->logicalDevice,
            "vkCmdDrawIndexedIndirectCountKHR");
    }
    renderer->supportsDrawIndirectCount =
        (renderer->drawIndirectCount != NULL && renderer->drawIndexedIndirectCount != NULL);

    if (renderer->supportsRayTracing) {
        renderer->vkGetBufferDeviceAddress = (PFN_vkGetBufferDeviceAddress)renderer->vkGetDeviceProcAddr(
            renderer->logicalDevice, "vkGetBufferDeviceAddress");
        renderer->vkGetAccelerationStructureBuildSizesKHR = (PFN_vkGetAccelerationStructureBuildSizesKHR)renderer->vkGetDeviceProcAddr(
            renderer->logicalDevice, "vkGetAccelerationStructureBuildSizesKHR");
        renderer->vkCreateAccelerationStructureKHR = (PFN_vkCreateAccelerationStructureKHR)renderer->vkGetDeviceProcAddr(
            renderer->logicalDevice, "vkCreateAccelerationStructureKHR");
        renderer->vkDestroyAccelerationStructureKHR = (PFN_vkDestroyAccelerationStructureKHR)renderer->vkGetDeviceProcAddr(
            renderer->logicalDevice, "vkDestroyAccelerationStructureKHR");
        renderer->vkGetAccelerationStructureDeviceAddressKHR = (PFN_vkGetAccelerationStructureDeviceAddressKHR)renderer->vkGetDeviceProcAddr(
            renderer->logicalDevice, "vkGetAccelerationStructureDeviceAddressKHR");
        renderer->vkCmdBuildAccelerationStructuresKHR = (PFN_vkCmdBuildAccelerationStructuresKHR)renderer->vkGetDeviceProcAddr(
            renderer->logicalDevice, "vkCmdBuildAccelerationStructuresKHR");
        renderer->vkCmdCopyAccelerationStructureKHR = (PFN_vkCmdCopyAccelerationStructureKHR)renderer->vkGetDeviceProcAddr(
            renderer->logicalDevice, "vkCmdCopyAccelerationStructureKHR");
        renderer->vkCmdWriteAccelerationStructuresPropertiesKHR = (PFN_vkCmdWriteAccelerationStructuresPropertiesKHR)renderer->vkGetDeviceProcAddr(
            renderer->logicalDevice, "vkCmdWriteAccelerationStructuresPropertiesKHR");
        if (!renderer->vkGetBufferDeviceAddress ||
            !renderer->vkGetAccelerationStructureBuildSizesKHR ||
            !renderer->vkCreateAccelerationStructureKHR ||
            !renderer->vkDestroyAccelerationStructureKHR ||
            !renderer->vkGetAccelerationStructureDeviceAddressKHR ||
            !renderer->vkCmdBuildAccelerationStructuresKHR ||
            !renderer->vkCmdCopyAccelerationStructureKHR) {
            renderer->supportsRayTracing = false;
            renderer->supportsRayTracingCompaction = false;
            renderer->rtScratchAlignment = 0;
        } else {
            renderer->supportsRayTracingCompaction =
                (renderer->vkCmdWriteAccelerationStructuresPropertiesKHR != NULL &&
                 renderer->vkCmdCopyQueryPoolResults != NULL);
        }
    } else {
        renderer->supportsRayTracingCompaction = false;
    }

    renderer->vkGetDeviceQueue(
        renderer->logicalDevice,
        renderer->queueFamilyIndex,
        0,
        &renderer->unifiedQueue);

    return 1;

retry_without_raytracing:
    SDL_LogWarn(SDL_LOG_CATEGORY_GPU, "Vulkan ray tracing device request failed, retrying without ray tracing");
    renderer->supportsRayTracing = false;
    renderer->supportsRayTracingCompaction = false;
    renderer->supportsBufferDeviceAddress = false;
    renderer->rtScratchAlignment = 0;
    features->requestRayTracing = false;
    return VULKAN_INTERNAL_CreateLogicalDevice(renderer, features);

retry_without_foveation:
    // The driver or OpenXR runtime can reject an optional feature at logical-device creation.
    // Rebuild the feature and extension chains, retaining the runtime-selected physical device.
    SDL_LogWarn(SDL_LOG_CATEGORY_GPU, "Vulkan foveation device request failed, retrying with full-rate shading");
    SDL_zero(renderer->foveationState);
    SDL_zero(renderer->foveation);
    renderer->createFoveatedRenderPass2 = NULL;
    renderer->cmdBeginRenderPass2 = NULL;
    renderer->cmdEndRenderPass2 = NULL;
    features->requestFoveation = false;
    return VULKAN_INTERNAL_CreateLogicalDevice(renderer, features);
}

static void VULKAN_INTERNAL_LoadEntryPoints(void)
{
    // Required for MoltenVK support
    SDL_setenv_unsafe("MVK_CONFIG_FULL_IMAGE_VIEW_SWIZZLE", "1", 1);

    // PrepareDriver and CreateDevice already hold the Vulkan loader.
#ifdef HAVE_GCC_DIAGNOSTIC_PRAGMA
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
#endif
    vkGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)SDL_Vulkan_GetVkGetInstanceProcAddr();
#ifdef HAVE_GCC_DIAGNOSTIC_PRAGMA
#pragma GCC diagnostic pop
#endif
    if (vkGetInstanceProcAddr == NULL) {
        SDL_LogWarn(
            SDL_LOG_CATEGORY_GPU,
            "SDL_Vulkan_GetVkGetInstanceProcAddr(): %s",
            SDL_GetError());
        return;
    }

#define VULKAN_GLOBAL_FUNCTION(name)                                                                      \
    name = (PFN_##name)vkGetInstanceProcAddr(VK_NULL_HANDLE, #name);                                      \
    if (name == NULL) {                                                                                   \
        SDL_LogWarn(SDL_LOG_CATEGORY_GPU, "vkGetInstanceProcAddr(VK_NULL_HANDLE, \"" #name "\") failed"); \
        return;                                                                                           \
    }
#include "SDL_gpu_vulkan_vkfuncs.h"
}

static bool VULKAN_INTERNAL_PrepareVulkan(
    VulkanRenderer *renderer,
    VulkanFeatures *features,
    SDL_PropertiesID props)
{
    VULKAN_INTERNAL_LoadEntryPoints();

    SDL_zerop(features);

    if (SDL_HasProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_FOVEATION_BOOLEAN)) {
        features->requestFoveation = SDL_GetBooleanProperty(
            props,
            SDL_PROP_GPU_DEVICE_CREATE_FEATURE_FOVEATION_BOOLEAN,
            true);
    } else if (SDL_HasProperty(props, AF_GPU_FOVEATION_REQUEST_PROPERTY)) {
        features->requestFoveation = SDL_GetBooleanProperty(
            props,
            AF_GPU_FOVEATION_REQUEST_PROPERTY,
            false);
    } else {
        features->requestFoveation = true;
    }
    features->requestBindless = SDL_GetBooleanProperty(
        props,
        SDL_PROP_GPU_DEVICE_CREATE_FEATURE_BINDLESS_BOOLEAN,
        true);
    features->requestRayTracing = SDL_GetBooleanProperty(
        props,
        SDL_PROP_GPU_DEVICE_CREATE_FEATURE_RAYTRACING_BOOLEAN,
        true);

    // Opt out device features (higher compatibility in exchange for reduced functionality)
    features->desiredVulkan10DeviceFeatures.samplerAnisotropy = SDL_GetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_ANISOTROPY_BOOLEAN, true) ? VK_TRUE : VK_FALSE;
    features->desiredVulkan10DeviceFeatures.depthClamp = SDL_GetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_DEPTH_CLAMPING_BOOLEAN, true) ? VK_TRUE : VK_FALSE;
    features->desiredVulkan10DeviceFeatures.shaderClipDistance = SDL_GetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_CLIP_DISTANCE_BOOLEAN, true) ? VK_TRUE : VK_FALSE;
    features->desiredVulkan10DeviceFeatures.drawIndirectFirstInstance = SDL_GetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_INDIRECT_DRAW_FIRST_INSTANCE_BOOLEAN, true) ? VK_TRUE : VK_FALSE;
    features->desiredVulkan10DeviceFeatures.vertexPipelineStoresAndAtomics = SDL_GetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_VERTEX_STAGE_STORAGE_WRITE_BOOLEAN, true) ? VK_TRUE : VK_FALSE;

    // These features have near universal support so they are always enabled
    features->desiredVulkan10DeviceFeatures.independentBlend = VK_TRUE;
    features->desiredVulkan10DeviceFeatures.sampleRateShading = VK_TRUE;
    features->desiredVulkan10DeviceFeatures.imageCubeArray = VK_TRUE;
    features->desiredVulkan10DeviceFeatures.occlusionQueryPrecise = VK_TRUE;
    features->desiredVulkan10DeviceFeatures.fragmentStoresAndAtomics = VK_TRUE;

    // Handle opt-in device features
    VULKAN_INTERNAL_AddOptInVulkanOptions(props, renderer, features);

    renderer->requireHardwareAcceleration = SDL_GetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_VULKAN_REQUIRE_HARDWARE_ACCELERATION_BOOLEAN, false);

    if (!VULKAN_INTERNAL_CreateInstance(renderer, features)) {
        SDL_LogWarn(SDL_LOG_CATEGORY_GPU, "Vulkan: Could not create Vulkan instance");
        return false;
    }

#define VULKAN_INSTANCE_FUNCTION(func) \
    renderer->func = (PFN_##func)vkGetInstanceProcAddr(renderer->instance, #func);
#include "SDL_gpu_vulkan_vkfuncs.h"

    if (!VULKAN_INTERNAL_DeterminePhysicalDevice(renderer, features)) {
        SDL_LogWarn(SDL_LOG_CATEGORY_GPU, "Vulkan: Failed to determine a suitable physical device");
        renderer->vkDestroyInstance(renderer->instance, NULL);
        renderer->instance = VK_NULL_HANDLE;
        return false;
    }
    return true;
}

#ifdef HAVE_GPU_OPENXR
static bool VULKAN_INTERNAL_SearchForOpenXrGpuExtension(XrExtensionProperties *found_extension)
{
    XrResult result;
    Uint32 extension_count;
    Uint32 i;

    result = xrEnumerateInstanceExtensionProperties(NULL, 0, &extension_count, NULL);
    if (result != XR_SUCCESS)
        return false;

    XrExtensionProperties *extension_properties = (XrExtensionProperties *)SDL_calloc(extension_count, sizeof(XrExtensionProperties));
    if (!extension_properties) return false;
    for (i = 0; i < extension_count; i++)
        extension_properties[i].type = XR_TYPE_EXTENSION_PROPERTIES;

    result = xrEnumerateInstanceExtensionProperties(NULL, extension_count, &extension_count, extension_properties);
    if (result != XR_SUCCESS) {
        SDL_free(extension_properties);
        return false;
    }

    for (i = 0; i < extension_count; i++) {
        XrExtensionProperties extension = extension_properties[i];

        // NOTE: as generally recommended, we support KHR_vulkan_enable2 *only*
        // see https://fredemmott.com/blog/2024/11/25/best-practices-for-openxr-api-layers.html
        if (SDL_strcmp(extension.extensionName, XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME) == 0) {
            SDL_LogInfo(SDL_LOG_CATEGORY_GPU, "Found " XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME " extension");

            *found_extension = extension;

            SDL_free(extension_properties);
            return true;
        }
    }

    SDL_free(extension_properties);
    return false;
}

static XrResult VULKAN_INTERNAL_GetXrMinimumVulkanApiVersion(
    XrVersion *minimumVulkanApiVersion,
    XrVersion *maximumVulkanApiVersion,
    XrInstance instance,
    XrSystemId systemId)
{
    XrResult xrResult;

    PFN_xrGetVulkanGraphicsRequirements2KHR xrGetVulkanGraphicsRequirements2KHR;
    if ((xrResult = xrGetInstanceProcAddr(instance, "xrGetVulkanGraphicsRequirements2KHR", (PFN_xrVoidFunction *)&xrGetVulkanGraphicsRequirements2KHR)) != XR_SUCCESS) {
        SDL_LogDebug(SDL_LOG_CATEGORY_GPU, "Failed to get xrGetVulkanGraphicsRequirements2KHR");
        return xrResult;
    }

    XrGraphicsRequirementsVulkanKHR graphicsRequirementsVulkan;
    SDL_zero(graphicsRequirementsVulkan);
    graphicsRequirementsVulkan.type = XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN2_KHR;
    if ((xrResult = xrGetVulkanGraphicsRequirements2KHR(instance, systemId, &graphicsRequirementsVulkan)) != XR_SUCCESS) {
        SDL_LogDebug(SDL_LOG_CATEGORY_GPU, "Failed to get vulkan graphics requirements, got OpenXR error %d", xrResult);
        return xrResult;
    }

    *minimumVulkanApiVersion = graphicsRequirementsVulkan.minApiVersionSupported;
    if (maximumVulkanApiVersion != NULL) {
        *maximumVulkanApiVersion = graphicsRequirementsVulkan.maxApiVersionSupported;
    }
    return XR_SUCCESS;
}
#endif // HAVE_GPU_OPENXR

static bool VULKAN_PrepareDriver(SDL_VideoDevice *_this, SDL_PropertiesID props)
{
    // Set up dummy VulkanRenderer
    VulkanRenderer *renderer;
    VulkanFeatures features;
    bool result = false;

    if (!SDL_GetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_SPIRV_BOOLEAN, false)) {
        return false;
    }

    if (_this->Vulkan_CreateSurface == NULL) {
        return false;
    }

    if (!SDL_Vulkan_LoadLibrary(NULL)) {
        return false;
    }

#ifdef HAVE_GPU_OPENXR
    // XR selects the adapter when CreateDevice creates the actual instance.
    if (SDL_GetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_XR_ENABLE_BOOLEAN, false)) {
        SDL_Vulkan_UnloadLibrary();
        return true;
    }
#endif

    renderer = (VulkanRenderer *)SDL_calloc(1, sizeof(*renderer));
    if (renderer) {
        // This needs to be set early for log filtering
        renderer->debugMode = SDL_GetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_DEBUGMODE_BOOLEAN, false);

        renderer->preferLowPower = SDL_GetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_PREFERLOWPOWER_BOOLEAN, false);

        renderer->minimumVkVersion = VK_API_VERSION_1_0;
        renderer->instanceApiVersion = VK_API_VERSION_1_0;
        renderer->xrAllowsVulkan12 = true;
        result = VULKAN_INTERNAL_PrepareVulkan(renderer, &features, props);
        if (result) {
            renderer->vkDestroyInstance(renderer->instance, NULL);
        }

        SDL_free(renderer);
    }
    SDL_Vulkan_UnloadLibrary();

    return result;
}

#ifdef HAVE_GPU_OPENXR
static void VULKAN_INTERNAL_FreeXRTextureContainer(VulkanRenderer *renderer, VulkanTextureContainer *container)
{
    if (!container) {
        return;
    }
    if (container->xrFoveationTexture) {
        VULKAN_INTERNAL_FreeXRTextureContainer(renderer, container->xrFoveationTexture);
        container->xrFoveationTexture = NULL;
    }
    if (container->activeTexture) {
        VULKAN_INTERNAL_DestroyTexture(renderer, container->activeTexture);
    }
    SDL_free(container->textures);
    SDL_free(container->debugName);
    SDL_free(container);
}

static void VULKAN_INTERNAL_FreeXRTextures(VulkanRenderer *renderer, VulkanTextureContainer **containers)
{
    if (containers) {
        for (Uint32 i = 0; containers[i]; i++) {
            VULKAN_INTERNAL_FreeXRTextureContainer(renderer, containers[i]);
        }
        SDL_free(containers);
    }
}

static void VULKAN_INTERNAL_ParseXRSwapchainNextChain(
    const void *next,
    bool *outHasFoveationFDM,
    bool *outIsSubsampled,
    bool *outSupportsFdmOffset)
{
    *outHasFoveationFDM = false;
    *outIsSubsampled = false;
    *outSupportsFdmOffset = false;

    const XrBaseInStructure *node = (const XrBaseInStructure *)next;
    while (node != NULL) {
        if (node->type == XR_TYPE_SWAPCHAIN_CREATE_INFO_FOVEATION_FB) {
            const XrSwapchainCreateInfoFoveationFB *fov = (const XrSwapchainCreateInfoFoveationFB *)node;
            if ((fov->flags & XR_SWAPCHAIN_CREATE_FOVEATION_FRAGMENT_DENSITY_MAP_BIT_FB) != 0) {
                *outHasFoveationFDM = true;
            }
        } else if (node->type == XR_TYPE_VULKAN_SWAPCHAIN_CREATE_INFO_META) {
            const XrVulkanSwapchainCreateInfoMETA *meta = (const XrVulkanSwapchainCreateInfoMETA *)node;
            if ((meta->additionalCreateFlags & VK_IMAGE_CREATE_SUBSAMPLED_BIT_EXT) != 0) {
                *outIsSubsampled = true;
            }
            if ((meta->additionalCreateFlags & VK_IMAGE_CREATE_FRAGMENT_DENSITY_MAP_OFFSET_BIT_EXT) != 0) {
                *outSupportsFdmOffset = true;
            }
        }
        node = node->next;
    }
}

static VulkanTextureContainer *VULKAN_INTERNAL_WrapExternalFoveationImage(
    VulkanRenderer *renderer,
    VkImage vkImage,
    Uint32 width,
    Uint32 height,
    Uint32 layerCount,
    bool supportsFdmOffset)
{
    VulkanTextureContainer *container = SDL_calloc(1, sizeof(*container));
    VulkanTexture *texture = SDL_calloc(1, sizeof(*texture));
    if (!container || !texture) {
        SDL_free(texture);
        SDL_free(container);
        return NULL;
    }

    texture->container = container;
    texture->image = vkImage;
    texture->externallyManaged = true;
    texture->foveationMap = true;
    texture->supportsFoveationOffset = supportsFdmOffset;
    texture->imageFormat = VK_FORMAT_R8G8_UNORM;
    SDL_zero(texture->swizzle);
    texture->aspectFlags = VK_IMAGE_ASPECT_COLOR_BIT;
    texture->depth = 1;
    texture->levelCount = 1;
    texture->layerCount = layerCount;
    texture->type = (layerCount > 1) ? SDL_GPU_TEXTURETYPE_2D_ARRAY : SDL_GPU_TEXTURETYPE_2D;
    texture->usage = SDL_GPU_TEXTUREUSAGE_FOVEATION_MAP;
    SDL_SetAtomicInt(&texture->referenceCount, 0);

    VkImageViewCreateInfo viewInfo;
    SDL_zero(viewInfo);
    viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    if (renderer->foveationState.supportsDynamic) {
        viewInfo.flags |= VK_IMAGE_VIEW_CREATE_FRAGMENT_DENSITY_MAP_DYNAMIC_BIT_EXT;
    } else if (renderer->foveationState.supportsDeferred) {
        viewInfo.flags |= VK_IMAGE_VIEW_CREATE_FRAGMENT_DENSITY_MAP_DEFERRED_BIT_EXT;
    }
    viewInfo.image = vkImage;
    viewInfo.viewType = (layerCount > 1) ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format = VK_FORMAT_R8G8_UNORM;
    viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    viewInfo.subresourceRange.baseMipLevel = 0;
    viewInfo.subresourceRange.levelCount = 1;
    viewInfo.subresourceRange.baseArrayLayer = 0;
    viewInfo.subresourceRange.layerCount = layerCount;

    VkResult vulkanResult = renderer->vkCreateImageView(
        renderer->logicalDevice,
        &viewInfo,
        NULL,
        &texture->fullView);
    if (vulkanResult != VK_SUCCESS) {
        SDL_free(texture);
        SDL_free(container);
        CHECK_VULKAN_ERROR_AND_RETURN(vulkanResult, vkCreateImageView, NULL);
    }

    container->header.info.type = texture->type;
    container->header.info.format = SDL_GPU_TEXTUREFORMAT_R8G8_UNORM;
    container->header.info.usage = SDL_GPU_TEXTUREUSAGE_FOVEATION_MAP;
    container->header.info.width = width;
    container->header.info.height = height;
    container->header.info.layer_count_or_depth = layerCount;
    container->header.info.num_levels = 1;
    container->header.info.sample_count = SDL_GPU_SAMPLECOUNT_1;

    container->externallyManaged = true;
    container->canBeCycled = false;
    container->activeTexture = texture;
    container->textureCapacity = 1;
    SDL_GPU_InitTextureBacking(&container->header, false);
    container->textures = SDL_malloc(sizeof(VulkanTexture *));
    if (!container->textures) {
        VULKAN_INTERNAL_DestroyTexture(renderer, texture);
        SDL_free(container);
        return NULL;
    }
    container->textures[0] = texture;
    return container;
}
#endif

static XrResult VULKAN_DestroyXRSwapchain(
    SDL_GPURenderer *driverData,
    XrSwapchain swapchain,
    SDL_GPUTexture **swapchainImages)
{
#ifdef HAVE_GPU_OPENXR
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;
    VULKAN_Wait(driverData);
    VULKAN_INTERNAL_FreeXRTextures(renderer, (VulkanTextureContainer **)swapchainImages);
    return renderer->xr->xrDestroySwapchain(swapchain);
#else
    SDL_SetError("SDL not built with OpenXR support");
    return XR_ERROR_FUNCTION_UNSUPPORTED;
#endif
}

static SDL_GPUTextureFormat* VULKAN_GetXRSwapchainFormats(
    SDL_GPURenderer *driverData,
    XrSession session,
    int *num_formats)
{
#ifdef HAVE_GPU_OPENXR
    XrResult result;
    Uint32 i, j, num_supported_formats;
    int64_t *supported_formats;
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;

    result = renderer->xr->xrEnumerateSwapchainFormats(session, 0, &num_supported_formats, NULL);
    if (result != XR_SUCCESS) return NULL;
    supported_formats = SDL_stack_alloc(int64_t, num_supported_formats);
    result = renderer->xr->xrEnumerateSwapchainFormats(session, num_supported_formats, &num_supported_formats, supported_formats);
    if (result != XR_SUCCESS) {
        SDL_stack_free(supported_formats);
        return NULL;
    }

    SDL_GPUTextureFormat *sdl_formats = SDL_stack_alloc(SDL_GPUTextureFormat, num_supported_formats);
    uint32_t num_found_formats = 0;

    // Iterate over all formats the runtime supports
    for (i = 0; i < num_supported_formats; i++) {
        // Iterate over all formats we support
        for (j = 0; j < SDL_arraysize(SDLToVK_TextureFormat); j++) {
            if (SDLToVK_TextureFormat[j] == supported_formats[i]) {
                // Add the format match we found, linearly. The output order should match the order of the runtime.
                sdl_formats[num_found_formats++] = j;
                break;
            }
        }
    }

    SDL_stack_free(supported_formats);

    if (num_found_formats == 0) {
        SDL_SetError("Failed to find a swapchain format supported by both OpenXR and SDL");
        SDL_stack_free(sdl_formats);
        return NULL;
    }

    SDL_GPUTextureFormat *retval = (SDL_GPUTextureFormat *)SDL_calloc((size_t)num_found_formats + 1, sizeof(SDL_GPUTextureFormat));
    if (!retval) {
        SDL_stack_free(sdl_formats);
        return NULL;
    }
    SDL_memcpy(retval, sdl_formats, sizeof(SDL_GPUTextureFormat) * num_found_formats); // Copy the translated formats
    retval[num_found_formats] = SDL_GPU_TEXTUREFORMAT_INVALID; // Add a termination for good measure

    *num_formats = num_found_formats;

    SDL_stack_free(sdl_formats);

    return retval;
#else
    SDL_SetError("SDL not built with OpenXR support");
    return NULL;
#endif
}

static XrResult VULKAN_CreateXRSwapchain(
    SDL_GPURenderer *driverData,
    XrSession session,
    const XrSwapchainCreateInfo *oldCreateInfo,
    SDL_GPUTextureFormat format,
    XrSwapchain *swapchain,
    SDL_GPUTexture ***textures)
{
#ifdef HAVE_GPU_OPENXR
    XrResult result;
    Uint32 i, j;
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;

    XrSwapchainCreateInfo createInfo = *oldCreateInfo;
    XrSwapchainImageVulkan2KHR *swapchainImages = NULL;
    XrSwapchainImageFoveationVulkanFB *foveationImages = NULL;
    VulkanTextureContainer **textureContainers = NULL;
    *swapchain = XR_NULL_HANDLE;
    *textures = NULL;
    const bool isDepth = IsDepthFormat(format);
    const XrSwapchainUsageFlags attachment = isDepth ? XR_SWAPCHAIN_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
    if (!(createInfo.usageFlags & attachment) ||
        createInfo.faceCount != 1 ||
        createInfo.arraySize == 0 ||
        createInfo.mipCount == 0) {
        SDL_SetError("SDL Vulkan XR swapchains require 2D or 2D-array attachment targets");
        return XR_ERROR_FEATURE_UNSUPPORTED;
    }

    SDL_GPUSampleCount sampleCount = SDL_GPU_SAMPLECOUNT_1;
    switch (createInfo.sampleCount) {
    case 1:
        sampleCount = SDL_GPU_SAMPLECOUNT_1;
        break;
    case 2:
        sampleCount = SDL_GPU_SAMPLECOUNT_2;
        break;
    case 4:
        sampleCount = SDL_GPU_SAMPLECOUNT_4;
        break;
    case 8:
        sampleCount = SDL_GPU_SAMPLECOUNT_8;
        break;
    default:
        SDL_SetError("Unsupported OpenXR swapchain sampleCount (%u)", createInfo.sampleCount);
        return XR_ERROR_FEATURE_UNSUPPORTED;
    }
    if (sampleCount > SDL_GPU_SAMPLECOUNT_1 &&
        createInfo.arraySize > 1 &&
        !renderer->supportsMultiviewMSAA) {
        SDL_SetError("Multisampled multi-layer OpenXR swapchains require multiview MSAA support");
        return XR_ERROR_FEATURE_UNSUPPORTED;
    }

    bool hasFoveationFDM = false;
    bool isSubsampled = false;
    bool supportsFdmOffset = false;
    VULKAN_INTERNAL_ParseXRSwapchainNextChain(
        createInfo.next,
        &hasFoveationFDM,
        &isSubsampled,
        &supportsFdmOffset);

    if (hasFoveationFDM) {
        if (isDepth) {
            SDL_SetError("XR_FB_foveation_vulkan fragment density map swapchains must be color attachments");
            return XR_ERROR_FEATURE_UNSUPPORTED;
        }
        if (renderer->foveationState.caps.method != SDL_GPU_FOVEATIONMETHOD_FRAGMENT_DENSITY_MAP) {
            SDL_SetError("XR_FB_foveation_vulkan swapchains require VK_EXT_fragment_density_map support on this device");
            return XR_ERROR_FEATURE_UNSUPPORTED;
        }
        if (!renderer->foveationState.supportsNonSubsampledImages) {
            isSubsampled = true;
        }
    }
    if (isSubsampled) {
        if (!renderer->foveationState.caps.supports_subsampled_attachments) {
            SDL_SetError("Subsampled OpenXR swapchains require VK_EXT_fragment_density_map support");
            return XR_ERROR_FEATURE_UNSUPPORTED;
        }
        if (createInfo.mipCount != 1) {
            SDL_SetError("Subsampled OpenXR swapchains must have mipCount == 1");
            return XR_ERROR_FEATURE_UNSUPPORTED;
        }
    }

    createInfo.format = SDLToVK_TextureFormat[format];

    result = renderer->xr->xrCreateSwapchain(session, &createInfo, swapchain);
    if (result != XR_SUCCESS) return result;

    Uint32 swapchainImageCount;
    result = renderer->xr->xrEnumerateSwapchainImages(*swapchain, 0, &swapchainImageCount, NULL);
    if (result != XR_SUCCESS) goto fail;
    if (!swapchainImageCount) {
        result = XR_ERROR_RUNTIME_FAILURE;
        goto fail;
    }

    swapchainImages = SDL_calloc(swapchainImageCount, sizeof(*swapchainImages));
    if (!swapchainImages) goto out_of_memory;
    if (hasFoveationFDM) {
        foveationImages = SDL_calloc(swapchainImageCount, sizeof(*foveationImages));
        if (!foveationImages) goto out_of_memory;
    }
    for (i = 0; i < swapchainImageCount; i++) {
        swapchainImages[i].type = XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR;
        if (foveationImages) {
            foveationImages[i].type = XR_TYPE_SWAPCHAIN_IMAGE_FOVEATION_VULKAN_FB;
            foveationImages[i].next = NULL;
            swapchainImages[i].next = &foveationImages[i];
        }
    }

    result = renderer->xr->xrEnumerateSwapchainImages(*swapchain, swapchainImageCount, &swapchainImageCount, (XrSwapchainImageBaseHeader *)swapchainImages);
    if (result != XR_SUCCESS) goto fail;

    // The sentinel lets destruction release all wrappers even if the session is lost.
    textureContainers = SDL_calloc((size_t)swapchainImageCount + 1, sizeof(*textureContainers));
    if (!textureContainers) goto out_of_memory;

    for (Uint32 idx = 0; idx < swapchainImageCount; idx++) {
        VkImage vkImage = swapchainImages[idx].image;

        VulkanTextureContainer *container = SDL_calloc(1, sizeof(*container));
        if (!container) goto out_of_memory;
        textureContainers[idx] = container;

        VulkanTexture *texture = SDL_calloc(1, sizeof(*texture));
        if (!texture) goto out_of_memory;
        container->activeTexture = texture;
        texture->container = container;
        texture->levelCount = createInfo.mipCount;
        texture->layerCount = createInfo.arraySize;
        texture->type = createInfo.arraySize == 1 ? SDL_GPU_TEXTURETYPE_2D : SDL_GPU_TEXTURETYPE_2D_ARRAY;

        texture->imageFormat = SDLToVK_TextureFormat[format];
        texture->swizzle = SwizzleForSDLFormat(format);
        texture->depth = 1;
        // Only SDL attachment access is exposed. The runtime handles its own sampled layout transitions.
        texture->usage = (isDepth ? SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET : SDL_GPU_TEXTUREUSAGE_COLOR_TARGET) |
            (isSubsampled ? SDL_GPU_TEXTUREUSAGE_SUBSAMPLED : 0);
        texture->subsampled = isSubsampled;
        texture->supportsFoveationOffset = supportsFdmOffset;
        SDL_SetAtomicInt(&texture->referenceCount, 0);
        texture->image = vkImage;
        texture->externallyManaged = true;
        texture->aspectFlags = isDepth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
        if (IsStencilFormat(format)) texture->aspectFlags |= VK_IMAGE_ASPECT_STENCIL_BIT;

        texture->subresources = SDL_calloc(createInfo.arraySize, createInfo.mipCount * sizeof(VulkanTextureSubresource));
        if (!texture->subresources) goto out_of_memory;
        texture->subresourceCount = createInfo.arraySize * createInfo.mipCount;

        for (i = 0; i < createInfo.arraySize; i += 1) {
            for (j = 0; j < createInfo.mipCount; j += 1) {
                Uint32 subresourceIndex = VULKAN_INTERNAL_GetTextureSubresourceIndex(
                    j,
                    i,
                    createInfo.mipCount);

                VkImageView view;
                if (!VULKAN_INTERNAL_CreateRenderTargetView(renderer, texture, i, j,
                        SDLToVK_TextureFormat[format], texture->swizzle, &view)) {
                    result = XR_ERROR_RUNTIME_FAILURE;
                    goto fail;
                }
                if (isDepth) {
                    texture->subresources[subresourceIndex].depthStencilView = view;
                } else {
                    VkImageView *views = SDL_malloc(sizeof(*views));
                    if (!views) {
                        renderer->vkDestroyImageView(renderer->logicalDevice, view, NULL);
                        goto out_of_memory;
                    }
                    views[0] = view;
                    texture->subresources[subresourceIndex].renderTargetViews = views;
                }

                texture->subresources[subresourceIndex].parent = texture;
                texture->subresources[subresourceIndex].layer = i;
                texture->subresources[subresourceIndex].level = j;
            }
        }

        // xrWaitSwapchainImage grants ownership in the default color or depth/stencil attachment layout.
        container->header.info.type = texture->type;
        container->header.info.width = createInfo.width;
        container->header.info.height = createInfo.height;
        container->header.info.format = format;
        container->header.info.layer_count_or_depth = createInfo.arraySize;
        container->header.info.num_levels = createInfo.mipCount;
        container->header.info.sample_count = sampleCount;
        container->header.info.usage = texture->usage;

        container->externallyManaged = true;
        container->canBeCycled = false;
        container->activeTexture = texture;
        container->textureCapacity = 1;
        SDL_GPU_InitTextureBacking(&container->header, false);
        container->textures = SDL_malloc(
            container->textureCapacity * sizeof(VulkanTexture *));
        if (!container->textures) goto out_of_memory;
        container->textures[0] = container->activeTexture;

        if (foveationImages != NULL &&
            foveationImages[idx].image != VK_NULL_HANDLE &&
            foveationImages[idx].width > 0 &&
            foveationImages[idx].height > 0) {
            container->xrFoveationTexture = VULKAN_INTERNAL_WrapExternalFoveationImage(
                renderer,
                foveationImages[idx].image,
                foveationImages[idx].width,
                foveationImages[idx].height,
                createInfo.arraySize,
                supportsFdmOffset);
            if (!container->xrFoveationTexture) {
                result = XR_ERROR_RUNTIME_FAILURE;
                goto fail;
            }
        }
    }

    *textures = (SDL_GPUTexture **)textureContainers;
    SDL_free(foveationImages);
    SDL_free(swapchainImages);
    return XR_SUCCESS;

out_of_memory:
    result = XR_ERROR_OUT_OF_MEMORY;
fail:
    VULKAN_INTERNAL_FreeXRTextures(renderer, textureContainers);
    SDL_free(foveationImages);
    SDL_free(swapchainImages);
    renderer->xr->xrDestroySwapchain(*swapchain);
    *swapchain = XR_NULL_HANDLE;
    return result;
#else
    SDL_SetError("SDL not built with OpenXR support");
    return XR_ERROR_FUNCTION_UNSUPPORTED;
#endif
}

static SDL_GPUTexture *VULKAN_GetXRSwapchainFoveationTexture(
    SDL_GPURenderer *driverData,
    SDL_GPUTexture *swapchainTexture)
{
    (void)driverData;
    VulkanTextureContainer *container = (VulkanTextureContainer *)swapchainTexture;
    return (SDL_GPUTexture *)container->xrFoveationTexture;
}

static XrResult VULKAN_CreateXRSession(
    SDL_GPURenderer *driverData,
    const XrSessionCreateInfo *createinfo,
    XrSession *session)
{
#ifdef HAVE_GPU_OPENXR
    VulkanRenderer *renderer = (VulkanRenderer *)driverData;

    // Copy out the existing next ptr so that we can append it to the end of the chain we create
    const void *XR_MAY_ALIAS currentNextPtr = createinfo->next;

    // KHR_vulkan_enable and KHR_vulkan_enable2 share this structure, so we don't need to change any logic here to handle both
    XrGraphicsBindingVulkanKHR graphicsBinding;
    SDL_zero(graphicsBinding);
    graphicsBinding.type = XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR;
    graphicsBinding.instance = renderer->instance;
    graphicsBinding.physicalDevice = renderer->physicalDevice;
    graphicsBinding.device = renderer->logicalDevice;
    graphicsBinding.queueFamilyIndex = renderer->queueFamilyIndex;
    graphicsBinding.queueIndex = 0; // we only ever have one queue, so hardcode queue index 0
    graphicsBinding.next = currentNextPtr;

    XrSessionCreateInfo sessionCreateInfo = *createinfo;
    sessionCreateInfo.systemId = renderer->xrSystemId;
    sessionCreateInfo.next = &graphicsBinding;

    return renderer->xr->xrCreateSession(renderer->xrInstance, &sessionCreateInfo, session);
#else
    SDL_SetError("SDL not built with OpenXR support");
    return XR_ERROR_FUNCTION_UNSUPPORTED;
#endif
}

#include "af_frame_timing.h"

static void VULKAN_INTERNAL_CreatePipelineCache(
    VulkanRenderer *renderer,
    SDL_PropertiesID props)
{
    const void *initialData = SDL_GetPointerProperty(
        props,
        SDL_PROP_GPU_DEVICE_CREATE_PIPELINE_CACHE_DATA_POINTER,
        NULL);
    const Sint64 initialSize = SDL_GetNumberProperty(
        props,
        SDL_PROP_GPU_DEVICE_CREATE_PIPELINE_CACHE_SIZE_NUMBER,
        0);

    VkPipelineCacheCreateInfo cacheCreateInfo;
    SDL_zero(cacheCreateInfo);
    cacheCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
    if (initialData != NULL && initialSize > 0) {
        cacheCreateInfo.initialDataSize = (size_t)initialSize;
        cacheCreateInfo.pInitialData = initialData;
    }

    VkResult vulkanResult = renderer->vkCreatePipelineCache(
        renderer->logicalDevice,
        &cacheCreateInfo,
        NULL,
        &renderer->pipelineCache);
    if (vulkanResult != VK_SUCCESS && cacheCreateInfo.initialDataSize > 0) {
        SDL_LogWarn(
            SDL_LOG_CATEGORY_GPU,
            "Failed to seed Vulkan pipeline cache from supplied data (VkResult %d); falling back to an empty cache",
            (int)vulkanResult);
        cacheCreateInfo.initialDataSize = 0;
        cacheCreateInfo.pInitialData = NULL;
        vulkanResult = renderer->vkCreatePipelineCache(
            renderer->logicalDevice,
            &cacheCreateInfo,
            NULL,
            &renderer->pipelineCache);
    }
    if (vulkanResult != VK_SUCCESS) {
        SDL_LogWarn(
            SDL_LOG_CATEGORY_GPU,
            "Failed to create Vulkan pipeline cache (VkResult %d); continuing without pipeline caching",
            (int)vulkanResult);
        renderer->pipelineCache = VK_NULL_HANDLE;
    }

    SDL_SetBooleanProperty(
        renderer->props,
        SDL_PROP_GPU_DEVICE_CAP_PIPELINE_CACHE_BOOLEAN,
        renderer->pipelineCache != VK_NULL_HANDLE);
}

static SDL_GPUDevice *VULKAN_CreateDevice(bool debugMode, bool preferLowPower, SDL_PropertiesID props)
{
    VulkanRenderer *renderer;
    VulkanFeatures features;

    SDL_GPUDevice *result;
    Uint32 i;

    bool verboseLogs = SDL_GetBooleanProperty(
        props,
        SDL_PROP_GPU_DEVICE_CREATE_VERBOSE_BOOLEAN,
        true);

    if (!SDL_Vulkan_LoadLibrary(NULL)) {
        SDL_assert(!"This should have failed in PrepareDevice first!");
        return NULL;
    }

    renderer = (VulkanRenderer *)SDL_calloc(1, sizeof(*renderer));
    if (!renderer) {
        SDL_Vulkan_UnloadLibrary();
        return NULL;
    }

    renderer->debugMode = debugMode;
    renderer->preferLowPower = preferLowPower;
    renderer->allowedFramesInFlight = 2;
    renderer->minimumVkVersion = VK_API_VERSION_1_0;
    renderer->instanceApiVersion = VK_API_VERSION_1_0;
    renderer->xrAllowsVulkan12 = true;

#ifdef HAVE_GPU_OPENXR
    bool xr = SDL_GetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_XR_ENABLE_BOOLEAN, false);
    XrInstance *xrInstance = SDL_GetPointerProperty(props, SDL_PROP_GPU_DEVICE_CREATE_XR_INSTANCE_POINTER, NULL);
    XrSystemId *xrSystemId = SDL_GetPointerProperty(props, SDL_PROP_GPU_DEVICE_CREATE_XR_SYSTEM_ID_POINTER, NULL);

    if (xr) {
        XrExtensionProperties gpuExtension;

        if (!xrInstance) {
            SDL_SetError("You must specify an out pointer for the OpenXR instance");
            SDL_free(renderer);
            SDL_Vulkan_UnloadLibrary();
            return NULL;
        }

        if (!xrSystemId) {
            SDL_SetError("You must specify an out pointer for the OpenXR system ID");
            SDL_free(renderer);
            SDL_Vulkan_UnloadLibrary();
            return NULL;
        }

        if (!SDL_OpenXR_LoadLibrary()) {
            SDL_free(renderer);
            SDL_Vulkan_UnloadLibrary();
            return NULL;
        }

        if (!VULKAN_INTERNAL_SearchForOpenXrGpuExtension(&gpuExtension)) {
            SDL_SetError("The OpenXR runtime does not provide XR_KHR_vulkan_enable2");
            SDL_OpenXR_UnloadLibrary();
            SDL_free(renderer);
            SDL_Vulkan_UnloadLibrary();
            return NULL;
        }

        if (!SDL_OPENXR_INTERNAL_GPUInitOpenXR(debugMode, gpuExtension, props, xrInstance, xrSystemId, &renderer->xr)) {
            SDL_LogDebug(SDL_LOG_CATEGORY_GPU, "Failed to init OpenXR");
            SDL_OpenXR_UnloadLibrary();
            SDL_free(renderer);
            SDL_Vulkan_UnloadLibrary();
            return NULL;
        }

        renderer->xrInstance = *xrInstance;
        renderer->xrSystemId = *xrSystemId;

        XrVersion minimumVulkanApiVersion = 0;
        XrVersion maximumVulkanApiVersion = 0;
        if (VULKAN_INTERNAL_GetXrMinimumVulkanApiVersion(&minimumVulkanApiVersion, &maximumVulkanApiVersion, *xrInstance, *xrSystemId) != XR_SUCCESS) {
            SDL_LogDebug(SDL_LOG_CATEGORY_GPU, "Failed to get OpenXR graphics requirements");
            renderer->xr->xrDestroyInstance(*xrInstance);
            SDL_OpenXR_UnloadLibrary();
            SDL_free(renderer->xr);
            SDL_free(renderer);
            SDL_Vulkan_UnloadLibrary();
            return NULL;
        }

        renderer->minimumVkVersion = VK_MAKE_VERSION(
            XR_VERSION_MAJOR(minimumVulkanApiVersion),
            XR_VERSION_MINOR(minimumVulkanApiVersion),
            XR_VERSION_PATCH(minimumVulkanApiVersion));
        renderer->xrAllowsVulkan12 =
            (maximumVulkanApiVersion == 0) ||
            (XR_VERSION_MAJOR(maximumVulkanApiVersion) > 1) ||
            (XR_VERSION_MAJOR(maximumVulkanApiVersion) == 1 && XR_VERSION_MINOR(maximumVulkanApiVersion) >= 2);
    }
#endif // HAVE_GPU_OPENXR

    if (!VULKAN_INTERNAL_PrepareVulkan(renderer, &features, props)) {
        if (!*SDL_GetError()) SDL_SetError("Failed to initialize Vulkan");
#ifdef HAVE_GPU_OPENXR
        if (xr) {
            renderer->xr->xrDestroyInstance(*xrInstance);
            SDL_OpenXR_UnloadLibrary();
            SDL_free(renderer->xr);
        }
#endif // HAVE_GPU_OPENXR
        SDL_free(renderer);
        SDL_Vulkan_UnloadLibrary();
        return NULL;
    }

    renderer->props = SDL_CreateProperties();
    {
        bool supportsLazilyAllocatedMemory = false;
        for (i = 0; i < renderer->memoryProperties.memoryTypeCount; i += 1) {
            if ((renderer->memoryProperties.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT) != 0) {
                supportsLazilyAllocatedMemory = true;
                break;
            }
        }
        SDL_SetBooleanProperty(
            renderer->props,
            SDL_PROP_GPU_DEVICE_CAP_TRANSIENT_TEXTURES_BOOLEAN,
            supportsLazilyAllocatedMemory);
    }
    {
        Uint32 queueFamilyCount = 0;
        renderer->vkGetPhysicalDeviceQueueFamilyProperties(renderer->physicalDevice, &queueFamilyCount, NULL);
        if (renderer->queueFamilyIndex < queueFamilyCount) {
            VkQueueFamilyProperties *queueProps = (VkQueueFamilyProperties *)SDL_calloc(queueFamilyCount, sizeof(*queueProps));
            if (queueProps != NULL) {
                renderer->vkGetPhysicalDeviceQueueFamilyProperties(renderer->physicalDevice, &queueFamilyCount, queueProps);
                Uint32 validBits = queueProps[renderer->queueFamilyIndex].timestampValidBits;
                SDL_free(queueProps);
                float period = renderer->physicalDeviceProperties.properties.limits.timestampPeriod;
                if (validBits > 0 && validBits <= 64 && period > 0.0f) {
                    renderer->timestampValidBits = validBits;
                    renderer->timestampMask = (validBits == 64) ? SDL_MAX_UINT64 : ((1ULL << validBits) - 1ULL);
                    renderer->timestampPeriodNs = period;
                    renderer->supportsCommandBufferTiming = true;
                }
            }
        }
        SDL_SetBooleanProperty(
            renderer->props,
            SDL_PROP_GPU_DEVICE_CAP_COMMAND_BUFFER_TIMING_BOOLEAN,
            renderer->supportsCommandBufferTiming);
        SDL_SetBooleanProperty(
            renderer->props,
            SDL_PROP_GPU_DEVICE_CAP_TIMESTAMP_QUERIES_BOOLEAN,
            renderer->supportsCommandBufferTiming);
        SDL_SetBooleanProperty(
            renderer->props,
            SDL_PROP_GPU_DEVICE_CAP_STANDALONE_TIMESTAMPS_BOOLEAN,
            renderer->supportsCommandBufferTiming);
    }
    AF_VulkanRegisterFrameTiming(renderer);
    if (verboseLogs) {
        SDL_LogInfo(SDL_LOG_CATEGORY_GPU, "SDL_GPU Driver: Vulkan");
    }

    // Record device name
    const char *deviceName = renderer->physicalDeviceProperties.properties.deviceName;
    SDL_SetStringProperty(
        renderer->props,
        SDL_PROP_GPU_DEVICE_NAME_STRING,
        deviceName);
    if (verboseLogs) {
        SDL_LogInfo(SDL_LOG_CATEGORY_GPU, "Vulkan Device: %s", deviceName);
    }

    // Record driver version. This is provided as a backup if
    // VK_KHR_driver_properties is not available but as most drivers support it
    // this property should be rarely used.
    //
    // This uses a vendor-specific encoding and it isn't well documented. The
    // vendor ID is the registered PCI ID of the vendor and can be found in
    // online databases.
    char driverVer[64];
    Uint32 rawDriverVer = renderer->physicalDeviceProperties.properties.driverVersion;
    Uint32 vendorId = renderer->physicalDeviceProperties.properties.vendorID;
    if (vendorId == 0x10de) {
        // Nvidia uses 10|8|8|6 encoding.
        (void)SDL_snprintf(
            driverVer,
            SDL_arraysize(driverVer),
            "%d.%d.%d.%d",
            (rawDriverVer >> 22) & 0x3ff,
            (rawDriverVer >> 14) & 0xff,
            (rawDriverVer >> 6) & 0xff,
            rawDriverVer & 0x3f);
    }
#ifdef SDL_PLATFORM_WINDOWS
    else if (vendorId == 0x8086) {
        // Intel uses 18|14 encoding on Windows only.
        (void)SDL_snprintf(
            driverVer,
            SDL_arraysize(driverVer),
            "%d.%d",
            (rawDriverVer >> 14) & 0x3ffff,
            rawDriverVer & 0x3fff);
    }
#endif
    else {
        // Assume standard Vulkan 10|10|12 encoding for everything else. AMD and
        // Mesa are known to use this encoding.
        (void)SDL_snprintf(
            driverVer,
            SDL_arraysize(driverVer),
            "%d.%d.%d",
            (rawDriverVer >> 22) & 0x3ff,
            (rawDriverVer >> 12) & 0x3ff,
            rawDriverVer & 0xfff);
    }
    SDL_SetStringProperty(
        renderer->props,
        SDL_PROP_GPU_DEVICE_DRIVER_VERSION_STRING,
        driverVer);
    // Log this only if VK_KHR_driver_properties is not available.

    if (renderer->supports.KHR_driver_properties) {
        // Record driver name and version
        const char *driverName = renderer->physicalDeviceDriverProperties.driverName;
        const char *driverInfo = renderer->physicalDeviceDriverProperties.driverInfo;
        SDL_SetStringProperty(
            renderer->props,
            SDL_PROP_GPU_DEVICE_DRIVER_NAME_STRING,
            driverName);
        SDL_SetStringProperty(
            renderer->props,
            SDL_PROP_GPU_DEVICE_DRIVER_INFO_STRING,
            driverInfo);
        if (verboseLogs) {
            // FIXME: driverInfo can be a multiline string.
            SDL_LogInfo(SDL_LOG_CATEGORY_GPU, "Vulkan Driver: %s %s", driverName, driverInfo);
        }

        // Record conformance level
        if (verboseLogs) {
            char conformance[64];
            (void)SDL_snprintf(
                conformance,
                SDL_arraysize(conformance),
                "%u.%u.%u.%u",
                renderer->physicalDeviceDriverProperties.conformanceVersion.major,
                renderer->physicalDeviceDriverProperties.conformanceVersion.minor,
                renderer->physicalDeviceDriverProperties.conformanceVersion.subminor,
                renderer->physicalDeviceDriverProperties.conformanceVersion.patch);
            SDL_LogInfo(SDL_LOG_CATEGORY_GPU, "Vulkan Conformance: %s", conformance);
        }
    } else {
        if (verboseLogs) {
            SDL_LogInfo(SDL_LOG_CATEGORY_GPU, "Vulkan Driver: %s", driverVer);
        }
    }

    if (!VULKAN_INTERNAL_CreateLogicalDevice(renderer, &features)) {
        SET_STRING_ERROR("Failed to create logical device!");
        renderer->vkDestroyInstance(renderer->instance, NULL);
        SDL_DestroyProperties(renderer->props);
#ifdef HAVE_GPU_OPENXR
        if (xr) {
            renderer->xr->xrDestroyInstance(*xrInstance);
            SDL_OpenXR_UnloadLibrary();
            SDL_free(renderer->xr);
        }
#endif // HAVE_GPU_OPENXR
        SDL_free(renderer);
        SDL_Vulkan_UnloadLibrary();
        return NULL;
    }

    SDL_SetBooleanProperty(
        renderer->props,
        SDL_PROP_GPU_DEVICE_CAP_MULTI_DRAW_INDIRECT_BOOLEAN,
        renderer->supportsMultiDrawIndirect);
    SDL_SetBooleanProperty(
        renderer->props,
        SDL_PROP_GPU_DEVICE_CAP_DRAW_INDIRECT_COUNT_BOOLEAN,
        renderer->supportsDrawIndirectCount);
    SDL_SetNumberProperty(
        renderer->props,
        SDL_PROP_GPU_DEVICE_CAP_MULTIVIEW_MAX_VIEWS_NUMBER,
        (Sint64)renderer->maxMultiviewViews);
    SDL_SetBooleanProperty(
        renderer->props,
        SDL_PROP_GPU_DEVICE_CAP_MULTIVIEW_MSAA_BOOLEAN,
        renderer->supportsMultiviewMSAA);
    SDL_SetNumberProperty(
        renderer->props,
        SDL_PROP_GPU_DEVICE_CAP_MAX_VIEWPORTS_NUMBER,
        (Sint64)renderer->maxViewports);
    SDL_SetBooleanProperty(
        renderer->props,
        SDL_PROP_GPU_DEVICE_CAP_PERSISTENT_MAPPED_BUFFERS_BOOLEAN,
        true);
    SDL_SetBooleanProperty(
        renderer->props,
        SDL_PROP_GPU_DEVICE_CAP_BINDLESS_RESOURCES_BOOLEAN,
        renderer->supportsBindless);
    SDL_SetNumberProperty(
        renderer->props,
        SDL_PROP_GPU_DEVICE_CAP_BINDLESS_MAX_TEXTURES_NUMBER,
        (Sint64)renderer->bindlessMaxTextures);
    SDL_SetNumberProperty(
        renderer->props,
        SDL_PROP_GPU_DEVICE_CAP_BINDLESS_MAX_SAMPLERS_NUMBER,
        (Sint64)renderer->bindlessMaxSamplers);
    SDL_SetNumberProperty(
        renderer->props,
        SDL_PROP_GPU_DEVICE_CAP_BINDLESS_MAX_BUFFERS_NUMBER,
        (Sint64)renderer->bindlessMaxBuffers);
    SDL_SetBooleanProperty(
        renderer->props,
        SDL_PROP_GPU_DEVICE_CAP_RAYTRACING_INLINE_BOOLEAN,
        renderer->supportsRayTracing);
    SDL_SetBooleanProperty(
        renderer->props,
        SDL_PROP_GPU_DEVICE_CAP_RAYTRACING_COMPACTION_BOOLEAN,
        renderer->supportsRayTracingCompaction);
    SDL_SetNumberProperty(
        renderer->props,
        SDL_PROP_GPU_DEVICE_CAP_RAYTRACING_SCRATCH_ALIGNMENT_NUMBER,
        renderer->supportsRayTracing ? (Sint64)renderer->rtScratchAlignment : 0);
    VULKAN_INTERNAL_CreatePipelineCache(renderer, props);

    // FIXME: just move this into this function
    result = (SDL_GPUDevice *)SDL_calloc(1, sizeof(SDL_GPUDevice));
    ASSIGN_DRIVER(VULKAN)

    result->driverData = (SDL_GPURenderer *)renderer;
    result->shader_formats = SDL_GPU_SHADERFORMAT_SPIRV;

    /*
     * Create initial swapchain array
     */

    renderer->claimedWindowCapacity = 1;
    renderer->claimedWindowCount = 0;
    renderer->claimedWindows = SDL_malloc(
        renderer->claimedWindowCapacity * sizeof(WindowData *));

    // Threading

    renderer->allocatorLock = SDL_CreateMutex();
    renderer->disposeLock = SDL_CreateMutex();
    renderer->submitLock = SDL_CreateMutex();
    renderer->acquireCommandBufferLock = SDL_CreateMutex();
    renderer->acquireUniformBufferLock = SDL_CreateMutex();
    renderer->rtStagingBufferPoolLock = SDL_CreateMutex();
    renderer->renderPassFetchLock = SDL_CreateMutex();
    renderer->framebufferFetchLock = SDL_CreateMutex();
    renderer->graphicsPipelineLayoutFetchLock = SDL_CreateMutex();
    renderer->computePipelineLayoutFetchLock = SDL_CreateMutex();
    renderer->descriptorSetLayoutFetchLock = SDL_CreateMutex();
    renderer->windowLock = SDL_CreateMutex();

    /*
     * Create submitted command buffer list
     */

    renderer->submittedCommandBufferCapacity = 16;
    renderer->submittedCommandBufferCount = 0;
    renderer->submittedCommandBuffers = SDL_malloc(sizeof(VulkanCommandBuffer *) * renderer->submittedCommandBufferCapacity);

    // Memory Allocator

    renderer->memoryAllocator = (VulkanMemoryAllocator *)SDL_malloc(
        sizeof(VulkanMemoryAllocator));

    for (i = 0; i < VK_MAX_MEMORY_TYPES; i += 1) {
        renderer->memoryAllocator->subAllocators[i].memoryTypeIndex = i;
        renderer->memoryAllocator->subAllocators[i].allocations = NULL;
        renderer->memoryAllocator->subAllocators[i].allocationCount = 0;
        renderer->memoryAllocator->subAllocators[i].sortedFreeRegions = SDL_malloc(
            sizeof(VulkanMemoryFreeRegion *) * 4);
        renderer->memoryAllocator->subAllocators[i].sortedFreeRegionCount = 0;
        renderer->memoryAllocator->subAllocators[i].sortedFreeRegionCapacity = 4;
    }

    // Create uniform buffer pool

    renderer->uniformBufferPoolCount = 32;
    renderer->uniformBufferPoolCapacity = 32;
    renderer->uniformBufferPool = SDL_malloc(
        renderer->uniformBufferPoolCapacity * sizeof(VulkanUniformBuffer *));

    for (i = 0; i < renderer->uniformBufferPoolCount; i += 1) {
        renderer->uniformBufferPool[i] = VULKAN_INTERNAL_CreateUniformBuffer(
            renderer,
            UNIFORM_BUFFER_SIZE);
    }

    renderer->descriptorSetCachePoolCapacity = 8;
    renderer->descriptorSetCachePoolCount = 0;
    renderer->descriptorSetCachePool = SDL_calloc(renderer->descriptorSetCachePoolCapacity, sizeof(DescriptorSetCache *));

    SDL_SetAtomicInt(&renderer->layoutResourceID, 0);

    // Device limits

    renderer->minUBOAlignment = (Uint32)renderer->physicalDeviceProperties.properties.limits.minUniformBufferOffsetAlignment;

    // Initialize caches

    renderer->commandPoolHashTable = SDL_CreateHashTable(
        0,  // !!! FIXME: a real guess here, for a _minimum_ if not a maximum, could be useful.
        false,  // manually synchronized due to submission timing
        VULKAN_INTERNAL_CommandPoolHashFunction,
        VULKAN_INTERNAL_CommandPoolHashKeyMatch,
        VULKAN_INTERNAL_CommandPoolHashDestroy,
        (void *)renderer);

    renderer->renderPassHashTable = SDL_CreateHashTable(
        0,  // !!! FIXME: a real guess here, for a _minimum_ if not a maximum, could be useful.
        false,  // manually synchronized due to lookup timing
        VULKAN_INTERNAL_RenderPassHashFunction,
        VULKAN_INTERNAL_RenderPassHashKeyMatch,
        VULKAN_INTERNAL_RenderPassHashDestroy,
        (void *)renderer);

    renderer->framebufferHashTable = SDL_CreateHashTable(
        0,  // !!! FIXME: a real guess here, for a _minimum_ if not a maximum, could be useful.
        false,  // manually synchronized due to iteration
        VULKAN_INTERNAL_FramebufferHashFunction,
        VULKAN_INTERNAL_FramebufferHashKeyMatch,
        VULKAN_INTERNAL_FramebufferHashDestroy,
        (void *)renderer);

    renderer->graphicsPipelineResourceLayoutHashTable = SDL_CreateHashTable(
        0,  // !!! FIXME: a real guess here, for a _minimum_ if not a maximum, could be useful.
        false,  // manually synchronized due to lookup timing
        VULKAN_INTERNAL_GraphicsPipelineResourceLayoutHashFunction,
        VULKAN_INTERNAL_GraphicsPipelineResourceLayoutHashKeyMatch,
        VULKAN_INTERNAL_GraphicsPipelineResourceLayoutHashDestroy,
        (void *)renderer);

    renderer->computePipelineResourceLayoutHashTable = SDL_CreateHashTable(
        0,  // !!! FIXME: a real guess here, for a _minimum_ if not a maximum, could be useful.
        false,  // manually synchronized due to lookup timing
        VULKAN_INTERNAL_ComputePipelineResourceLayoutHashFunction,
        VULKAN_INTERNAL_ComputePipelineResourceLayoutHashKeyMatch,
        VULKAN_INTERNAL_ComputePipelineResourceLayoutHashDestroy,
        (void *)renderer);

    renderer->descriptorSetLayoutHashTable = SDL_CreateHashTable(
        0,  // !!! FIXME: a real guess here, for a _minimum_ if not a maximum, could be useful.
        false,  // manually synchronized due to lookup timing
        VULKAN_INTERNAL_DescriptorSetLayoutHashFunction,
        VULKAN_INTERNAL_DescriptorSetLayoutHashKeyMatch,
        VULKAN_INTERNAL_DescriptorSetLayoutHashDestroy,
        (void *)renderer);

    // Initialize fence pool

    renderer->fencePool.lock = SDL_CreateMutex();

    renderer->fencePool.availableFenceCapacity = 4;
    renderer->fencePool.availableFenceCount = 0;
    renderer->fencePool.availableFences = SDL_malloc(
        renderer->fencePool.availableFenceCapacity * sizeof(VulkanFenceHandle *));

    // Deferred destroy storage

    renderer->texturesToDestroyCapacity = 16;
    renderer->texturesToDestroyCount = 0;

    renderer->texturesToDestroy = (VulkanTexture **)SDL_malloc(
        sizeof(VulkanTexture *) *
        renderer->texturesToDestroyCapacity);

    renderer->buffersToDestroyCapacity = 16;
    renderer->buffersToDestroyCount = 0;

    renderer->buffersToDestroy = SDL_malloc(
        sizeof(VulkanBuffer *) *
        renderer->buffersToDestroyCapacity);

    renderer->samplersToDestroyCapacity = 16;
    renderer->samplersToDestroyCount = 0;

    renderer->samplersToDestroy = SDL_malloc(
        sizeof(VulkanSampler *) *
        renderer->samplersToDestroyCapacity);

    renderer->graphicsPipelinesToDestroyCapacity = 16;
    renderer->graphicsPipelinesToDestroyCount = 0;

    renderer->graphicsPipelinesToDestroy = SDL_malloc(
        sizeof(VulkanGraphicsPipeline *) *
        renderer->graphicsPipelinesToDestroyCapacity);

    renderer->computePipelinesToDestroyCapacity = 16;
    renderer->computePipelinesToDestroyCount = 0;

    renderer->computePipelinesToDestroy = SDL_malloc(
        sizeof(VulkanComputePipeline *) *
        renderer->computePipelinesToDestroyCapacity);

    renderer->shadersToDestroyCapacity = 16;
    renderer->shadersToDestroyCount = 0;

    renderer->shadersToDestroy = SDL_malloc(
        sizeof(VulkanShader *) *
        renderer->shadersToDestroyCapacity);

    renderer->framebuffersToDestroyCapacity = 16;
    renderer->framebuffersToDestroyCount = 0;
    renderer->framebuffersToDestroy = SDL_malloc(
        sizeof(VulkanFramebuffer *) *
        renderer->framebuffersToDestroyCapacity);

    // Defrag state

    renderer->defragInProgress = 0;

    renderer->allocationsToDefragCount = 0;
    renderer->allocationsToDefragCapacity = 4;
    renderer->allocationsToDefrag = SDL_malloc(
        renderer->allocationsToDefragCapacity * sizeof(VulkanMemoryAllocation *));

    return result;
}

SDL_GPUBootstrap VulkanDriver = {
    "vulkan",
    VULKAN_PrepareDriver,
    VULKAN_CreateDevice
};

#endif // SDL_GPU_VULKAN
