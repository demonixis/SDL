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

#ifdef SDL_GPU_METAL

#include <Metal/Metal.h>
#include <QuartzCore/CoreAnimation.h>

#include "../../video/SDL_sysvideo.h" // For SDL_IsWindowLiveResizing()

#ifdef HAVE_GPU_OPENXR
#define XR_USE_GRAPHICS_API_METAL 1
#include "../xr/SDL_openxr_internal.h"
#include "../xr/SDL_openxrdyn.h"
#include "../xr/SDL_gpu_openxr.h"
#endif

#include "../SDL_sysgpu.h"

// Defines

#define METAL_FIRST_VERTEX_BUFFER_SLOT 14
#define METAL_BINDLESS_STORAGE_BUFFER_SLOT 28
#define METAL_BINDLESS_SAMPLER_BUFFER_SLOT 29
#define METAL_BINDLESS_TEXTURE_BUFFER_SLOT 30
#define METAL_BINDLESS_MAX_TEXTURES 16384
#define METAL_BINDLESS_MAX_SAMPLERS 256
#define METAL_BINDLESS_MAX_BUFFERS 4096
#define WINDOW_PROPERTY_DATA           "SDL.internal.gpu.metal.data"
#define SDL_GPU_SHADERSTAGE_COMPUTE    2

#define TRACK_RESOURCE(resource, type, array, count, capacity)   \
    do {                                                         \
        Uint32 i;                                                \
                                                                 \
        for (i = 0; i < commandBuffer->count; i += 1) {          \
            if (commandBuffer->array[i] == (resource)) {         \
                return;                                          \
            }                                                    \
        }                                                        \
                                                                 \
        if (commandBuffer->count == commandBuffer->capacity) {   \
            commandBuffer->capacity = commandBuffer->capacity    \
                ? (commandBuffer->capacity * 2)                  \
                : 8;                                             \
            commandBuffer->array = SDL_realloc(                  \
                commandBuffer->array,                            \
                commandBuffer->capacity * sizeof(type));         \
        }                                                        \
        commandBuffer->array[commandBuffer->count] = (resource); \
        commandBuffer->count += 1;                               \
        SDL_AtomicIncRef(&(resource)->referenceCount);           \
    } while (0)

#define SET_ERROR_AND_RETURN(fmt, msg, ret)               \
    do {                                                  \
        if (renderer->debugMode) {                        \
            SDL_LogError(SDL_LOG_CATEGORY_GPU, fmt, msg); \
        }                                                 \
        SDL_SetError(fmt, msg);                           \
        return ret;                                       \
    } while (0)

#define SET_STRING_ERROR_AND_RETURN(msg, ret) SET_ERROR_AND_RETURN("%s", msg, ret)

// Blit Shaders

#include "Metal_Blit.h"

// Forward Declarations

static bool METAL_Wait(SDL_GPURenderer *driverData);
static void METAL_ReleaseWindow(
    SDL_GPURenderer *driverData,
    SDL_Window *window);
static void METAL_INTERNAL_DestroyBlitResources(SDL_GPURenderer *driverData);

// Conversions

#define RETURN_FORMAT(availability, format) \
    if (availability) { return format; } else { return MTLPixelFormatInvalid; }

static MTLPixelFormat SDLToMetal_TextureFormat(SDL_GPUTextureFormat format)
{
    switch (format) {
        case SDL_GPU_TEXTUREFORMAT_INVALID: return MTLPixelFormatInvalid;
        case SDL_GPU_TEXTUREFORMAT_A8_UNORM: return MTLPixelFormatA8Unorm;
        case SDL_GPU_TEXTUREFORMAT_R8_UNORM: return MTLPixelFormatR8Unorm;
        case SDL_GPU_TEXTUREFORMAT_R8G8_UNORM: return MTLPixelFormatRG8Unorm;
        case SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM: return MTLPixelFormatRGBA8Unorm;
        case SDL_GPU_TEXTUREFORMAT_R16_UNORM: return MTLPixelFormatR16Unorm;
        case SDL_GPU_TEXTUREFORMAT_R16G16_UNORM: return MTLPixelFormatRG16Unorm;
        case SDL_GPU_TEXTUREFORMAT_R16G16B16A16_UNORM: return MTLPixelFormatRGBA16Unorm;
        case SDL_GPU_TEXTUREFORMAT_R10G10B10A2_UNORM: return MTLPixelFormatRGB10A2Unorm;
        case SDL_GPU_TEXTUREFORMAT_B5G6R5_UNORM: RETURN_FORMAT(@available(macOS 11.0, *), MTLPixelFormatB5G6R5Unorm);
        case SDL_GPU_TEXTUREFORMAT_B5G5R5A1_UNORM: RETURN_FORMAT(@available(macOS 11.0, *), MTLPixelFormatBGR5A1Unorm);
        case SDL_GPU_TEXTUREFORMAT_B4G4R4A4_UNORM: RETURN_FORMAT(@available(macOS 11.0, *), MTLPixelFormatABGR4Unorm);
        case SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM: return MTLPixelFormatBGRA8Unorm;
        case SDL_GPU_TEXTUREFORMAT_BC1_RGBA_UNORM: RETURN_FORMAT(@available(iOS 16.4, tvOS 16.4, *), MTLPixelFormatBC1_RGBA);
        case SDL_GPU_TEXTUREFORMAT_BC2_RGBA_UNORM: RETURN_FORMAT(@available(iOS 16.4, tvOS 16.4, *), MTLPixelFormatBC2_RGBA);
        case SDL_GPU_TEXTUREFORMAT_BC3_RGBA_UNORM: RETURN_FORMAT(@available(iOS 16.4, tvOS 16.4, *), MTLPixelFormatBC3_RGBA);
        case SDL_GPU_TEXTUREFORMAT_BC4_R_UNORM: RETURN_FORMAT(@available(iOS 16.4, tvOS 16.4, *), MTLPixelFormatBC4_RUnorm);
        case SDL_GPU_TEXTUREFORMAT_BC5_RG_UNORM: RETURN_FORMAT(@available(iOS 16.4, tvOS 16.4, *), MTLPixelFormatBC5_RGUnorm);
        case SDL_GPU_TEXTUREFORMAT_BC7_RGBA_UNORM: RETURN_FORMAT(@available(iOS 16.4, tvOS 16.4, *), MTLPixelFormatBC7_RGBAUnorm);
        case SDL_GPU_TEXTUREFORMAT_BC6H_RGB_FLOAT: RETURN_FORMAT(@available(iOS 16.4, tvOS 16.4, *), MTLPixelFormatBC6H_RGBFloat);
        case SDL_GPU_TEXTUREFORMAT_BC6H_RGB_UFLOAT: RETURN_FORMAT(@available(iOS 16.4, tvOS 16.4, *), MTLPixelFormatBC6H_RGBUfloat);
        case SDL_GPU_TEXTUREFORMAT_R8_SNORM: return MTLPixelFormatR8Snorm;
        case SDL_GPU_TEXTUREFORMAT_R8G8_SNORM: return MTLPixelFormatRG8Snorm;
        case SDL_GPU_TEXTUREFORMAT_R8G8B8A8_SNORM: return MTLPixelFormatRGBA8Snorm;
        case SDL_GPU_TEXTUREFORMAT_R16_SNORM: return MTLPixelFormatR16Snorm;
        case SDL_GPU_TEXTUREFORMAT_R16G16_SNORM: return MTLPixelFormatRG16Snorm;
        case SDL_GPU_TEXTUREFORMAT_R16G16B16A16_SNORM: return MTLPixelFormatRGBA16Snorm;
        case SDL_GPU_TEXTUREFORMAT_R16_FLOAT: return MTLPixelFormatR16Float;
        case SDL_GPU_TEXTUREFORMAT_R16G16_FLOAT: return MTLPixelFormatRG16Float;
        case SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT: return MTLPixelFormatRGBA16Float;
        case SDL_GPU_TEXTUREFORMAT_R32_FLOAT: return MTLPixelFormatR32Float;
        case SDL_GPU_TEXTUREFORMAT_R32G32_FLOAT: return MTLPixelFormatRG32Float;
        case SDL_GPU_TEXTUREFORMAT_R32G32B32A32_FLOAT: return MTLPixelFormatRGBA32Float;
        case SDL_GPU_TEXTUREFORMAT_R11G11B10_UFLOAT: return MTLPixelFormatRG11B10Float;
        case SDL_GPU_TEXTUREFORMAT_R8_UINT: return MTLPixelFormatR8Uint;
        case SDL_GPU_TEXTUREFORMAT_R8G8_UINT: return MTLPixelFormatRG8Uint;
        case SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UINT: return MTLPixelFormatRGBA8Uint;
        case SDL_GPU_TEXTUREFORMAT_R16_UINT: return MTLPixelFormatR16Uint;
        case SDL_GPU_TEXTUREFORMAT_R16G16_UINT: return MTLPixelFormatRG16Uint;
        case SDL_GPU_TEXTUREFORMAT_R16G16B16A16_UINT: return MTLPixelFormatRGBA16Uint;
        case SDL_GPU_TEXTUREFORMAT_R32_UINT: return MTLPixelFormatR32Uint;
        case SDL_GPU_TEXTUREFORMAT_R32G32_UINT: return MTLPixelFormatRG32Uint;
        case SDL_GPU_TEXTUREFORMAT_R32G32B32A32_UINT: return MTLPixelFormatRGBA32Uint;
        case SDL_GPU_TEXTUREFORMAT_R8_INT: return MTLPixelFormatR8Sint;
        case SDL_GPU_TEXTUREFORMAT_R8G8_INT: return MTLPixelFormatRG8Sint;
        case SDL_GPU_TEXTUREFORMAT_R8G8B8A8_INT: return MTLPixelFormatRGBA8Sint;
        case SDL_GPU_TEXTUREFORMAT_R16_INT: return MTLPixelFormatR16Sint;
        case SDL_GPU_TEXTUREFORMAT_R16G16_INT: return MTLPixelFormatRG16Sint;
        case SDL_GPU_TEXTUREFORMAT_R16G16B16A16_INT: return MTLPixelFormatRGBA16Sint;
        case SDL_GPU_TEXTUREFORMAT_R32_INT: return MTLPixelFormatR32Sint;
        case SDL_GPU_TEXTUREFORMAT_R32G32_INT: return MTLPixelFormatRG32Sint;
        case SDL_GPU_TEXTUREFORMAT_R32G32B32A32_INT: return MTLPixelFormatRGBA32Sint;
        case SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM_SRGB: return MTLPixelFormatRGBA8Unorm_sRGB;
        case SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM_SRGB: return MTLPixelFormatBGRA8Unorm_sRGB;
        case SDL_GPU_TEXTUREFORMAT_BC1_RGBA_UNORM_SRGB: RETURN_FORMAT(@available(iOS 16.4, tvOS 16.4, *), MTLPixelFormatBC1_RGBA_sRGB);
        case SDL_GPU_TEXTUREFORMAT_BC2_RGBA_UNORM_SRGB: RETURN_FORMAT(@available(iOS 16.4, tvOS 16.4, *), MTLPixelFormatBC2_RGBA_sRGB);
        case SDL_GPU_TEXTUREFORMAT_BC3_RGBA_UNORM_SRGB: RETURN_FORMAT(@available(iOS 16.4, tvOS 16.4, *), MTLPixelFormatBC3_RGBA_sRGB);
        case SDL_GPU_TEXTUREFORMAT_BC7_RGBA_UNORM_SRGB: RETURN_FORMAT(@available(iOS 16.4, tvOS 16.4, *), MTLPixelFormatBC7_RGBAUnorm_sRGB);
        case SDL_GPU_TEXTUREFORMAT_D16_UNORM: RETURN_FORMAT(@available(iOS 13.0, tvOS 13.0, *), MTLPixelFormatDepth16Unorm);
        case SDL_GPU_TEXTUREFORMAT_D24_UNORM:
#ifdef SDL_PLATFORM_MACOS
            return MTLPixelFormatDepth24Unorm_Stencil8;
#else
            return MTLPixelFormatInvalid;
#endif
        case SDL_GPU_TEXTUREFORMAT_D32_FLOAT: return MTLPixelFormatDepth32Float;
        case SDL_GPU_TEXTUREFORMAT_D24_UNORM_S8_UINT:
#ifdef SDL_PLATFORM_MACOS
            return MTLPixelFormatDepth24Unorm_Stencil8;
#else
            return MTLPixelFormatInvalid;
#endif
        case SDL_GPU_TEXTUREFORMAT_D32_FLOAT_S8_UINT: return MTLPixelFormatDepth32Float_Stencil8;
        case SDL_GPU_TEXTUREFORMAT_ASTC_4x4_UNORM: RETURN_FORMAT(@available(macOS 11.0, *), MTLPixelFormatASTC_4x4_LDR);
        case SDL_GPU_TEXTUREFORMAT_ASTC_5x4_UNORM: RETURN_FORMAT(@available(macOS 11.0, *), MTLPixelFormatASTC_5x4_LDR);
        case SDL_GPU_TEXTUREFORMAT_ASTC_5x5_UNORM: RETURN_FORMAT(@available(macOS 11.0, *), MTLPixelFormatASTC_5x5_LDR);
        case SDL_GPU_TEXTUREFORMAT_ASTC_6x5_UNORM: RETURN_FORMAT(@available(macOS 11.0, *), MTLPixelFormatASTC_6x5_LDR);
        case SDL_GPU_TEXTUREFORMAT_ASTC_6x6_UNORM: RETURN_FORMAT(@available(macOS 11.0, *), MTLPixelFormatASTC_6x6_LDR);
        case SDL_GPU_TEXTUREFORMAT_ASTC_8x5_UNORM: RETURN_FORMAT(@available(macOS 11.0, *), MTLPixelFormatASTC_8x5_LDR);
        case SDL_GPU_TEXTUREFORMAT_ASTC_8x6_UNORM: RETURN_FORMAT(@available(macOS 11.0, *), MTLPixelFormatASTC_8x6_LDR);
        case SDL_GPU_TEXTUREFORMAT_ASTC_8x8_UNORM: RETURN_FORMAT(@available(macOS 11.0, *), MTLPixelFormatASTC_8x8_LDR);
        case SDL_GPU_TEXTUREFORMAT_ASTC_10x5_UNORM: RETURN_FORMAT(@available(macOS 11.0, *), MTLPixelFormatASTC_10x5_LDR);
        case SDL_GPU_TEXTUREFORMAT_ASTC_10x6_UNORM: RETURN_FORMAT(@available(macOS 11.0, *), MTLPixelFormatASTC_10x6_LDR);
        case SDL_GPU_TEXTUREFORMAT_ASTC_10x8_UNORM: RETURN_FORMAT(@available(macOS 11.0, *), MTLPixelFormatASTC_10x8_LDR);
        case SDL_GPU_TEXTUREFORMAT_ASTC_10x10_UNORM: RETURN_FORMAT(@available(macOS 11.0, *), MTLPixelFormatASTC_10x10_LDR);
        case SDL_GPU_TEXTUREFORMAT_ASTC_12x10_UNORM: RETURN_FORMAT(@available(macOS 11.0, *), MTLPixelFormatASTC_12x10_LDR);
        case SDL_GPU_TEXTUREFORMAT_ASTC_12x12_UNORM: RETURN_FORMAT(@available(macOS 11.0, *), MTLPixelFormatASTC_12x12_LDR);
        case SDL_GPU_TEXTUREFORMAT_ASTC_4x4_UNORM_SRGB: RETURN_FORMAT(@available(macOS 11.0, *), MTLPixelFormatASTC_4x4_sRGB);
        case SDL_GPU_TEXTUREFORMAT_ASTC_5x4_UNORM_SRGB: RETURN_FORMAT(@available(macOS 11.0, *), MTLPixelFormatASTC_5x4_sRGB);
        case SDL_GPU_TEXTUREFORMAT_ASTC_5x5_UNORM_SRGB: RETURN_FORMAT(@available(macOS 11.0, *), MTLPixelFormatASTC_5x5_sRGB);
        case SDL_GPU_TEXTUREFORMAT_ASTC_6x5_UNORM_SRGB: RETURN_FORMAT(@available(macOS 11.0, *), MTLPixelFormatASTC_6x5_sRGB);
        case SDL_GPU_TEXTUREFORMAT_ASTC_6x6_UNORM_SRGB: RETURN_FORMAT(@available(macOS 11.0, *), MTLPixelFormatASTC_6x6_sRGB);
        case SDL_GPU_TEXTUREFORMAT_ASTC_8x5_UNORM_SRGB: RETURN_FORMAT(@available(macOS 11.0, *), MTLPixelFormatASTC_8x5_sRGB);
        case SDL_GPU_TEXTUREFORMAT_ASTC_8x6_UNORM_SRGB: RETURN_FORMAT(@available(macOS 11.0, *), MTLPixelFormatASTC_8x6_sRGB);
        case SDL_GPU_TEXTUREFORMAT_ASTC_8x8_UNORM_SRGB: RETURN_FORMAT(@available(macOS 11.0, *), MTLPixelFormatASTC_8x8_sRGB);
        case SDL_GPU_TEXTUREFORMAT_ASTC_10x5_UNORM_SRGB: RETURN_FORMAT(@available(macOS 11.0, *), MTLPixelFormatASTC_10x5_sRGB);
        case SDL_GPU_TEXTUREFORMAT_ASTC_10x6_UNORM_SRGB: RETURN_FORMAT(@available(macOS 11.0, *), MTLPixelFormatASTC_10x6_sRGB);
        case SDL_GPU_TEXTUREFORMAT_ASTC_10x8_UNORM_SRGB: RETURN_FORMAT(@available(macOS 11.0, *), MTLPixelFormatASTC_10x8_sRGB);
        case SDL_GPU_TEXTUREFORMAT_ASTC_10x10_UNORM_SRGB: RETURN_FORMAT(@available(macOS 11.0, *), MTLPixelFormatASTC_10x10_sRGB);
        case SDL_GPU_TEXTUREFORMAT_ASTC_12x10_UNORM_SRGB: RETURN_FORMAT(@available(macOS 11.0, *), MTLPixelFormatASTC_12x10_sRGB);
        case SDL_GPU_TEXTUREFORMAT_ASTC_12x12_UNORM_SRGB: RETURN_FORMAT(@available(macOS 11.0, *), MTLPixelFormatASTC_12x12_sRGB);
        case SDL_GPU_TEXTUREFORMAT_ASTC_4x4_FLOAT: RETURN_FORMAT(@available(macOS 11.0, iOS 13.0, tvOS 16.0, *), MTLPixelFormatASTC_4x4_HDR);
        case SDL_GPU_TEXTUREFORMAT_ASTC_5x4_FLOAT: RETURN_FORMAT(@available(macOS 11.0, iOS 13.0, tvOS 16.0, *), MTLPixelFormatASTC_5x4_HDR);
        case SDL_GPU_TEXTUREFORMAT_ASTC_5x5_FLOAT: RETURN_FORMAT(@available(macOS 11.0, iOS 13.0, tvOS 16.0, *), MTLPixelFormatASTC_5x5_HDR);
        case SDL_GPU_TEXTUREFORMAT_ASTC_6x5_FLOAT: RETURN_FORMAT(@available(macOS 11.0, iOS 13.0, tvOS 16.0, *), MTLPixelFormatASTC_6x5_HDR);
        case SDL_GPU_TEXTUREFORMAT_ASTC_6x6_FLOAT: RETURN_FORMAT(@available(macOS 11.0, iOS 13.0, tvOS 16.0, *), MTLPixelFormatASTC_6x6_HDR);
        case SDL_GPU_TEXTUREFORMAT_ASTC_8x5_FLOAT: RETURN_FORMAT(@available(macOS 11.0, iOS 13.0, tvOS 16.0, *), MTLPixelFormatASTC_8x5_HDR);
        case SDL_GPU_TEXTUREFORMAT_ASTC_8x6_FLOAT: RETURN_FORMAT(@available(macOS 11.0, iOS 13.0, tvOS 16.0, *), MTLPixelFormatASTC_8x6_HDR);
        case SDL_GPU_TEXTUREFORMAT_ASTC_8x8_FLOAT: RETURN_FORMAT(@available(macOS 11.0, iOS 13.0, tvOS 16.0, *), MTLPixelFormatASTC_8x8_HDR);
        case SDL_GPU_TEXTUREFORMAT_ASTC_10x5_FLOAT: RETURN_FORMAT(@available(macOS 11.0, iOS 13.0, tvOS 16.0, *), MTLPixelFormatASTC_10x5_HDR);
        case SDL_GPU_TEXTUREFORMAT_ASTC_10x6_FLOAT: RETURN_FORMAT(@available(macOS 11.0, iOS 13.0, tvOS 16.0, *), MTLPixelFormatASTC_10x6_HDR);
        case SDL_GPU_TEXTUREFORMAT_ASTC_10x8_FLOAT: RETURN_FORMAT(@available(macOS 11.0, iOS 13.0, tvOS 16.0, *), MTLPixelFormatASTC_10x8_HDR);
        case SDL_GPU_TEXTUREFORMAT_ASTC_10x10_FLOAT: RETURN_FORMAT(@available(macOS 11.0, iOS 13.0, tvOS 16.0, *), MTLPixelFormatASTC_10x10_HDR);
        case SDL_GPU_TEXTUREFORMAT_ASTC_12x10_FLOAT: RETURN_FORMAT(@available(macOS 11.0, iOS 13.0, tvOS 16.0, *), MTLPixelFormatASTC_12x10_HDR);
        case SDL_GPU_TEXTUREFORMAT_ASTC_12x12_FLOAT: RETURN_FORMAT(@available(macOS 11.0, iOS 13.0, tvOS 16.0, *), MTLPixelFormatASTC_12x12_HDR);
    }
}

#undef RETURN_FORMAT

static MTLVertexFormat SDLToMetal_VertexFormat[] = {
    MTLVertexFormatInvalid,              // INVALID
    MTLVertexFormatInt,                  // INT
    MTLVertexFormatInt2,                 // INT2
    MTLVertexFormatInt3,                 // INT3
    MTLVertexFormatInt4,                 // INT4
    MTLVertexFormatUInt,                 // UINT
    MTLVertexFormatUInt2,                // UINT2
    MTLVertexFormatUInt3,                // UINT3
    MTLVertexFormatUInt4,                // UINT4
    MTLVertexFormatFloat,                // FLOAT
    MTLVertexFormatFloat2,               // FLOAT2
    MTLVertexFormatFloat3,               // FLOAT3
    MTLVertexFormatFloat4,               // FLOAT4
    MTLVertexFormatChar2,                // BYTE2
    MTLVertexFormatChar4,                // BYTE4
    MTLVertexFormatUChar2,               // UBYTE2
    MTLVertexFormatUChar4,               // UBYTE4
    MTLVertexFormatChar2Normalized,      // BYTE2_NORM
    MTLVertexFormatChar4Normalized,      // BYTE4_NORM
    MTLVertexFormatUChar2Normalized,     // UBYTE2_NORM
    MTLVertexFormatUChar4Normalized,     // UBYTE4_NORM
    MTLVertexFormatShort2,               // SHORT2
    MTLVertexFormatShort4,               // SHORT4
    MTLVertexFormatUShort2,              // USHORT2
    MTLVertexFormatUShort4,              // USHORT4
    MTLVertexFormatShort2Normalized,     // SHORT2_NORM
    MTLVertexFormatShort4Normalized,     // SHORT4_NORM
    MTLVertexFormatUShort2Normalized,    // USHORT2_NORM
    MTLVertexFormatUShort4Normalized,    // USHORT4_NORM
    MTLVertexFormatHalf2,                // HALF2
    MTLVertexFormatHalf4,                // HALF4
    MTLVertexFormatUInt1010102Normalized // R10G10B10A2_UNORM
};
SDL_COMPILE_TIME_ASSERT(SDLToMetal_VertexFormat, SDL_arraysize(SDLToMetal_VertexFormat) == SDL_GPU_VERTEXELEMENTFORMAT_MAX_ENUM_VALUE);

static MTLIndexType SDLToMetal_IndexType[] = {
    MTLIndexTypeUInt16, // 16BIT
    MTLIndexTypeUInt32, // 32BIT
};

static MTLPrimitiveType SDLToMetal_PrimitiveType[] = {
    MTLPrimitiveTypeTriangle,      // TRIANGLELIST
    MTLPrimitiveTypeTriangleStrip, // TRIANGLESTRIP
    MTLPrimitiveTypeLine,          // LINELIST
    MTLPrimitiveTypeLineStrip,     // LINESTRIP
    MTLPrimitiveTypePoint          // POINTLIST
};

static MTLPrimitiveTopologyClass SDLToMetal_PrimitiveTopologyClass[] = {
    MTLPrimitiveTopologyClassTriangle, // TRIANGLELIST
    MTLPrimitiveTopologyClassTriangle, // TRIANGLESTRIP
    MTLPrimitiveTopologyClassLine,     // LINELIST
    MTLPrimitiveTopologyClassLine,     // LINESTRIP
    MTLPrimitiveTopologyClassPoint     // POINTLIST
};

static MTLTriangleFillMode SDLToMetal_PolygonMode[] = {
    MTLTriangleFillModeFill,  // FILL
    MTLTriangleFillModeLines, // LINE
};

static MTLCullMode SDLToMetal_CullMode[] = {
    MTLCullModeNone,  // NONE
    MTLCullModeFront, // FRONT
    MTLCullModeBack,  // BACK
};

static MTLWinding SDLToMetal_FrontFace[] = {
    MTLWindingCounterClockwise, // COUNTER_CLOCKWISE
    MTLWindingClockwise,        // CLOCKWISE
};

static MTLBlendFactor SDLToMetal_BlendFactor[] = {
    MTLBlendFactorZero,                     // INVALID
    MTLBlendFactorZero,                     // ZERO
    MTLBlendFactorOne,                      // ONE
    MTLBlendFactorSourceColor,              // SRC_COLOR
    MTLBlendFactorOneMinusSourceColor,      // ONE_MINUS_SRC_COLOR
    MTLBlendFactorDestinationColor,         // DST_COLOR
    MTLBlendFactorOneMinusDestinationColor, // ONE_MINUS_DST_COLOR
    MTLBlendFactorSourceAlpha,              // SRC_ALPHA
    MTLBlendFactorOneMinusSourceAlpha,      // ONE_MINUS_SRC_ALPHA
    MTLBlendFactorDestinationAlpha,         // DST_ALPHA
    MTLBlendFactorOneMinusDestinationAlpha, // ONE_MINUS_DST_ALPHA
    MTLBlendFactorBlendColor,               // CONSTANT_COLOR
    MTLBlendFactorOneMinusBlendColor,       // ONE_MINUS_CONSTANT_COLOR
    MTLBlendFactorSourceAlphaSaturated,     // SRC_ALPHA_SATURATE
};
SDL_COMPILE_TIME_ASSERT(SDLToMetal_BlendFactor, SDL_arraysize(SDLToMetal_BlendFactor) == SDL_GPU_BLENDFACTOR_MAX_ENUM_VALUE);

static MTLBlendOperation SDLToMetal_BlendOp[] = {
    MTLBlendOperationAdd,             // INVALID
    MTLBlendOperationAdd,             // ADD
    MTLBlendOperationSubtract,        // SUBTRACT
    MTLBlendOperationReverseSubtract, // REVERSE_SUBTRACT
    MTLBlendOperationMin,             // MIN
    MTLBlendOperationMax,             // MAX
};
SDL_COMPILE_TIME_ASSERT(SDLToMetal_BlendOp, SDL_arraysize(SDLToMetal_BlendOp) == SDL_GPU_BLENDOP_MAX_ENUM_VALUE);

static MTLCompareFunction SDLToMetal_CompareOp[] = {
    MTLCompareFunctionNever,        // INVALID
    MTLCompareFunctionNever,        // NEVER
    MTLCompareFunctionLess,         // LESS
    MTLCompareFunctionEqual,        // EQUAL
    MTLCompareFunctionLessEqual,    // LESS_OR_EQUAL
    MTLCompareFunctionGreater,      // GREATER
    MTLCompareFunctionNotEqual,     // NOT_EQUAL
    MTLCompareFunctionGreaterEqual, // GREATER_OR_EQUAL
    MTLCompareFunctionAlways,       // ALWAYS
};
SDL_COMPILE_TIME_ASSERT(SDLToMetal_CompareOp, SDL_arraysize(SDLToMetal_CompareOp) == SDL_GPU_COMPAREOP_MAX_ENUM_VALUE);

static MTLStencilOperation SDLToMetal_StencilOp[] = {
    MTLStencilOperationKeep,           // INVALID
    MTLStencilOperationKeep,           // KEEP
    MTLStencilOperationZero,           // ZERO
    MTLStencilOperationReplace,        // REPLACE
    MTLStencilOperationIncrementClamp, // INCREMENT_AND_CLAMP
    MTLStencilOperationDecrementClamp, // DECREMENT_AND_CLAMP
    MTLStencilOperationInvert,         // INVERT
    MTLStencilOperationIncrementWrap,  // INCREMENT_AND_WRAP
    MTLStencilOperationDecrementWrap,  // DECREMENT_AND_WRAP
};
SDL_COMPILE_TIME_ASSERT(SDLToMetal_StencilOp, SDL_arraysize(SDLToMetal_StencilOp) == SDL_GPU_STENCILOP_MAX_ENUM_VALUE);

static MTLSamplerAddressMode SDLToMetal_SamplerAddressMode[] = {
    MTLSamplerAddressModeRepeat,       // REPEAT
    MTLSamplerAddressModeMirrorRepeat, // MIRRORED_REPEAT
    MTLSamplerAddressModeClampToEdge   // CLAMP_TO_EDGE
};

static MTLSamplerMinMagFilter SDLToMetal_MinMagFilter[] = {
    MTLSamplerMinMagFilterNearest, // NEAREST
    MTLSamplerMinMagFilterLinear,  // LINEAR
};

static MTLSamplerMipFilter SDLToMetal_MipFilter[] = {
    MTLSamplerMipFilterNearest, // NEAREST
    MTLSamplerMipFilterLinear,  // LINEAR
};

static MTLLoadAction SDLToMetal_LoadOp[] = {
    MTLLoadActionLoad,     // LOAD
    MTLLoadActionClear,    // CLEAR
    MTLLoadActionDontCare, // DONT_CARE
};

static MTLStoreAction SDLToMetal_StoreOp[] = {
    MTLStoreActionStore,
    MTLStoreActionDontCare,
    MTLStoreActionMultisampleResolve,
    MTLStoreActionStoreAndMultisampleResolve
};

static MTLVertexStepFunction SDLToMetal_StepFunction[] = {
    MTLVertexStepFunctionPerVertex,
    MTLVertexStepFunctionPerInstance,
};

static NSUInteger SDLToMetal_SampleCount[] = {
    1, // SDL_GPU_SAMPLECOUNT_1
    2, // SDL_GPU_SAMPLECOUNT_2
    4, // SDL_GPU_SAMPLECOUNT_4
    8  // SDL_GPU_SAMPLECOUNT_8
};

static SDL_GPUTextureFormat SwapchainCompositionToFormat[] = {
    SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM,      // SDR
    SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM_SRGB, // SDR_LINEAR
    SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT,  // HDR_EXTENDED_LINEAR
    SDL_GPU_TEXTUREFORMAT_R10G10B10A2_UNORM,   // HDR10_ST2084
};

static CFStringRef SwapchainCompositionToColorSpace[4]; // initialized on device creation

static MTLTextureType SDLToMetal_TextureType(SDL_GPUTextureType textureType, bool isMSAA)
{
    switch (textureType) {
    case SDL_GPU_TEXTURETYPE_2D:
        return isMSAA ? MTLTextureType2DMultisample : MTLTextureType2D;
    case SDL_GPU_TEXTURETYPE_2D_ARRAY:
        if (isMSAA) {
            if (@available(macOS 10.14, iOS 14.0, tvOS 16.0, *)) {
                return MTLTextureType2DMultisampleArray;
            }
        }
        return MTLTextureType2DArray;
    case SDL_GPU_TEXTURETYPE_3D:
        return MTLTextureType3D;
    case SDL_GPU_TEXTURETYPE_CUBE:
        return MTLTextureTypeCube;
    case SDL_GPU_TEXTURETYPE_CUBE_ARRAY:
        return MTLTextureTypeCubeArray;
    default:
        return MTLTextureType2D;
    }
}

static MTLColorWriteMask SDLToMetal_ColorWriteMask(
    SDL_GPUColorComponentFlags mask)
{
    MTLColorWriteMask result = 0;
    if (mask & SDL_GPU_COLORCOMPONENT_R) {
        result |= MTLColorWriteMaskRed;
    }
    if (mask & SDL_GPU_COLORCOMPONENT_G) {
        result |= MTLColorWriteMaskGreen;
    }
    if (mask & SDL_GPU_COLORCOMPONENT_B) {
        result |= MTLColorWriteMaskBlue;
    }
    if (mask & SDL_GPU_COLORCOMPONENT_A) {
        result |= MTLColorWriteMaskAlpha;
    }
    return result;
}

#ifndef SDL_PLATFORM_VISIONOS
static MTLDepthClipMode SDLToMetal_DepthClipMode(
    bool enableDepthClip
) {
    if (enableDepthClip) {
        return MTLDepthClipModeClip;
    } else {
        return MTLDepthClipModeClamp;
    }
}
#endif

// Structs

typedef struct MetalRenderer MetalRenderer;
typedef struct MetalCommandBuffer MetalCommandBuffer;

typedef struct MetalLayeredTextureView
{
    Uint32 baseLayer;
    Uint32 layerCount;
    id<MTLTexture> view;
} MetalLayeredTextureView;

typedef struct MetalTexture
{
    id<MTLTexture> handle;
    MetalLayeredTextureView **layeredViews;
    Uint32 layeredViewCount;
    Uint32 layeredViewCapacity;
    SDL_AtomicInt referenceCount;
} MetalTexture;

typedef struct MetalTextureContainer
{
    TextureCommonHeader header;

    MetalTexture *activeTexture;
    Uint8 canBeCycled;

    Uint32 textureCapacity;
    MetalTexture **textures;

    char *debugName;
} MetalTextureContainer;

typedef struct MetalFence
{
    id<MTLCommandBuffer> commandBuffer;
    id<MTLCommandBuffer> prevCommandBuffer;
    CFTimeInterval prevGpuEnd;
    SDL_AtomicInt referenceCount;
    bool timingEnabled;
} MetalFence;

typedef struct MetalWindowData
{
    SDL_Window *window;
    MetalRenderer *renderer;
    int refcount;
    SDL_MetalView view;
    CAMetalLayer *layer;
    SDL_GPUPresentMode presentMode;
    id<CAMetalDrawable> drawable;
    MetalTexture texture;
    MetalTextureContainer textureContainer;
    SDL_GPUFence *inFlightFences[MAX_FRAMES_IN_FLIGHT];
    Uint32 frameCounter;
} MetalWindowData;

typedef struct MetalShader
{
    id<MTLLibrary> library;
    id<MTLFunction> function;

    SDL_GPUShaderStage stage;
    Uint32 numSamplers;
    Uint32 numUniformBuffers;
    Uint32 numReadOnlyStorageBuffers;
    Uint32 numReadOnlyStorageTextures;
    Uint32 numReadWriteStorageBuffers;
    Uint32 numReadWriteStorageTextures;
    bool usesResourceTable;
} MetalShader;

typedef struct MetalGraphicsPipeline
{
    GraphicsPipelineCommonHeader header;

    id<MTLRenderPipelineState> handle;

    SDL_GPURasterizerState rasterizerState;
    SDL_GPUPrimitiveType primitiveType;

    id<MTLDepthStencilState> depth_stencil_state;
    Uint32 firstVertexBufferSlot;
    Uint32 vertexBufferSlotLimit;
    bool usesVertexResourceTable;
    bool usesFragmentResourceTable;
} MetalGraphicsPipeline;

typedef struct MetalResourceTable
{
    ResourceTableCommonHeader header;
    id<MTLBuffer> textureIdBuffer;
    id<MTLBuffer> samplerIdBuffer;
    id<MTLBuffer> storageBufferAddrBuffer;
    void **retainedTextures;
    void **retainedBuffers;
    __unsafe_unretained id<MTLResource> *residentResources;
    Uint32 residentResourceCount;
    Uint32 maxTextureSlot;
    Uint32 maxBufferSlot;
    SDL_AtomicInt residencyVersion;
    bool residencyDirty;
    SDL_AtomicInt referenceCount;
    SDL_Mutex *lock;
} MetalResourceTable;

typedef struct MetalAccelerationStructure
{
    AccelerationStructureCommonHeader header;
    id handle; /* id<MTLAccelerationStructure> */
    id cachedBlasArray; /* NSArray<id<MTLAccelerationStructure>> * */
    __unsafe_unretained id<MTLResource> *residentBlasResources;
    Uint32 residentBlasCount;
    Uint32 residentBlasCapacity;
    SDL_AtomicInt referenceCount;
} MetalAccelerationStructure;

typedef struct MetalComputePipeline
{
    ComputePipelineCommonHeader header;

    id<MTLComputePipelineState> handle;
    Uint32 threadcountX;
    Uint32 threadcountY;
    Uint32 threadcountZ;
} MetalComputePipeline;

typedef struct MetalBuffer
{
    id<MTLBuffer> handle;
    SDL_AtomicInt referenceCount;
} MetalBuffer;

typedef struct MetalBufferContainer
{
    BufferCommonHeader header;

    MetalBuffer *activeBuffer;
    Uint32 size;

    Uint32 bufferCapacity;
    Uint32 bufferCount;
    MetalBuffer **buffers;

    bool isPrivate;
    bool isWriteOnly;
    char *debugName;
} MetalBufferContainer;

typedef struct MetalUniformBuffer
{
    id<MTLBuffer> handle;
    Uint32 writeOffset;
    Uint32 drawOffset;
} MetalUniformBuffer;

typedef enum MetalTimestampSlotKind
{
    METAL_TS_SLOT_NONE = 0,
    METAL_TS_SLOT_SINGLE_BEGIN = 1,
    METAL_TS_SLOT_SINGLE_END = 2,
    METAL_TS_SLOT_GROUP_BEGIN = 3,
    METAL_TS_SLOT_GROUP_END = 4,
    METAL_TS_SLOT_POINT = 5
} MetalTimestampSlotKind;

typedef enum MetalTimestampPassType
{
    METAL_TS_PASS_ENCODER = 0,
    METAL_TS_PASS_RENDER = 1
} MetalTimestampPassType;

typedef struct MetalTimestampSlotMeta
{
    Uint32 partnerIndex;
    Uint32 interiorCount;
    Uint8 kind;
    Uint8 passType;
} MetalTimestampSlotMeta;

typedef struct MetalTimestampQueryPool
{
    TimestampQueryPoolCommonHeader header;
    id sampleBuffer; /* id<MTLCounterSampleBuffer> */
    Uint32 samplesPerQuery;
    MetalTimestampSlotMeta *slots;
} MetalTimestampQueryPool;

typedef struct MetalRasterizationRateMap
{
    RasterizationRateMapCommonHeader header;
    id handle; /* id<MTLRasterizationRateMap> */
} MetalRasterizationRateMap;

typedef struct MetalPresentCallbackEntry
{
    SDL_GPUMetalPresentCallback callback;
    void *userdata;
} MetalPresentCallbackEntry;

typedef struct MetalCommandBuffer
{
    CommandBufferCommonHeader common;
    MetalRenderer *renderer;

    // Native Handle
    id<MTLCommandBuffer> handle;
    bool timingEnabled;
    MetalTimestampQueryPool *pendingTimestampPool;
    Uint32 pendingTimestampBegin;
    Uint32 pendingTimestampEnd;
    MetalTimestampQueryPool *activeTimestampGroupPool;
    Uint32 activeTimestampGroupBegin;
    Uint32 activeTimestampGroupInteriorCount;

    // Presentation
    MetalWindowData **windowDatas;
    Uint32 windowDataCount;
    Uint32 windowDataCapacity;

    CFTypeRef *externalDrawables;
    Uint32 externalDrawableCount;
    Uint32 externalDrawableCapacity;

    MetalPresentCallbackEntry *metalPresentCallbacks;
    Uint32 metalPresentCallbackCount;
    Uint32 metalPresentCallbackCapacity;

    // Render Pass
    id<MTLRenderCommandEncoder> renderEncoder;
    MetalGraphicsPipeline *graphics_pipeline;
    MetalBuffer *indexBuffer;
    Uint32 indexBufferOffset;
    SDL_GPUIndexElementSize index_element_size;
    Uint32 activeViewportCount;

    // Copy Pass
    id<MTLBlitCommandEncoder> blitEncoder;

    // Compute Pass
    id<MTLComputeCommandEncoder> computeEncoder;
    MetalComputePipeline *compute_pipeline;

    // Acceleration Structure Pass
    id asEncoder; /* id<MTLAccelerationStructureCommandEncoder> */

    // Resource slot state
    bool needVertexBufferBind;
    bool needVertexSamplerBind;
    bool needVertexReadOnlyStorageTextureBind;
    bool needVertexReadOnlyStorageBufferBind;
    bool needVertexUniformBufferBind[MAX_UNIFORM_BUFFERS_PER_STAGE];

    bool needFragmentSamplerBind;
    bool needFragmentReadOnlyStorageTextureBind;
    bool needFragmentReadOnlyStorageBufferBind;
    bool needFragmentUniformBufferBind[MAX_UNIFORM_BUFFERS_PER_STAGE];

    bool needComputeSamplerBind;
    bool needComputeReadOnlyStorageTextureBind;
    bool needComputeReadOnlyStorageBufferBind;
    bool needComputeUniformBufferBind[MAX_UNIFORM_BUFFERS_PER_STAGE];
    bool needComputeAccelerationStructureBind;

    id<MTLBuffer> vertexBuffers[MAX_VERTEX_BUFFERS];
    Uint32 vertexBufferOffsets[MAX_VERTEX_BUFFERS];
    Uint32 vertexBufferCount;

    id<MTLSamplerState> vertexSamplers[MAX_TEXTURE_SAMPLERS_PER_STAGE];
    id<MTLTexture> vertexTextures[MAX_TEXTURE_SAMPLERS_PER_STAGE];
    id<MTLTexture> vertexReadOnlyStorageTextures[MAX_STORAGE_TEXTURES_PER_STAGE];
    id<MTLBuffer> vertexReadOnlyStorageBuffers[MAX_STORAGE_BUFFERS_PER_STAGE];
    id<MTLTexture> vertexReadWriteStorageTextures[MAX_STORAGE_WRITE_TEXTURES];
    id<MTLBuffer> vertexReadWriteStorageBuffers[MAX_STORAGE_WRITE_BUFFERS];
    MetalUniformBuffer *vertexUniformBuffers[MAX_UNIFORM_BUFFERS_PER_STAGE];

    id<MTLSamplerState> fragmentSamplers[MAX_TEXTURE_SAMPLERS_PER_STAGE];
    id<MTLTexture> fragmentTextures[MAX_TEXTURE_SAMPLERS_PER_STAGE];
    id<MTLTexture> fragmentReadOnlyStorageTextures[MAX_STORAGE_TEXTURES_PER_STAGE];
    id<MTLBuffer> fragmentReadOnlyStorageBuffers[MAX_STORAGE_BUFFERS_PER_STAGE];
    id<MTLTexture> fragmentReadWriteStorageTextures[MAX_STORAGE_WRITE_TEXTURES];
    id<MTLBuffer> fragmentReadWriteStorageBuffers[MAX_STORAGE_WRITE_BUFFERS];
    MetalUniformBuffer *fragmentUniformBuffers[MAX_UNIFORM_BUFFERS_PER_STAGE];

    id<MTLTexture> computeSamplerTextures[MAX_TEXTURE_SAMPLERS_PER_STAGE];
    id<MTLSamplerState> computeSamplers[MAX_TEXTURE_SAMPLERS_PER_STAGE];
    id<MTLTexture> computeReadOnlyTextures[MAX_STORAGE_TEXTURES_PER_STAGE];
    id<MTLBuffer> computeReadOnlyBuffers[MAX_STORAGE_BUFFERS_PER_STAGE];
    id<MTLTexture> computeReadWriteTextures[MAX_STORAGE_WRITE_TEXTURES];
    id<MTLBuffer> computeReadWriteBuffers[MAX_STORAGE_WRITE_BUFFERS];
    MetalUniformBuffer *computeUniformBuffers[MAX_UNIFORM_BUFFERS_PER_STAGE];

    MetalUniformBuffer **usedUniformBuffers;
    Uint32 usedUniformBufferCount;
    Uint32 usedUniformBufferCapacity;

    // Fences
    MetalFence *fence;

    // Reference Counting
    MetalBuffer **usedBuffers;
    Uint32 usedBufferCount;
    Uint32 usedBufferCapacity;

    MetalTexture **usedTextures;
    Uint32 usedTextureCount;
    Uint32 usedTextureCapacity;

    MetalResourceTable **usedResourceTables;
    Uint32 usedResourceTableCount;
    Uint32 usedResourceTableCapacity;

    MetalResourceTable *boundRenderResourceTable;
    MetalResourceTable *boundComputeResourceTable;
    MetalResourceTable *activeRenderResourceTable;
    MetalResourceTable *activeComputeResourceTable;
    Uint32 activeRenderResourceTableStages; /* bit 0 = vertex, bit 1 = fragment */
    int activeRenderResourceTableVersion;
    int activeComputeResourceTableVersion;
    bool needBindRenderResourceTable;
    bool needBindComputeResourceTable;

    MetalAccelerationStructure *computeAccelerationStructures[MAX_COMPUTE_ACCELERATION_STRUCTURES];
    MetalAccelerationStructure *activeComputeResidentTlas[MAX_COMPUTE_ACCELERATION_STRUCTURES];
    MetalAccelerationStructure **usedAccelerationStructures;
    Uint32 usedAccelerationStructureCount;
    Uint32 usedAccelerationStructureCapacity;

    void **usedRTStagingBuffers;
    Uint32 usedRTStagingBufferCount;
    Uint32 usedRTStagingBufferCapacity;

    // Timestamps
    MetalBuffer *timestampBuffer;
    Uint32 counterSampleBufferIndex;
    Uint32 passStartTimestampOffset;
    Uint32 passEndTimestampOffset;

    Uint32 *usedCounterSampleBufferIndices;
    Uint32 usedCounterSampleBufferIndicesCount;
    Uint32 usedCounterSampleBufferIndicesCapacity;
} MetalCommandBuffer;

typedef struct MetalSampler
{
    id<MTLSamplerState> handle;
} MetalSampler;

typedef struct BlitPipeline
{
    SDL_GPUGraphicsPipeline *pipeline;
    SDL_GPUTextureFormat format;
} BlitPipeline;

struct MetalRenderer
{
    // Reference to the parent device
    SDL_GPUDevice *sdlGPUDevice;

    id<MTLDevice> device;
    id<MTLCommandQueue> queue;
    id<MTLCommandBuffer> lastSubmittedCommandBuffer;
    CFTimeInterval lastSubmittedGpuEnd;
    id timestampCounterSet; /* id<MTLCounterSet> */
    bool supportsTimestampQueries;
    bool supportsBlitBoundaryTimestamps;
    bool timestampIsNanoseconds;
    Uint64 timestampCalibCpu0;
    Uint64 timestampCalibGpu0;
    Uint32 maxMultiviewViews;
    bool supportsMultiviewMSAA;
    Uint32 maxViewports;
    SDL_GPUFoveationCapabilities foveationCaps;
    bool supportsBindless;
    bool supportsRayTracing;
    Uint32 rtScratchAlignment;

    bool debugMode;
    SDL_PropertiesID props;
    Uint32 allowedFramesInFlight;

#ifdef HAVE_GPU_OPENXR
    XrInstancePfns *xr;
    XrInstance xrInstance;
    XrSystemId xrSystemId;
#endif

    MetalWindowData **claimedWindows;
    Uint32 claimedWindowCount;
    Uint32 claimedWindowCapacity;

    MetalCommandBuffer **availableCommandBuffers;
    Uint32 availableCommandBufferCount;
    Uint32 availableCommandBufferCapacity;

    MetalCommandBuffer **submittedCommandBuffers;
    Uint32 submittedCommandBufferCount;
    Uint32 submittedCommandBufferCapacity;

    MetalFence **availableFences;
    Uint32 availableFenceCount;
    Uint32 availableFenceCapacity;

    MetalUniformBuffer **uniformBufferPool;
    Uint32 uniformBufferPoolCount;
    Uint32 uniformBufferPoolCapacity;

    void **rtStagingBufferPool;
    Uint32 rtStagingBufferPoolCount;
    Uint32 rtStagingBufferPoolCapacity;

    MetalBufferContainer **bufferContainersToDestroy;
    Uint32 bufferContainersToDestroyCount;
    Uint32 bufferContainersToDestroyCapacity;

    MetalTextureContainer **textureContainersToDestroy;
    Uint32 textureContainersToDestroyCount;
    Uint32 textureContainersToDestroyCapacity;

    MetalResourceTable **resourceTablesToDestroy;
    Uint32 resourceTablesToDestroyCount;
    Uint32 resourceTablesToDestroyCapacity;

    MetalAccelerationStructure **accelerationStructuresToDestroy;
    Uint32 accelerationStructuresToDestroyCount;
    Uint32 accelerationStructuresToDestroyCapacity;

    // Blit
    SDL_GPUShader *blitVertexShader;
    SDL_GPUShader *blitFrom2DShader;
    SDL_GPUShader *blitFrom2DArrayShader;
    SDL_GPUShader *blitFrom3DShader;
    SDL_GPUShader *blitFromCubeShader;
    SDL_GPUShader *blitFromCubeArrayShader;

    SDL_GPUSampler *blitNearestSampler;
    SDL_GPUSampler *blitLinearSampler;

    BlitPipelineCacheEntry *blitPipelines;
    Uint32 blitPipelineCount;
    Uint32 blitPipelineCapacity;

    // Mutexes
    SDL_Mutex *submitLock;
    SDL_Mutex *acquireCommandBufferLock;
    SDL_Mutex *acquireUniformBufferLock;
    SDL_Mutex *rtStagingBufferPoolLock;
    SDL_Mutex *acquireCounterSampleIndexLock;
    SDL_Mutex *disposeLock;
    SDL_Mutex *fenceLock;
    SDL_Mutex *windowLock;
    SDL_Mutex *layeredViewLock;

    // Timestamp support
    // Apple drivers only provide 32 counter sample buffers, shared across ALL applications.
    // To avoid oversubscribing, let's just create one counter sample buffer
    // and hand out indices to command buffers when they are needed.
    id<MTLCounterSampleBuffer> timestampCounterSampleBuffer API_AVAILABLE(macos(11.0), ios(14.0), tvos(14.0));
    Uint32 availableCounterSampleIndices[MAX_TIMESTAMP_QUERIES];
    Uint32 availableCounterSampleIndicesCount;

    float timestampPeriod;
    id<MTLSharedEvent> resolveTimestampHackSharedEvent API_AVAILABLE(macos(11.0), ios(14.0), tvos(14.0)); // hack because Apple broke timestamp resolve synchronization.
    bool timestampSupportWarned;
};

// Helper Functions

// FIXME: This should be moved into SDL_sysgpu.h
static inline Uint32 METAL_INTERNAL_NextHighestAlignment(
    Uint32 n,
    Uint32 align)
{
    return align * ((n + align - 1) / align);
}

static inline void METAL_INTERNAL_ClearExternalPresents(
    MetalCommandBuffer *commandBuffer)
{
    for (Uint32 i = 0; i < commandBuffer->externalDrawableCount; i += 1) {
        if (commandBuffer->externalDrawables[i] != NULL) {
            CFBridgingRelease(commandBuffer->externalDrawables[i]);
            commandBuffer->externalDrawables[i] = NULL;
        }
    }
    commandBuffer->externalDrawableCount = 0;
    commandBuffer->metalPresentCallbackCount = 0;
}

// Quit

static void METAL_DestroyDevice(SDL_GPUDevice *device)
{
    MetalRenderer *renderer = (MetalRenderer *)device->driverData;

    // Flush any remaining GPU work...
    METAL_Wait(device->driverData);

    // Release the window data
    for (Sint32 i = renderer->claimedWindowCount - 1; i >= 0; i -= 1) {
        METAL_ReleaseWindow(device->driverData, renderer->claimedWindows[i]->window);
    }
    SDL_free(renderer->claimedWindows);

    // Release the blit resources
    METAL_INTERNAL_DestroyBlitResources(device->driverData);

    // Release timestamp counter sample buffer
    if (@available(macOS 11.0, iOS 14, tvOS 14, *)) {
        renderer->timestampCounterSampleBuffer = nil;
        renderer->resolveTimestampHackSharedEvent = nil;
    }

    // Release uniform buffers
    for (Uint32 i = 0; i < renderer->uniformBufferPoolCount; i += 1) {
        renderer->uniformBufferPool[i]->handle = nil;
        SDL_free(renderer->uniformBufferPool[i]);
    }
    SDL_free(renderer->uniformBufferPool);

    // Release pooled RT staging buffers
    for (Uint32 i = 0; i < renderer->rtStagingBufferPoolCount; i += 1) {
        if (renderer->rtStagingBufferPool[i] != NULL) {
            CFBridgingRelease(renderer->rtStagingBufferPool[i]);
            renderer->rtStagingBufferPool[i] = NULL;
        }
    }
    SDL_free(renderer->rtStagingBufferPool);

    // Release destroyed resource lists
    SDL_free(renderer->bufferContainersToDestroy);
    SDL_free(renderer->textureContainersToDestroy);
    SDL_free(renderer->resourceTablesToDestroy);
    SDL_free(renderer->accelerationStructuresToDestroy);

    // Release command buffer infrastructure
    for (Uint32 i = 0; i < renderer->availableCommandBufferCount; i += 1) {
        MetalCommandBuffer *commandBuffer = renderer->availableCommandBuffers[i];

        SDL_free(commandBuffer->usedBuffers);
        SDL_free(commandBuffer->usedTextures);
        SDL_free(commandBuffer->usedResourceTables);
        SDL_free(commandBuffer->usedAccelerationStructures);
        for (Uint32 j = 0; j < commandBuffer->usedRTStagingBufferCount; j += 1) {
            if (commandBuffer->usedRTStagingBuffers[j] != NULL) {
                CFBridgingRelease(commandBuffer->usedRTStagingBuffers[j]);
            }
        }
        SDL_free(commandBuffer->usedRTStagingBuffers);
        SDL_free(commandBuffer->usedUniformBuffers);
        SDL_free(commandBuffer->usedCounterSampleBufferIndices);
        SDL_free(commandBuffer->windowDatas);
        METAL_INTERNAL_ClearExternalPresents(commandBuffer);
        SDL_free(commandBuffer->externalDrawables);
        SDL_free(commandBuffer->metalPresentCallbacks);
        SDL_GPU_FreePreSubmitCallbacks((SDL_GPUCommandBuffer *)commandBuffer);
        SDL_free(commandBuffer);
    }
    SDL_free(renderer->availableCommandBuffers);
    SDL_free(renderer->submittedCommandBuffers);

    // Release fence infrastructure
    for (Uint32 i = 0; i < renderer->availableFenceCount; i += 1) {
        renderer->availableFences[i]->commandBuffer = nil;
        renderer->availableFences[i]->prevCommandBuffer = nil;
        SDL_free(renderer->availableFences[i]);
    }
    SDL_free(renderer->availableFences);

    // Release the mutexes
    SDL_DestroyMutex(renderer->submitLock);
    SDL_DestroyMutex(renderer->acquireCommandBufferLock);
    SDL_DestroyMutex(renderer->acquireUniformBufferLock);
    SDL_DestroyMutex(renderer->rtStagingBufferPoolLock);
    SDL_DestroyMutex(renderer->acquireCounterSampleIndexLock);
    SDL_DestroyMutex(renderer->disposeLock);
    SDL_DestroyMutex(renderer->fenceLock);
    SDL_DestroyMutex(renderer->windowLock);
    SDL_DestroyMutex(renderer->layeredViewLock);

    // Release the command queue and device
    renderer->lastSubmittedCommandBuffer = nil;
    renderer->timestampCounterSet = nil;
    renderer->queue = nil;
    renderer->device = nil;

#ifdef HAVE_GPU_OPENXR
    if (renderer->xr != NULL) {
        renderer->xr->xrDestroyInstance(renderer->xrInstance);
        SDL_free(renderer->xr);
        SDL_OpenXR_UnloadLibrary();
    }
#endif

    // Release properties
    SDL_DestroyProperties(renderer->props);

    // Free the primary structures
    SDL_free(renderer);
    SDL_free(device);
}

static SDL_PropertiesID METAL_GetDeviceProperties(SDL_GPUDevice *device)
{
    MetalRenderer *renderer = (MetalRenderer *)device->driverData;
    return renderer->props;
}

static void *METAL_GetPipelineCacheData(
    SDL_GPURenderer *driverData,
    size_t *size)
{
    (void)driverData;
    *size = 0;
    SDL_SetError("Pipeline cache export is not supported by the Metal backend");
    return NULL;
}

// Resource tracking

static void METAL_INTERNAL_TrackBuffer(
    MetalCommandBuffer *commandBuffer,
    MetalBuffer *buffer)
{
    TRACK_RESOURCE(
        buffer,
        MetalBuffer *,
        usedBuffers,
        usedBufferCount,
        usedBufferCapacity);
}

static void METAL_INTERNAL_TrackTexture(
    MetalCommandBuffer *commandBuffer,
    MetalTexture *texture)
{
    TRACK_RESOURCE(
        texture,
        MetalTexture *,
        usedTextures,
        usedTextureCount,
        usedTextureCapacity);
}

static void METAL_INTERNAL_TrackResourceTable(
    MetalCommandBuffer *commandBuffer,
    MetalResourceTable *table)
{
    TRACK_RESOURCE(
        table,
        MetalResourceTable *,
        usedResourceTables,
        usedResourceTableCount,
        usedResourceTableCapacity);
}

static void METAL_INTERNAL_TrackAccelerationStructure(
    MetalCommandBuffer *commandBuffer,
    MetalAccelerationStructure *as)
{
    TRACK_RESOURCE(
        as,
        MetalAccelerationStructure *,
        usedAccelerationStructures,
        usedAccelerationStructureCount,
        usedAccelerationStructureCapacity);
}

#define METAL_RT_STAGING_POOL_MAX_BUFFERS 8

static id<MTLBuffer> METAL_INTERNAL_AcquireRTStagingBuffer(
    MetalCommandBuffer *commandBuffer,
    size_t minSize)
{
    MetalRenderer *renderer = commandBuffer->renderer;
    void *retainedBuf = NULL;

    // Reserve command-buffer slot before pulling from pool or allocating.
    if (commandBuffer->usedRTStagingBufferCount >= commandBuffer->usedRTStagingBufferCapacity) {
        size_t newCapacity = commandBuffer->usedRTStagingBufferCapacity
            ? (size_t)commandBuffer->usedRTStagingBufferCapacity * 2
            : 4;
        void **resized = (void **)SDL_realloc(
            commandBuffer->usedRTStagingBuffers,
            newCapacity * sizeof(void *));
        if (resized == NULL) {
            return nil;
        }
        commandBuffer->usedRTStagingBuffers = resized;
        commandBuffer->usedRTStagingBufferCapacity = (Uint32)newCapacity;
    }

    SDL_LockMutex(renderer->rtStagingBufferPoolLock);
    Sint32 bestIndex = -1;
    NSUInteger bestLength = NSUIntegerMax;
    const size_t maxReuseSize = SDL_max((size_t)65536, (minSize <= (SIZE_MAX / 4)) ? (minSize * 4) : SIZE_MAX);
    for (Uint32 i = 0; i < renderer->rtStagingBufferPoolCount; i += 1) {
        id<MTLBuffer> candidate = (__bridge id<MTLBuffer>)renderer->rtStagingBufferPool[i];
        const NSUInteger len = candidate.length;
        if (len >= minSize && len <= maxReuseSize && len < bestLength) {
            bestLength = len;
            bestIndex = (Sint32)i;
        }
    }
    if (bestIndex >= 0) {
        retainedBuf = renderer->rtStagingBufferPool[bestIndex];
        renderer->rtStagingBufferPool[bestIndex] =
            renderer->rtStagingBufferPool[renderer->rtStagingBufferPoolCount - 1];
        renderer->rtStagingBufferPoolCount -= 1;
    }
    SDL_UnlockMutex(renderer->rtStagingBufferPoolLock);

    if (retainedBuf != NULL) {
        commandBuffer->usedRTStagingBuffers[commandBuffer->usedRTStagingBufferCount] = retainedBuf;
        commandBuffer->usedRTStagingBufferCount += 1;
        return (__bridge id<MTLBuffer>)retainedBuf;
    }

    size_t allocSize = 4096;
    while (allocSize < minSize && allocSize <= (SIZE_MAX / 2)) {
        allocSize *= 2;
    }
    if (allocSize < minSize) {
        allocSize = minSize;
    }

    id<MTLBuffer> newBuffer = [renderer->device newBufferWithLength:(NSUInteger)allocSize
                                                            options:MTLResourceStorageModeShared];
    if (newBuffer == nil || newBuffer.contents == NULL) {
        return nil;
    }
    commandBuffer->usedRTStagingBuffers[commandBuffer->usedRTStagingBufferCount] =
        (void *)CFBridgingRetain(newBuffer);
    commandBuffer->usedRTStagingBufferCount += 1;
    return newBuffer;
}

static void METAL_INTERNAL_ReturnRTStagingBuffers(
    MetalRenderer *renderer,
    MetalCommandBuffer *commandBuffer)
{
    if (commandBuffer->usedRTStagingBufferCount == 0) {
        return;
    }
    SDL_LockMutex(renderer->rtStagingBufferPoolLock);
    for (Uint32 i = 0; i < commandBuffer->usedRTStagingBufferCount; i += 1) {
        void *retainedBuf = commandBuffer->usedRTStagingBuffers[i];
        commandBuffer->usedRTStagingBuffers[i] = NULL;
        if (retainedBuf == NULL) {
            continue;
        }
        if (renderer->rtStagingBufferPoolCount < METAL_RT_STAGING_POOL_MAX_BUFFERS) {
            if (renderer->rtStagingBufferPoolCount >= renderer->rtStagingBufferPoolCapacity) {
                Uint32 newCap = renderer->rtStagingBufferPoolCapacity
                    ? (renderer->rtStagingBufferPoolCapacity * 2)
                    : 4;
                void **resized = (void **)SDL_realloc(
                    renderer->rtStagingBufferPool,
                    (size_t)newCap * sizeof(void *));
                if (resized == NULL) {
                    CFBridgingRelease(retainedBuf);
                    continue;
                }
                renderer->rtStagingBufferPool = resized;
                renderer->rtStagingBufferPoolCapacity = newCap;
            }
            renderer->rtStagingBufferPool[renderer->rtStagingBufferPoolCount] = retainedBuf;
            renderer->rtStagingBufferPoolCount += 1;
        } else {
            CFBridgingRelease(retainedBuf);
        }
    }
    commandBuffer->usedRTStagingBufferCount = 0;
    SDL_UnlockMutex(renderer->rtStagingBufferPoolLock);
}

static void METAL_INTERNAL_ClearAccelerationStructureBlasList(
    MetalAccelerationStructure *as)
{
    as->cachedBlasArray = nil;
    SDL_free(as->residentBlasResources);
    as->residentBlasResources = NULL;
    as->residentBlasCount = 0;
    as->residentBlasCapacity = 0;
}

static void METAL_INTERNAL_DestroyAccelerationStructure(
    MetalAccelerationStructure *as)
{
    if (as == NULL) {
        return;
    }
    METAL_INTERNAL_ClearAccelerationStructureBlasList(as);
    as->handle = nil;
    SDL_free(as);
}

static void METAL_INTERNAL_DestroyResourceTable(
    MetalResourceTable *table)
{
    if (table == NULL) {
        return;
    }
    if (table->retainedTextures != NULL) {
        for (Uint32 i = 0; i < table->header.max_textures; i += 1) {
            if (table->retainedTextures[i] != NULL) {
                CFBridgingRelease(table->retainedTextures[i]);
                table->retainedTextures[i] = NULL;
            }
        }
        SDL_free(table->retainedTextures);
    }
    if (table->retainedBuffers != NULL) {
        for (Uint32 i = 0; i < table->header.max_storage_buffers; i += 1) {
            if (table->retainedBuffers[i] != NULL) {
                CFBridgingRelease(table->retainedBuffers[i]);
                table->retainedBuffers[i] = NULL;
            }
        }
        SDL_free(table->retainedBuffers);
    }
    SDL_free(table->residentResources);
    table->textureIdBuffer = nil;
    table->samplerIdBuffer = nil;
    table->storageBufferAddrBuffer = nil;
    if (table->lock != NULL) {
        SDL_DestroyMutex(table->lock);
    }
    SDL_free(table);
}

static void METAL_INTERNAL_RebuildResourceTableResidency(
    MetalResourceTable *table)
{
    if (!table->residencyDirty) {
        return;
    }
    Uint32 count = 0;
    Uint32 newMaxTex = 0;
    const Uint32 texLimit = SDL_min(table->maxTextureSlot, table->header.max_textures);
    for (Uint32 i = 0; i < texLimit; i += 1) {
        if (table->retainedTextures[i] != NULL) {
            table->residentResources[count] = (__bridge id<MTLResource>)table->retainedTextures[i];
            count += 1;
            newMaxTex = i + 1;
        }
    }
    table->maxTextureSlot = newMaxTex;

    Uint32 newMaxBuf = 0;
    const Uint32 bufLimit = SDL_min(table->maxBufferSlot, table->header.max_storage_buffers);
    for (Uint32 i = 0; i < bufLimit; i += 1) {
        if (table->retainedBuffers[i] != NULL) {
            table->residentResources[count] = (__bridge id<MTLResource>)table->retainedBuffers[i];
            count += 1;
            newMaxBuf = i + 1;
        }
    }
    table->maxBufferSlot = newMaxBuf;

    table->residentResourceCount = count;
    table->residencyDirty = false;
}

static void METAL_INTERNAL_TrackUniformBuffer(
    MetalCommandBuffer *commandBuffer,
    MetalUniformBuffer *uniformBuffer)
{
    Uint32 i;
    for (i = 0; i < commandBuffer->usedUniformBufferCount; i += 1) {
        if (commandBuffer->usedUniformBuffers[i] == uniformBuffer) {
            return;
        }
    }

    if (commandBuffer->usedUniformBufferCount == commandBuffer->usedUniformBufferCapacity) {
        commandBuffer->usedUniformBufferCapacity = commandBuffer->usedUniformBufferCapacity
            ? (commandBuffer->usedUniformBufferCapacity * 2)
            : 8;
        commandBuffer->usedUniformBuffers = SDL_realloc(
            commandBuffer->usedUniformBuffers,
            commandBuffer->usedUniformBufferCapacity * sizeof(MetalUniformBuffer *));
    }

    commandBuffer->usedUniformBuffers[commandBuffer->usedUniformBufferCount] = uniformBuffer;
    commandBuffer->usedUniformBufferCount += 1;
}

typedef struct MetalPassTimestampBinding
{
    MetalTimestampQueryPool *pool;
    Uint32 sampleBase;
    Uint32 legacyBegin;
    Uint32 legacyEnd;
    bool attachAllStages;
} MetalPassTimestampBinding;

static void METAL_INTERNAL_ConsumePassTimestamps(
    MetalCommandBuffer *commandBuffer,
    MetalTimestampPassType passType,
    MetalPassTimestampBinding *out)
{
    out->pool = NULL;
    out->sampleBase = SDL_GPU_TIMESTAMP_DONT_SAMPLE;
    out->legacyBegin = SDL_GPU_TIMESTAMP_DONT_SAMPLE;
    out->legacyEnd = SDL_GPU_TIMESTAMP_DONT_SAMPLE;
    out->attachAllStages = false;

    if (commandBuffer->pendingTimestampPool == NULL) {
        if (commandBuffer->activeTimestampGroupPool != NULL) {
            commandBuffer->activeTimestampGroupInteriorCount += 1;
        }
        return;
    }

    MetalTimestampQueryPool *tsPool = commandBuffer->pendingTimestampPool;
    const Uint32 tsBegin = commandBuffer->pendingTimestampBegin;
    const Uint32 tsEnd = commandBuffer->pendingTimestampEnd;

    commandBuffer->pendingTimestampPool = NULL;
    commandBuffer->pendingTimestampBegin = SDL_GPU_TIMESTAMP_DONT_SAMPLE;
    commandBuffer->pendingTimestampEnd = SDL_GPU_TIMESTAMP_DONT_SAMPLE;

    if (tsPool->samplesPerQuery != 4 || tsPool->slots == NULL) {
        out->pool = tsPool;
        out->legacyBegin = tsBegin;
        out->legacyEnd = tsEnd;
        out->attachAllStages = false;
        return;
    }

    if (tsBegin != SDL_GPU_TIMESTAMP_DONT_SAMPLE && tsEnd != SDL_GPU_TIMESTAMP_DONT_SAMPLE) {
        // Single-pass timing: sample all stage boundaries into tsBegin's 4-slot block.
        commandBuffer->activeTimestampGroupPool = NULL;
        commandBuffer->activeTimestampGroupBegin = SDL_GPU_TIMESTAMP_DONT_SAMPLE;
        commandBuffer->activeTimestampGroupInteriorCount = 0;

        if (tsBegin < tsPool->header.capacity && tsEnd < tsPool->header.capacity) {
            tsPool->slots[tsBegin].kind = METAL_TS_SLOT_SINGLE_BEGIN;
            tsPool->slots[tsBegin].passType = (Uint8)passType;
            tsPool->slots[tsBegin].partnerIndex = tsEnd;
            tsPool->slots[tsBegin].interiorCount = 0;

            if (tsEnd != tsBegin) {
                tsPool->slots[tsEnd].kind = METAL_TS_SLOT_SINGLE_END;
                tsPool->slots[tsEnd].passType = (Uint8)passType;
                tsPool->slots[tsEnd].partnerIndex = tsBegin;
                tsPool->slots[tsEnd].interiorCount = 0;
            }

            out->pool = tsPool;
            out->sampleBase = tsBegin * 4u;
            out->attachAllStages = true;
        }
    } else if (tsBegin != SDL_GPU_TIMESTAMP_DONT_SAMPLE) {
        // Multi-pass group start: sample First pass's stage boundaries into tsBegin's 4-slot block.
        if (tsBegin < tsPool->header.capacity) {
            commandBuffer->activeTimestampGroupPool = tsPool;
            commandBuffer->activeTimestampGroupBegin = tsBegin;
            commandBuffer->activeTimestampGroupInteriorCount = 0;

            tsPool->slots[tsBegin].kind = METAL_TS_SLOT_GROUP_BEGIN;
            tsPool->slots[tsBegin].passType = (Uint8)passType;
            tsPool->slots[tsBegin].partnerIndex = SDL_GPU_TIMESTAMP_DONT_SAMPLE;
            tsPool->slots[tsBegin].interiorCount = 0;

            out->pool = tsPool;
            out->sampleBase = tsBegin * 4u;
            out->attachAllStages = true;
        }
    } else if (tsEnd != SDL_GPU_TIMESTAMP_DONT_SAMPLE) {
        // Multi-pass group end: sample Last pass's stage boundaries into tsEnd's 4-slot block.
        if (tsEnd < tsPool->header.capacity) {
            Uint32 beginIdx = SDL_GPU_TIMESTAMP_DONT_SAMPLE;
            Uint32 interiorCount = 0;
            if (commandBuffer->activeTimestampGroupPool == tsPool &&
                commandBuffer->activeTimestampGroupBegin < tsPool->header.capacity) {
                beginIdx = commandBuffer->activeTimestampGroupBegin;
                interiorCount = commandBuffer->activeTimestampGroupInteriorCount;
                tsPool->slots[beginIdx].partnerIndex = tsEnd;
                tsPool->slots[beginIdx].interiorCount = interiorCount;
            }

            tsPool->slots[tsEnd].kind = METAL_TS_SLOT_GROUP_END;
            tsPool->slots[tsEnd].passType = (Uint8)passType;
            tsPool->slots[tsEnd].partnerIndex = beginIdx;
            tsPool->slots[tsEnd].interiorCount = interiorCount;

            out->pool = tsPool;
            out->sampleBase = tsEnd * 4u;
            out->attachAllStages = true;
        }
        commandBuffer->activeTimestampGroupPool = NULL;
        commandBuffer->activeTimestampGroupBegin = SDL_GPU_TIMESTAMP_DONT_SAMPLE;
        commandBuffer->activeTimestampGroupInteriorCount = 0;
    }
}

typedef struct MetalTimestampInterval
{
    Uint64 start;
    Uint64 end;
} MetalTimestampInterval;

static inline bool METAL_INTERNAL_IsValidTimestamp(Uint64 ts) API_AVAILABLE(macos(11.0), ios(14.0), tvos(14.0))
{
    return ts != 0 && ts != MTLCounterErrorValue;
}

static Uint32 METAL_INTERNAL_ExtractPassIntervals(
    const MTLCounterResultTimestamp *slotSamples,
    Uint8 passType,
    MetalTimestampInterval outIntervals[2]) API_AVAILABLE(macos(11.0), ios(14.0), tvos(14.0))
{
    if (passType == METAL_TS_PASS_RENDER) {
        const Uint64 v0 = slotSamples[0].timestamp;
        const Uint64 v1 = slotSamples[1].timestamp;
        const Uint64 f0 = slotSamples[2].timestamp;
        const Uint64 f1 = slotSamples[3].timestamp;
        const bool vOk = METAL_INTERNAL_IsValidTimestamp(v0) && METAL_INTERNAL_IsValidTimestamp(v1) && v1 >= v0;
        const bool fOk = METAL_INTERNAL_IsValidTimestamp(f0) && METAL_INTERNAL_IsValidTimestamp(f1) && f1 >= f0;

        Uint32 count = 0;
        if (vOk) {
            outIntervals[count].start = v0;
            outIntervals[count].end = v1;
            count += 1;
        }
        if (fOk) {
            outIntervals[count].start = f0;
            outIntervals[count].end = f1;
            count += 1;
        }
        if (count > 0) {
            return count;
        }
        if (METAL_INTERNAL_IsValidTimestamp(v0) && METAL_INTERNAL_IsValidTimestamp(f1)) {
            outIntervals[0].start = v0;
            outIntervals[0].end = (f1 >= v0) ? f1 : v0;
            return 1;
        }
        for (Uint32 k = 0; k < 4; k += 1) {
            if (METAL_INTERNAL_IsValidTimestamp(slotSamples[k].timestamp)) {
                outIntervals[0].start = slotSamples[k].timestamp;
                outIntervals[0].end = slotSamples[k].timestamp;
                return 1;
            }
        }
        return 0;
    }

    const Uint64 s = slotSamples[0].timestamp;
    const Uint64 e = slotSamples[1].timestamp;
    if (METAL_INTERNAL_IsValidTimestamp(s) && METAL_INTERNAL_IsValidTimestamp(e)) {
        outIntervals[0].start = s;
        outIntervals[0].end = (e >= s) ? e : s;
        return 1;
    }
    if (METAL_INTERNAL_IsValidTimestamp(s)) {
        outIntervals[0].start = s;
        outIntervals[0].end = s;
        return 1;
    }
    if (METAL_INTERNAL_IsValidTimestamp(e)) {
        outIntervals[0].start = e;
        outIntervals[0].end = e;
        return 1;
    }
    return 0;
}

static void METAL_INTERNAL_ComputeIntervalUnion(
    MetalTimestampInterval *intervals,
    Uint32 count,
    Uint64 *outDuration,
    Uint64 *outEnd)
{
    for (Uint32 i = 1; i < count; i += 1) {
        MetalTimestampInterval key = intervals[i];
        Uint32 j = i;
        while (j > 0 && intervals[j - 1].start > key.start) {
            intervals[j] = intervals[j - 1];
            j -= 1;
        }
        intervals[j] = key;
    }

    Uint64 totalDuration = 0;
    Uint64 curStart = intervals[0].start;
    Uint64 curEnd = intervals[0].end;
    for (Uint32 i = 1; i < count; i += 1) {
        if (intervals[i].start <= curEnd) {
            if (intervals[i].end > curEnd) {
                curEnd = intervals[i].end;
            }
        } else {
            totalDuration += (curEnd - curStart);
            curStart = intervals[i].start;
            curEnd = intervals[i].end;
        }
    }
    totalDuration += (curEnd - curStart);

    *outDuration = totalDuration;
    *outEnd = curEnd;
}

static Uint64 METAL_INTERNAL_EffectiveGroupStart(
    const MetalTimestampInterval *intervals,
    Uint32 count)
{
    if (count == 2) {
        const Uint64 v0 = intervals[0].start;
        const Uint64 v1 = intervals[0].end;
        const Uint64 f0 = intervals[1].start;
        if (f0 > v1) {
            const Uint64 vDur = v1 - v0;
            return (f0 >= vDur) ? (f0 - vDur) : v0;
        }
        return SDL_min(v0, f0);
    }
    return intervals[0].start;
}

static Uint64 METAL_INTERNAL_EffectiveGroupEnd(
    const MetalTimestampInterval *intervals,
    Uint32 count)
{
    if (count == 2) {
        return SDL_max(intervals[0].end, intervals[1].end);
    }
    return intervals[0].end;
}

static inline Uint64 METAL_INTERNAL_ScaleTimestamp(Uint64 raw, double scale)
{
    return (scale == 1.0) ? raw : (Uint64)((double)raw * scale);
}

// Shader Compilation

typedef struct MetalLibraryFunction
{
    id<MTLLibrary> library;
    id<MTLFunction> function;
} MetalLibraryFunction;

static bool METAL_INTERNAL_IsValidMetalLibrary(
    const Uint8 *code,
    size_t codeSize)
{
    // Metal libraries have a 4 byte header containing `MTLB`.
    if (codeSize < 4 || code == NULL) {
        return false;
    }
    return SDL_memcmp(code, "MTLB", 4) == 0;
}

// This function assumes that it's called from within an autorelease pool
static MetalLibraryFunction METAL_INTERNAL_CompileShader(
    MetalRenderer *renderer,
    SDL_GPUShaderFormat format,
    const Uint8 *code,
    size_t codeSize,
    const char *entrypoint)
{
    MetalLibraryFunction libraryFunction = { nil, nil };
    id<MTLLibrary> library;
    NSError *error;
    dispatch_data_t data;
    id<MTLFunction> function;

    if (!entrypoint) {
        entrypoint = "main0";
    }

    if (format == SDL_GPU_SHADERFORMAT_MSL) {
        NSString *codeString = [[NSString alloc]
            initWithBytes:code
                   length:codeSize
                 encoding:NSUTF8StringEncoding];
        library = [renderer->device
            newLibraryWithSource:codeString
                         options:nil
                           error:&error];
    } else if (format == SDL_GPU_SHADERFORMAT_METALLIB) {
        if (!METAL_INTERNAL_IsValidMetalLibrary(code, codeSize)) {
            SET_STRING_ERROR_AND_RETURN(
                "The provided shader code is not a valid Metal library!",
                libraryFunction);
        }
        data = dispatch_data_create(
            code,
            codeSize,
            dispatch_get_global_queue(0, 0),
            DISPATCH_DATA_DESTRUCTOR_DEFAULT);
        library = [renderer->device newLibraryWithData:data error:&error];
    } else {
        SDL_assert(!"SDL_gpu.c should have already validated this!");
        return libraryFunction;
    }

    if (library == nil) {
        SDL_LogError(
            SDL_LOG_CATEGORY_GPU,
            "Creating MTLLibrary failed: %s",
            [[error description] cStringUsingEncoding:[NSString defaultCStringEncoding]]);
        return libraryFunction;
    } else if (error != nil) {
        SDL_LogWarn(
            SDL_LOG_CATEGORY_GPU,
            "Creating MTLLibrary failed: %s",
            [[error description] cStringUsingEncoding:[NSString defaultCStringEncoding]]);
    }

    function = [library newFunctionWithName:@(entrypoint)];
    if (function == nil) {
        SDL_LogError(
            SDL_LOG_CATEGORY_GPU,
            "Creating MTLFunction failed");
        return libraryFunction;
    }

    libraryFunction.library = library;
    libraryFunction.function = function;
    return libraryFunction;
}

// Disposal

static void METAL_INTERNAL_DestroyTextureContainer(
    MetalTextureContainer *container)
{
    for (Uint32 i = 0; i < container->header.backing_count; i += 1) {
        MetalTexture *texture = container->textures[i];
        for (Uint32 j = 0; j < texture->layeredViewCount; j += 1) {
            texture->layeredViews[j]->view = nil;
            SDL_free(texture->layeredViews[j]);
        }
        SDL_free(texture->layeredViews);
        texture->handle = nil;
        SDL_free(texture);
    }
    SDL_DestroyProperties(container->header.info.props);
    if (container->debugName != NULL) {
        SDL_free(container->debugName);
    }
    SDL_free(container->textures);
    SDL_free(container);
}

static void METAL_ReleaseTexture(
    SDL_GPURenderer *driverData,
    SDL_GPUTexture *texture)
{
    MetalRenderer *renderer = (MetalRenderer *)driverData;
    MetalTextureContainer *container = (MetalTextureContainer *)texture;

    SDL_LockMutex(renderer->disposeLock);

    EXPAND_ARRAY_IF_NEEDED(
        renderer->textureContainersToDestroy,
        MetalTextureContainer *,
        renderer->textureContainersToDestroyCount + 1,
        renderer->textureContainersToDestroyCapacity,
        renderer->textureContainersToDestroyCapacity + 1);

    renderer->textureContainersToDestroy[renderer->textureContainersToDestroyCount] = container;
    renderer->textureContainersToDestroyCount += 1;

    SDL_UnlockMutex(renderer->disposeLock);
}

static void METAL_ReleaseSampler(
    SDL_GPURenderer *driverData,
    SDL_GPUSampler *sampler)
{
    @autoreleasepool {
        MetalSampler *metalSampler = (MetalSampler *)sampler;
        metalSampler->handle = nil;
        SDL_free(metalSampler);
    }
}

static void METAL_INTERNAL_DestroyBufferContainer(
    MetalBufferContainer *container)
{
    for (Uint32 i = 0; i < container->bufferCount; i += 1) {
        container->buffers[i]->handle = nil;
        SDL_free(container->buffers[i]);
    }
    if (container->debugName != NULL) {
        SDL_free(container->debugName);
    }
    SDL_free(container->buffers);
    SDL_free(container);
}

static void METAL_ReleaseBuffer(
    SDL_GPURenderer *driverData,
    SDL_GPUBuffer *buffer)
{
    MetalRenderer *renderer = (MetalRenderer *)driverData;
    MetalBufferContainer *container = (MetalBufferContainer *)buffer;

    SDL_LockMutex(renderer->disposeLock);

    EXPAND_ARRAY_IF_NEEDED(
        renderer->bufferContainersToDestroy,
        MetalBufferContainer *,
        renderer->bufferContainersToDestroyCount + 1,
        renderer->bufferContainersToDestroyCapacity,
        renderer->bufferContainersToDestroyCapacity + 1);

    renderer->bufferContainersToDestroy[renderer->bufferContainersToDestroyCount] = container;
    renderer->bufferContainersToDestroyCount += 1;

    SDL_UnlockMutex(renderer->disposeLock);
}

static void METAL_ReleaseTransferBuffer(
    SDL_GPURenderer *driverData,
    SDL_GPUTransferBuffer *transferBuffer)
{
    METAL_ReleaseBuffer(
        driverData,
        (SDL_GPUBuffer *)transferBuffer);
}

static void METAL_ReleaseShader(
    SDL_GPURenderer *driverData,
    SDL_GPUShader *shader)
{
    @autoreleasepool {
        MetalShader *metalShader = (MetalShader *)shader;
        metalShader->function = nil;
        metalShader->library = nil;
        SDL_free(metalShader);
    }
}

static void METAL_ReleaseComputePipeline(
    SDL_GPURenderer *driverData,
    SDL_GPUComputePipeline *computePipeline)
{
    @autoreleasepool {
        MetalComputePipeline *metalComputePipeline = (MetalComputePipeline *)computePipeline;
        metalComputePipeline->handle = nil;
        SDL_free(metalComputePipeline);
    }
}

static void METAL_ReleaseGraphicsPipeline(
    SDL_GPURenderer *driverData,
    SDL_GPUGraphicsPipeline *graphicsPipeline)
{
    @autoreleasepool {
        MetalGraphicsPipeline *metalGraphicsPipeline = (MetalGraphicsPipeline *)graphicsPipeline;
        metalGraphicsPipeline->handle = nil;
        metalGraphicsPipeline->depth_stencil_state = nil;
        SDL_free(metalGraphicsPipeline);
    }
}

// Pipeline Creation

static SDL_GPUComputePipeline *METAL_CreateComputePipeline(
    SDL_GPURenderer *driverData,
    const SDL_GPUComputePipelineCreateInfo *createinfo)
{
    @autoreleasepool {
        MetalRenderer *renderer = (MetalRenderer *)driverData;
        MetalLibraryFunction libraryFunction;
        id<MTLComputePipelineState> handle;
        MetalComputePipeline *pipeline;
        NSError *error;

        libraryFunction = METAL_INTERNAL_CompileShader(
            renderer,
            createinfo->format,
            createinfo->code,
            createinfo->code_size,
            createinfo->entrypoint);

        if (libraryFunction.library == nil || libraryFunction.function == nil) {
            return NULL;
        }

        MTLComputePipelineDescriptor *descriptor = [MTLComputePipelineDescriptor new];
        descriptor.computeFunction = libraryFunction.function;

        if (SDL_HasProperty(createinfo->props, SDL_PROP_GPU_COMPUTEPIPELINE_CREATE_NAME_STRING)) {
            const char *name = SDL_GetStringProperty(createinfo->props, SDL_PROP_GPU_COMPUTEPIPELINE_CREATE_NAME_STRING, NULL);
            descriptor.label = @(name);
        }

        handle = [renderer->device newComputePipelineStateWithDescriptor:descriptor options:MTLPipelineOptionNone reflection: nil error:&error];
        if (error != NULL) {
            SET_ERROR_AND_RETURN("Creating compute pipeline failed: %s", [[error description] UTF8String], NULL);
        }

        pipeline = SDL_calloc(1, sizeof(MetalComputePipeline));
        pipeline->handle = handle;
        pipeline->header.numSamplers = createinfo->num_samplers;
        pipeline->header.numReadonlyStorageTextures = createinfo->num_readonly_storage_textures;
        pipeline->header.numReadWriteStorageTextures = createinfo->num_readwrite_storage_textures;
        pipeline->header.numReadonlyStorageBuffers = createinfo->num_readonly_storage_buffers;
        pipeline->header.numReadWriteStorageBuffers = createinfo->num_readwrite_storage_buffers;
        pipeline->header.numUniformBuffers = createinfo->num_uniform_buffers;
        pipeline->header.uses_resource_table = SDL_GetBooleanProperty(
            createinfo->props,
            SDL_PROP_GPU_COMPUTEPIPELINE_CREATE_USE_RESOURCE_TABLE_BOOLEAN,
            false);
        pipeline->header.numAccelerationStructures = (Uint32)SDL_GetNumberProperty(
            createinfo->props,
            SDL_PROP_GPU_COMPUTEPIPELINE_CREATE_NUM_ACCELERATION_STRUCTURES_NUMBER,
            0);
        pipeline->threadcountX = createinfo->threadcount_x;
        pipeline->threadcountY = createinfo->threadcount_y;
        pipeline->threadcountZ = createinfo->threadcount_z;

        return (SDL_GPUComputePipeline *)pipeline;
    }
}

static SDL_GPUGraphicsPipeline *METAL_CreateGraphicsPipeline(
    SDL_GPURenderer *driverData,
    const SDL_GPUGraphicsPipelineCreateInfo *createinfo)
{
    @autoreleasepool {
        MetalRenderer *renderer = (MetalRenderer *)driverData;
        MetalShader *vertexShader = (MetalShader *)createinfo->vertex_shader;
        MetalShader *fragmentShader = (MetalShader *)createinfo->fragment_shader;
        MTLRenderPipelineDescriptor *pipelineDescriptor;
        const SDL_GPUColorTargetBlendState *blendState;
        MTLVertexDescriptor *vertexDescriptor;
        Uint32 binding;
        MTLDepthStencilDescriptor *depthStencilDescriptor;
        MTLStencilDescriptor *frontStencilDescriptor = NULL;
        MTLStencilDescriptor *backStencilDescriptor = NULL;
        id<MTLDepthStencilState> depthStencilState = nil;
        id<MTLRenderPipelineState> pipelineState = nil;
        NSError *error = NULL;
        MetalGraphicsPipeline *result = NULL;
        const Uint32 viewMask = createinfo->target_info.view_mask;
        // Vertex and shader buffers share Metal's argument table. The public
        // vertex slot mapping starts at 14, even for shaders with storage writes.
        const Uint32 shaderBuffers = vertexShader->numUniformBuffers + vertexShader->numReadOnlyStorageBuffers + vertexShader->numReadWriteStorageBuffers;
        const Uint32 firstSlot = SDL_max(shaderBuffers, METAL_FIRST_VERTEX_BUFFER_SLOT) - METAL_FIRST_VERTEX_BUFFER_SLOT;
        const Uint32 slotLimit = vertexShader->usesResourceTable ? METAL_BINDLESS_STORAGE_BUFFER_SLOT - METAL_FIRST_VERTEX_BUFFER_SLOT : MAX_VERTEX_BUFFERS;

        if (viewMask != 0) {
            const Uint32 requiredLayers = SDL_GPU_ViewMaskRequiredLayers(viewMask);
            if (renderer->maxMultiviewViews == 0 || requiredLayers > renderer->maxMultiviewViews) {
                SDL_SetError("Graphics pipeline view_mask requires %u views, but Metal device supports at most %u",
                             requiredLayers, renderer->maxMultiviewViews);
                return NULL;
            }
            if (createinfo->multisample_state.sample_count > SDL_GPU_SAMPLECOUNT_1 &&
                !renderer->supportsMultiviewMSAA) {
                SET_STRING_ERROR_AND_RETURN("Multisampled single-pass multiview is not supported on this Metal device", NULL);
            }
        }

        if (renderer->debugMode) {
            if (vertexShader->stage != SDL_GPU_SHADERSTAGE_VERTEX) {
                SDL_assert_release(!"CreateGraphicsPipeline was passed a fragment shader for the vertex stage");
            }
            if (fragmentShader->stage != SDL_GPU_SHADERSTAGE_FRAGMENT) {
                SDL_assert_release(!"CreateGraphicsPipeline was passed a vertex shader for the fragment stage");
            }
        }
#ifdef SDL_PLATFORM_VISIONOS
        // The default is depth clipping enabled and it can't be changed
        if (!createinfo->rasterizer_state.enable_depth_clip) {
            SDL_assert_release(!"Rasterizer state enable_depth_clip must be true on this platform");
        }
#endif

        pipelineDescriptor = [MTLRenderPipelineDescriptor new];

        // Blend

        for (Uint32 i = 0; i < createinfo->target_info.num_color_targets; i += 1) {
            blendState = &createinfo->target_info.color_target_descriptions[i].blend_state;
            SDL_GPUColorComponentFlags colorWriteMask = blendState->enable_color_write_mask ?
                blendState->color_write_mask :
                0xF;

            pipelineDescriptor.colorAttachments[i].pixelFormat = SDLToMetal_TextureFormat(createinfo->target_info.color_target_descriptions[i].format);
            pipelineDescriptor.colorAttachments[i].writeMask = SDLToMetal_ColorWriteMask(colorWriteMask);
            pipelineDescriptor.colorAttachments[i].blendingEnabled = blendState->enable_blend;
            pipelineDescriptor.colorAttachments[i].rgbBlendOperation = SDLToMetal_BlendOp[blendState->color_blend_op];
            pipelineDescriptor.colorAttachments[i].alphaBlendOperation = SDLToMetal_BlendOp[blendState->alpha_blend_op];
            pipelineDescriptor.colorAttachments[i].sourceRGBBlendFactor = SDLToMetal_BlendFactor[blendState->src_color_blendfactor];
            pipelineDescriptor.colorAttachments[i].sourceAlphaBlendFactor = SDLToMetal_BlendFactor[blendState->src_alpha_blendfactor];
            pipelineDescriptor.colorAttachments[i].destinationRGBBlendFactor = SDLToMetal_BlendFactor[blendState->dst_color_blendfactor];
            pipelineDescriptor.colorAttachments[i].destinationAlphaBlendFactor = SDLToMetal_BlendFactor[blendState->dst_alpha_blendfactor];
        }

        // Multisample

        pipelineDescriptor.rasterSampleCount = SDLToMetal_SampleCount[createinfo->multisample_state.sample_count];
        pipelineDescriptor.alphaToCoverageEnabled = createinfo->multisample_state.enable_alpha_to_coverage;

        // Depth Stencil

        if (createinfo->target_info.has_depth_stencil_target) {
            pipelineDescriptor.depthAttachmentPixelFormat = SDLToMetal_TextureFormat(createinfo->target_info.depth_stencil_format);
            if (IsStencilFormat(createinfo->target_info.depth_stencil_format)) {
                pipelineDescriptor.stencilAttachmentPixelFormat = SDLToMetal_TextureFormat(createinfo->target_info.depth_stencil_format);
            }

            if (createinfo->depth_stencil_state.enable_stencil_test) {
                frontStencilDescriptor = [MTLStencilDescriptor new];
                frontStencilDescriptor.stencilCompareFunction = SDLToMetal_CompareOp[createinfo->depth_stencil_state.front_stencil_state.compare_op];
                frontStencilDescriptor.stencilFailureOperation = SDLToMetal_StencilOp[createinfo->depth_stencil_state.front_stencil_state.fail_op];
                frontStencilDescriptor.depthStencilPassOperation = SDLToMetal_StencilOp[createinfo->depth_stencil_state.front_stencil_state.pass_op];
                frontStencilDescriptor.depthFailureOperation = SDLToMetal_StencilOp[createinfo->depth_stencil_state.front_stencil_state.depth_fail_op];
                frontStencilDescriptor.readMask = createinfo->depth_stencil_state.compare_mask;
                frontStencilDescriptor.writeMask = createinfo->depth_stencil_state.write_mask;

                backStencilDescriptor = [MTLStencilDescriptor new];
                backStencilDescriptor.stencilCompareFunction = SDLToMetal_CompareOp[createinfo->depth_stencil_state.back_stencil_state.compare_op];
                backStencilDescriptor.stencilFailureOperation = SDLToMetal_StencilOp[createinfo->depth_stencil_state.back_stencil_state.fail_op];
                backStencilDescriptor.depthStencilPassOperation = SDLToMetal_StencilOp[createinfo->depth_stencil_state.back_stencil_state.pass_op];
                backStencilDescriptor.depthFailureOperation = SDLToMetal_StencilOp[createinfo->depth_stencil_state.back_stencil_state.depth_fail_op];
                backStencilDescriptor.readMask = createinfo->depth_stencil_state.compare_mask;
                backStencilDescriptor.writeMask = createinfo->depth_stencil_state.write_mask;
            }

            depthStencilDescriptor = [MTLDepthStencilDescriptor new];
            depthStencilDescriptor.depthCompareFunction = createinfo->depth_stencil_state.enable_depth_test ? SDLToMetal_CompareOp[createinfo->depth_stencil_state.compare_op] : MTLCompareFunctionAlways;
            // Disable write when test is disabled, to match other APIs' behavior
            depthStencilDescriptor.depthWriteEnabled = createinfo->depth_stencil_state.enable_depth_write && createinfo->depth_stencil_state.enable_depth_test;
            depthStencilDescriptor.frontFaceStencil = frontStencilDescriptor;
            depthStencilDescriptor.backFaceStencil = backStencilDescriptor;

            depthStencilState = [renderer->device newDepthStencilStateWithDescriptor:depthStencilDescriptor];
        }

        // Shaders

        pipelineDescriptor.vertexFunction = vertexShader->function;
        pipelineDescriptor.fragmentFunction = fragmentShader->function;

        // Vertex Descriptor

        if (createinfo->vertex_input_state.num_vertex_buffers > 0) {
            vertexDescriptor = [MTLVertexDescriptor vertexDescriptor];

            for (Uint32 i = 0; i < createinfo->vertex_input_state.num_vertex_attributes; i += 1) {
                Uint32 loc = createinfo->vertex_input_state.vertex_attributes[i].location;
                vertexDescriptor.attributes[loc].format = SDLToMetal_VertexFormat[createinfo->vertex_input_state.vertex_attributes[i].format];
                vertexDescriptor.attributes[loc].offset = createinfo->vertex_input_state.vertex_attributes[i].offset;
                vertexDescriptor.attributes[loc].bufferIndex =
                    METAL_FIRST_VERTEX_BUFFER_SLOT + createinfo->vertex_input_state.vertex_attributes[i].buffer_slot;
            }

            for (Uint32 i = 0; i < createinfo->vertex_input_state.num_vertex_buffers; i += 1) {
                const SDL_GPUVertexBufferDescription *desc = &createinfo->vertex_input_state.vertex_buffer_descriptions[i];
                if (desc->slot < firstSlot || desc->slot >= slotLimit) {
                    SET_STRING_ERROR_AND_RETURN("Vertex buffer slot overlaps Metal shader resources or exceeds the slot limit", NULL);
                }
                binding = METAL_FIRST_VERTEX_BUFFER_SLOT + desc->slot;
                if (desc->pitch == 0) {
                    // Metal doesn't allow a zero stride, but a constant step function
                    // gives the same result: every vertex/instance reads the same data.
                    // The stride is never applied, but must still cover the attributes.
                    Uint32 stride = 4;
                    for (Uint32 j = 0; j < createinfo->vertex_input_state.num_vertex_attributes; j += 1) {
                        const SDL_GPUVertexAttribute *attr = &createinfo->vertex_input_state.vertex_attributes[j];
                        if (attr->buffer_slot == desc->slot) {
                            stride = SDL_max(stride, attr->offset + VertexElementFormatSize(attr->format));
                        }
                    }
                    vertexDescriptor.layouts[binding].stepFunction = MTLVertexStepFunctionConstant;
                    vertexDescriptor.layouts[binding].stepRate = 0;
                    vertexDescriptor.layouts[binding].stride = (stride + 3) & ~3;
                } else {
                    vertexDescriptor.layouts[binding].stepFunction = SDLToMetal_StepFunction[desc->input_rate];
                    vertexDescriptor.layouts[binding].stepRate = 1;
                    vertexDescriptor.layouts[binding].stride = desc->pitch;
                }
            }

            pipelineDescriptor.vertexDescriptor = vertexDescriptor;
        }

        if (viewMask != 0) {
            const Uint32 requiredLayers = SDL_GPU_ViewMaskRequiredLayers(viewMask);
            const Uint32 viewCount = SDL_GPU_ViewMaskViewCount(viewMask);
            if (@available(macOS 10.15.4, iOS 13.0, tvOS 16.0, *)) {
                if (requiredLayers > 1) {
                    pipelineDescriptor.maxVertexAmplificationCount = SDL_max(viewCount, 2u);
                }
            }
            if (@available(macOS 10.11, iOS 12.0, tvOS 14.5, *)) {
                pipelineDescriptor.inputPrimitiveTopology = SDLToMetal_PrimitiveTopologyClass[createinfo->primitive_type];
            }
        }

        if (SDL_HasProperty(createinfo->props, SDL_PROP_GPU_GRAPHICSPIPELINE_CREATE_NAME_STRING)) {
            const char *name = SDL_GetStringProperty(createinfo->props, SDL_PROP_GPU_GRAPHICSPIPELINE_CREATE_NAME_STRING, NULL);
            pipelineDescriptor.label = @(name);
        }

        // Create the graphics pipeline

        pipelineState = [renderer->device newRenderPipelineStateWithDescriptor:pipelineDescriptor error:&error];
        if (error != NULL) {
            SET_ERROR_AND_RETURN("Creating render pipeline failed: %s", [[error description] UTF8String], NULL);
        }

        result = SDL_calloc(1, sizeof(MetalGraphicsPipeline));
        result->handle = pipelineState;
        result->depth_stencil_state = depthStencilState;
        result->rasterizerState = createinfo->rasterizer_state;
        result->primitiveType = createinfo->primitive_type;
        result->header.num_vertex_samplers = vertexShader->numSamplers;
        result->header.num_vertex_uniform_buffers = vertexShader->numUniformBuffers;
        result->header.num_vertex_readonly_storage_buffers = vertexShader->numReadOnlyStorageBuffers;
        result->header.num_vertex_readonly_storage_textures = vertexShader->numReadOnlyStorageTextures;
        result->header.num_vertex_readwrite_storage_buffers = vertexShader->numReadWriteStorageBuffers;
        result->header.num_vertex_readwrite_storage_textures = vertexShader->numReadWriteStorageTextures;
        result->header.num_fragment_samplers = fragmentShader->numSamplers;
        result->header.num_fragment_uniform_buffers = fragmentShader->numUniformBuffers;
        result->header.num_fragment_readonly_storage_buffers = fragmentShader->numReadOnlyStorageBuffers;
        result->header.num_fragment_readonly_storage_textures = fragmentShader->numReadOnlyStorageTextures;
        result->header.num_fragment_readwrite_storage_buffers = fragmentShader->numReadWriteStorageBuffers;
        result->header.num_fragment_readwrite_storage_textures = fragmentShader->numReadWriteStorageTextures;
        result->header.view_mask = viewMask;
        result->header.enable_foveation = createinfo->target_info.enable_foveation;
        result->firstVertexBufferSlot = firstSlot;
        result->vertexBufferSlotLimit = slotLimit;
        result->usesVertexResourceTable = vertexShader->usesResourceTable;
        result->usesFragmentResourceTable = fragmentShader->usesResourceTable;
        result->header.uses_resource_table =
            vertexShader->usesResourceTable || fragmentShader->usesResourceTable;
        return (SDL_GPUGraphicsPipeline *)result;
    }
}

// Debug Naming

static void METAL_SetBufferName(
    SDL_GPURenderer *driverData,
    SDL_GPUBuffer *buffer,
    const char *text)
{
    @autoreleasepool {
        MetalBufferContainer *container = (MetalBufferContainer *)buffer;

        if (container->debugName != NULL) {
            SDL_free(container->debugName);
        }

        container->debugName = SDL_strdup(text);

        for (Uint32 i = 0; i < container->bufferCount; i += 1) {
            container->buffers[i]->handle.label = @(text);
        }
    }
}

static void METAL_SetTextureName(
    SDL_GPURenderer *driverData,
    SDL_GPUTexture *texture,
    const char *text)
{
    @autoreleasepool {
        MetalTextureContainer *container = (MetalTextureContainer *)texture;

        if (container->debugName != NULL) {
            SDL_free(container->debugName);
        }

        container->debugName = SDL_strdup(text);

        for (Uint32 i = 0; i < container->header.backing_count; i += 1) {
            container->textures[i]->handle.label = @(text);
        }
    }
}

static void METAL_InsertDebugLabel(
    SDL_GPUCommandBuffer *commandBuffer,
    const char *text)
{
    @autoreleasepool {
        MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
        NSString *label = @(text);

        if (metalCommandBuffer->renderEncoder) {
            [metalCommandBuffer->renderEncoder insertDebugSignpost:label];
        } else if (metalCommandBuffer->blitEncoder) {
            [metalCommandBuffer->blitEncoder insertDebugSignpost:label];
        } else if (metalCommandBuffer->computeEncoder) {
            [metalCommandBuffer->computeEncoder insertDebugSignpost:label];
        } else {
            // Metal doesn't have insertDebugSignpost for command buffers...
            [metalCommandBuffer->handle pushDebugGroup:label];
            [metalCommandBuffer->handle popDebugGroup];
        }
    }
}

static void METAL_PushDebugGroup(
    SDL_GPUCommandBuffer *commandBuffer,
    const char *name)
{
    @autoreleasepool {
        MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
        NSString *label = @(name);

        if (metalCommandBuffer->renderEncoder) {
            [metalCommandBuffer->renderEncoder pushDebugGroup:label];
        } else if (metalCommandBuffer->blitEncoder) {
            [metalCommandBuffer->blitEncoder pushDebugGroup:label];
        } else if (metalCommandBuffer->computeEncoder) {
            [metalCommandBuffer->computeEncoder pushDebugGroup:label];
        } else {
            [metalCommandBuffer->handle pushDebugGroup:label];
        }
    }
}

static void METAL_PopDebugGroup(
    SDL_GPUCommandBuffer *commandBuffer)
{
    @autoreleasepool {
        MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;

        if (metalCommandBuffer->renderEncoder) {
            [metalCommandBuffer->renderEncoder popDebugGroup];
        } else if (metalCommandBuffer->blitEncoder) {
            [metalCommandBuffer->blitEncoder popDebugGroup];
        } else if (metalCommandBuffer->computeEncoder) {
            [metalCommandBuffer->computeEncoder popDebugGroup];
        } else {
            [metalCommandBuffer->handle popDebugGroup];
        }
    }
}

// Resource Creation

static SDL_GPUSampler *METAL_CreateSampler(
    SDL_GPURenderer *driverData,
    const SDL_GPUSamplerCreateInfo *createinfo)
{
    @autoreleasepool {
        MetalRenderer *renderer = (MetalRenderer *)driverData;
        MTLSamplerDescriptor *samplerDesc = [MTLSamplerDescriptor new];
        id<MTLSamplerState> sampler;
        MetalSampler *metalSampler;

        samplerDesc.sAddressMode = SDLToMetal_SamplerAddressMode[createinfo->address_mode_u];
        samplerDesc.tAddressMode = SDLToMetal_SamplerAddressMode[createinfo->address_mode_v];
        samplerDesc.rAddressMode = SDLToMetal_SamplerAddressMode[createinfo->address_mode_w];
        samplerDesc.minFilter = SDLToMetal_MinMagFilter[createinfo->min_filter];
        samplerDesc.magFilter = SDLToMetal_MinMagFilter[createinfo->mag_filter];
        samplerDesc.mipFilter = SDLToMetal_MipFilter[createinfo->mipmap_mode]; // FIXME: Is this right with non-mipmapped samplers?
        samplerDesc.lodMinClamp = createinfo->min_lod;
        samplerDesc.lodMaxClamp = createinfo->max_lod;
        samplerDesc.maxAnisotropy = (NSUInteger)((createinfo->enable_anisotropy) ? createinfo->max_anisotropy : 1);
        samplerDesc.compareFunction = (createinfo->enable_compare) ? SDLToMetal_CompareOp[createinfo->compare_op] : MTLCompareFunctionAlways;
        if (renderer->supportsBindless) {
            if (@available(macOS 10.13, iOS 11.0, tvOS 11.0, *)) {
                samplerDesc.supportArgumentBuffers = YES;
            }
        }

        if (SDL_HasProperty(createinfo->props, SDL_PROP_GPU_SAMPLER_CREATE_NAME_STRING)) {
            const char *name = SDL_GetStringProperty(createinfo->props, SDL_PROP_GPU_SAMPLER_CREATE_NAME_STRING, NULL);
            samplerDesc.label = @(name);
        }

        sampler = [renderer->device newSamplerStateWithDescriptor:samplerDesc];
        if (sampler == NULL) {
            SET_STRING_ERROR_AND_RETURN("Failed to create sampler", NULL);
        }

        metalSampler = (MetalSampler *)SDL_calloc(1, sizeof(MetalSampler));
        metalSampler->handle = sampler;
        return (SDL_GPUSampler *)metalSampler;
    }
}

static SDL_GPUShader *METAL_CreateShader(
    SDL_GPURenderer *driverData,
    const SDL_GPUShaderCreateInfo2 *createinfo)
{
    @autoreleasepool {
        MetalLibraryFunction libraryFunction;
        MetalShader *result;

        libraryFunction = METAL_INTERNAL_CompileShader(
            (MetalRenderer *)driverData,
            createinfo->format,
            createinfo->code,
            createinfo->code_size,
            createinfo->entrypoint);

        if (libraryFunction.library == nil || libraryFunction.function == nil) {
            return NULL;
        }

        result = SDL_calloc(1, sizeof(MetalShader));
        result->library = libraryFunction.library;
        result->function = libraryFunction.function;
        result->stage = createinfo->stage;
        result->numSamplers = createinfo->num_samplers;
        result->numReadOnlyStorageBuffers = createinfo->num_readonly_storage_buffers;
        result->numReadOnlyStorageTextures = createinfo->num_readonly_storage_textures;
        result->numReadWriteStorageBuffers = createinfo->num_readwrite_storage_buffers;
        result->numReadWriteStorageTextures = createinfo->num_readwrite_storage_textures;
        result->numUniformBuffers = createinfo->num_uniform_buffers;
        result->usesResourceTable = SDL_GetBooleanProperty(
            createinfo->props,
            SDL_PROP_GPU_SHADER_CREATE_USE_RESOURCE_TABLE_BOOLEAN,
            false);
        return (SDL_GPUShader *)result;
    }
}

// This function assumes that it's called from within an autorelease pool
static bool METAL_INTERNAL_SupportsMemorylessTextures(id<MTLDevice> device)
{
#if defined(SDL_PLATFORM_VISIONOS)
    return true;
#elif defined(SDL_PLATFORM_MACOS)
    if (@available(macOS 11.0, *)) {
        return [device supportsFamily:MTLGPUFamilyApple1];
    }
    return false;
#else
    if (@available(iOS 13.0, tvOS 13.0, *)) {
        return [device supportsFamily:MTLGPUFamilyApple1];
    }
    return false;
#endif
}

static MetalTexture *METAL_INTERNAL_CreateTexture(
    MetalRenderer *renderer,
    const SDL_GPUTextureCreateInfo *createinfo,
    const char *debugName)
{
    MTLTextureDescriptor *textureDescriptor = [MTLTextureDescriptor new];
    id<MTLTexture> texture;
    MetalTexture *metalTexture;

    textureDescriptor.textureType = SDLToMetal_TextureType(createinfo->type, createinfo->sample_count > SDL_GPU_SAMPLECOUNT_1);
    textureDescriptor.pixelFormat = SDLToMetal_TextureFormat(createinfo->format);
    // This format isn't natively supported so let's swizzle!
    if (createinfo->format == SDL_GPU_TEXTUREFORMAT_B4G4R4A4_UNORM) {
        if (@available(macOS 10.15, iOS 13.0, tvOS 13.0, *)) {
            textureDescriptor.swizzle = MTLTextureSwizzleChannelsMake(MTLTextureSwizzleGreen,
                                                                      MTLTextureSwizzleBlue,
                                                                      MTLTextureSwizzleAlpha,
                                                                      MTLTextureSwizzleRed);
        } else {
            SET_STRING_ERROR_AND_RETURN("SDL_GPU_TEXTUREFORMAT_B4G4R4A4_UNORM is not supported", NULL);
        }
    }

    textureDescriptor.width = createinfo->width;
    textureDescriptor.height = createinfo->height;
    textureDescriptor.depth = (createinfo->type == SDL_GPU_TEXTURETYPE_3D) ? createinfo->layer_count_or_depth : 1;
    textureDescriptor.mipmapLevelCount = createinfo->num_levels;
    textureDescriptor.sampleCount = SDLToMetal_SampleCount[createinfo->sample_count];
    textureDescriptor.arrayLength =
        (createinfo->type == SDL_GPU_TEXTURETYPE_2D_ARRAY || createinfo->type == SDL_GPU_TEXTURETYPE_CUBE_ARRAY)
            ? createinfo->layer_count_or_depth
            : 1;
    textureDescriptor.storageMode = MTLStorageModePrivate;
    if ((createinfo->usage & SDL_GPU_TEXTUREUSAGE_TRANSIENT) &&
        createinfo->type != SDL_GPU_TEXTURETYPE_3D &&
        METAL_INTERNAL_SupportsMemorylessTextures(renderer->device)) {
        if (@available(macOS 11.0, iOS 10.0, tvOS 10.0, *)) {
            textureDescriptor.storageMode = MTLStorageModeMemoryless;
        }
    }

    textureDescriptor.usage = 0;
    if (createinfo->usage & (SDL_GPU_TEXTUREUSAGE_COLOR_TARGET |
                             SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET)) {
        textureDescriptor.usage |= MTLTextureUsageRenderTarget;
    }
    if (createinfo->usage & (SDL_GPU_TEXTUREUSAGE_SAMPLER |
                             SDL_GPU_TEXTUREUSAGE_GRAPHICS_STORAGE_READ |
                             SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_READ)) {
        textureDescriptor.usage |= MTLTextureUsageShaderRead;
    }
    if (createinfo->usage & (SDL_GPU_TEXTUREUSAGE_GRAPHICS_STORAGE_WRITE |
                             SDL_GPU_TEXTUREUSAGE_GRAPHICS_STORAGE_SIMULTANEOUS_READ_WRITE |
                             SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE |
                             SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_SIMULTANEOUS_READ_WRITE)) {
        textureDescriptor.usage |= MTLTextureUsageShaderWrite;
    }

    texture = [renderer->device newTextureWithDescriptor:textureDescriptor];
    if (texture == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_GPU, "Failed to create MTLTexture!");
        return NULL;
    }

    metalTexture = (MetalTexture *)SDL_calloc(1, sizeof(MetalTexture));
    metalTexture->handle = texture;
    SDL_SetAtomicInt(&metalTexture->referenceCount, 0);

    if (debugName != NULL) {
        metalTexture->handle.label = @(debugName);
    }

    return metalTexture;
}

static bool METAL_SupportsSampleCount(
    SDL_GPURenderer *driverData,
    SDL_GPUTextureFormat format,
    SDL_GPUSampleCount sampleCount)
{
    @autoreleasepool {
        MetalRenderer *renderer = (MetalRenderer *)driverData;
        NSUInteger mtlSampleCount = SDLToMetal_SampleCount[sampleCount];
        return [renderer->device supportsTextureSampleCount:mtlSampleCount];
    }
}

static bool METAL_GetFoveationCapabilities(
    SDL_GPURenderer *driverData,
    SDL_GPUFoveationCapabilities *capabilities)
{
    MetalRenderer *renderer = (MetalRenderer *)driverData;
    *capabilities = renderer->foveationCaps;
    return true;
}

static SDL_GPURasterizationRateMap *METAL_CreateRasterizationRateMap(
    SDL_GPURenderer *driverData,
    const SDL_GPURasterizationRateMapCreateInfo *createinfo)
{
    @autoreleasepool {
        MetalRenderer *renderer = (MetalRenderer *)driverData;
        if (renderer->foveationCaps.method != SDL_GPU_FOVEATIONMETHOD_RASTERIZATION_RATE_MAP) {
            SET_STRING_ERROR_AND_RETURN("Metal rasterization rate maps are not enabled on this device", NULL);
        }

        if (@available(macOS 10.15.4, iOS 13.0, tvOS 16.0, *)) {
            void *externalMapPtr = (createinfo->props != 0)
                ? SDL_GetPointerProperty(
                      createinfo->props,
                      SDL_PROP_GPU_RASTERIZATIONRATEMAP_CREATE_METAL_MAP_POINTER,
                      NULL)
                : NULL;
            if (externalMapPtr != NULL) {
                id<MTLRasterizationRateMap> mtlMap = (__bridge id<MTLRasterizationRateMap>)externalMapPtr;
                if (mtlMap.device != renderer->device) {
                    SET_STRING_ERROR_AND_RETURN("Imported MTLRasterizationRateMap belongs to a different MTLDevice", NULL);
                }
                if (mtlMap.screenSize.width == 0 || mtlMap.screenSize.height == 0 || mtlMap.layerCount == 0) {
                    SET_STRING_ERROR_AND_RETURN("Imported MTLRasterizationRateMap has invalid dimensions or layer count", NULL);
                }

                MetalRasterizationRateMap *map =
                    (MetalRasterizationRateMap *)SDL_calloc(1, sizeof(MetalRasterizationRateMap));
                if (map == NULL) {
                    return NULL;
                }

                map->header.screen_width = (Uint32)mtlMap.screenSize.width;
                map->header.screen_height = (Uint32)mtlMap.screenSize.height;
                map->header.num_layers = (Uint32)mtlMap.layerCount;
                map->handle = mtlMap;
                return (SDL_GPURasterizationRateMap *)map;
            }

            MTLRasterizationRateMapDescriptor *descriptor =
                [MTLRasterizationRateMapDescriptor
                    rasterizationRateMapDescriptorWithScreenSize:MTLSizeMake(
                                                                     createinfo->screen_width,
                                                                     createinfo->screen_height,
                                                                     0)];
            if (descriptor == nil) {
                SET_STRING_ERROR_AND_RETURN("Failed to create MTLRasterizationRateMapDescriptor", NULL);
            }

            if (createinfo->props != 0) {
                const char *debugName = SDL_GetStringProperty(
                    createinfo->props,
                    SDL_PROP_GPU_RASTERIZATIONRATEMAP_CREATE_NAME_STRING,
                    NULL);
                if (debugName != NULL) {
                    descriptor.label = @(debugName);
                }
            }

            for (Uint32 i = 0; i < createinfo->num_layers; i += 1) {
                const SDL_GPURasterizationRateLayerInfo *layerInfo = &createinfo->layers[i];
                MTLSize sampleCount = MTLSizeMake(
                    layerInfo->num_horizontal_rates,
                    layerInfo->num_vertical_rates,
                    0);
                MTLRasterizationRateLayerDescriptor *layerDesc =
                    [[MTLRasterizationRateLayerDescriptor alloc]
                        initWithSampleCount:sampleCount
                                 horizontal:layerInfo->horizontal_rates
                                   vertical:layerInfo->vertical_rates];
                if (layerDesc == nil) {
                    SET_STRING_ERROR_AND_RETURN("Failed to create MTLRasterizationRateLayerDescriptor", NULL);
                }
                [descriptor setLayer:layerDesc atIndex:i];
            }

            id<MTLRasterizationRateMap> mtlMap =
                [renderer->device newRasterizationRateMapWithDescriptor:descriptor];
            if (mtlMap == nil) {
                SET_STRING_ERROR_AND_RETURN("Failed to compile MTLRasterizationRateMap", NULL);
            }

            MetalRasterizationRateMap *map =
                (MetalRasterizationRateMap *)SDL_calloc(1, sizeof(MetalRasterizationRateMap));
            if (map == NULL) {
                return NULL;
            }

            map->header.screen_width = (Uint32)mtlMap.screenSize.width;
            map->header.screen_height = (Uint32)mtlMap.screenSize.height;
            map->header.num_layers = (Uint32)mtlMap.layerCount;
            map->handle = mtlMap;
            return (SDL_GPURasterizationRateMap *)map;
        }

        SET_STRING_ERROR_AND_RETURN("Metal rasterization rate maps require macOS 10.15.4 / iOS 13.0 / tvOS 16.0 or newer", NULL);
    }
}

static void METAL_ReleaseRasterizationRateMap(
    SDL_GPURenderer *driverData,
    SDL_GPURasterizationRateMap *map)
{
    (void)driverData;
    @autoreleasepool {
        MetalRasterizationRateMap *metalMap = (MetalRasterizationRateMap *)map;
        metalMap->handle = nil;
        SDL_free(metalMap);
    }
}

static bool METAL_GetRasterizationRateMapPhysicalSize(
    SDL_GPURenderer *driverData,
    SDL_GPURasterizationRateMap *map,
    Uint32 layer,
    Uint32 *width,
    Uint32 *height)
{
    MetalRenderer *renderer = (MetalRenderer *)driverData;
    (void)renderer;
    @autoreleasepool {
        if (@available(macOS 10.15.4, iOS 13.0, tvOS 16.0, *)) {
            MetalRasterizationRateMap *metalMap = (MetalRasterizationRateMap *)map;
            id<MTLRasterizationRateMap> mtlMap = (id<MTLRasterizationRateMap>)metalMap->handle;
            MTLSize phys = [mtlMap physicalSizeForLayer:layer];
            if (width != NULL) {
                *width = (Uint32)phys.width;
            }
            if (height != NULL) {
                *height = (Uint32)phys.height;
            }
            return true;
        }
        SET_STRING_ERROR_AND_RETURN("Metal rasterization rate maps are unavailable on this OS version", false);
    }
}

static bool METAL_GetRasterizationRateMapParameterData(
    SDL_GPURenderer *driverData,
    SDL_GPURasterizationRateMap *map,
    void *data,
    size_t *size,
    size_t *alignment)
{
    @autoreleasepool {
        MetalRenderer *renderer = (MetalRenderer *)driverData;
        if (@available(macOS 10.15.4, iOS 13.0, tvOS 16.0, *)) {
            MetalRasterizationRateMap *metalMap = (MetalRasterizationRateMap *)map;
            id<MTLRasterizationRateMap> mtlMap = (id<MTLRasterizationRateMap>)metalMap->handle;
            MTLSizeAndAlign pba = mtlMap.parameterBufferSizeAndAlign;
            if (alignment != NULL) {
                *alignment = (size_t)pba.align;
            }
            if (data == NULL) {
                *size = (size_t)pba.size;
                return true;
            }
            if (*size < (size_t)pba.size) {
                *size = (size_t)pba.size;
                SET_STRING_ERROR_AND_RETURN("Destination buffer is too small for rasterization rate map parameter data", false);
            }
            if (pba.size == 0) {
                *size = 0;
                return true;
            }
            id<MTLBuffer> staging =
                [renderer->device newBufferWithLength:pba.size options:MTLResourceStorageModeShared];
            if (staging == nil) {
                SET_STRING_ERROR_AND_RETURN("Failed to allocate staging buffer for rasterization rate map parameter data", false);
            }
            [mtlMap copyParameterDataToBuffer:staging offset:0];
            SDL_memcpy(data, staging.contents, (size_t)pba.size);
            *size = (size_t)pba.size;
            return true;
        }
        SET_STRING_ERROR_AND_RETURN("Metal rasterization rate maps are unavailable on this OS version", false);
    }
}

static bool METAL_MapRasterizationRateCoordinates(
    SDL_GPURenderer *driverData,
    SDL_GPURasterizationRateMap *map,
    Uint32 layer,
    bool screen_to_physical,
    float x,
    float y,
    float *out_x,
    float *out_y)
{
    MetalRenderer *renderer = (MetalRenderer *)driverData;
    (void)renderer;
    @autoreleasepool {
        if (@available(macOS 10.15.4, iOS 13.0, tvOS 16.0, *)) {
            MetalRasterizationRateMap *metalMap = (MetalRasterizationRateMap *)map;
            id<MTLRasterizationRateMap> mtlMap = (id<MTLRasterizationRateMap>)metalMap->handle;
            MTLCoordinate2D mapped = screen_to_physical
                ? [mtlMap mapScreenToPhysicalCoordinates:MTLCoordinate2DMake(x, y) forLayer:layer]
                : [mtlMap mapPhysicalToScreenCoordinates:MTLCoordinate2DMake(x, y) forLayer:layer];
            *out_x = mapped.x;
            *out_y = mapped.y;
            return true;
        }
        SET_STRING_ERROR_AND_RETURN("Metal rasterization rate maps are unavailable on this OS version", false);
    }
}

static bool METAL_INTERNAL_UsesMemorylessStorage(MetalTexture *texture)
{
    if (@available(macOS 11.0, iOS 10.0, tvOS 10.0, *)) {
        return texture->handle.storageMode == MTLStorageModeMemoryless;
    }
    return false;
}

// This function assumes that it's called from within an autorelease pool
static MetalTextureContainer *METAL_INTERNAL_CreateExternalTextureContainer(
    MetalRenderer *renderer,
    id<MTLTexture> externalTexture,
    const SDL_GPUTextureCreateInfo *createinfo)
{
    if (externalTexture == nil) {
        SET_STRING_ERROR_AND_RETURN("Imported MTLTexture cannot be NULL", NULL);
    }

    if (externalTexture.device != renderer->device) {
        SET_STRING_ERROR_AND_RETURN("Imported MTLTexture belongs to a different MTLDevice", NULL);
    }

    MTLPixelFormat expectedFormat = SDLToMetal_TextureFormat(createinfo->format);
    if (expectedFormat == MTLPixelFormatInvalid) {
        SET_STRING_ERROR_AND_RETURN("Unsupported texture format for imported MTLTexture", NULL);
    }
    if (externalTexture.pixelFormat != expectedFormat) {
        SET_STRING_ERROR_AND_RETURN("Imported MTLTexture pixelFormat does not match createinfo->format", NULL);
    }

    bool isMSAA = (createinfo->sample_count > SDL_GPU_SAMPLECOUNT_1);
    MTLTextureType expectedType = SDLToMetal_TextureType(createinfo->type, isMSAA);
    if (externalTexture.textureType != expectedType) {
        SET_STRING_ERROR_AND_RETURN("Imported MTLTexture textureType does not match createinfo->type and sample_count", NULL);
    }

    NSUInteger expectedSamples = SDLToMetal_SampleCount[createinfo->sample_count];
    if (externalTexture.sampleCount != expectedSamples) {
        SET_STRING_ERROR_AND_RETURN("Imported MTLTexture sampleCount does not match createinfo->sample_count", NULL);
    }

    if (externalTexture.width != createinfo->width ||
        externalTexture.height != createinfo->height ||
        externalTexture.mipmapLevelCount != createinfo->num_levels) {
        SET_STRING_ERROR_AND_RETURN("Imported MTLTexture dimensions or mipmapLevelCount do not match createinfo", NULL);
    }

    bool layersMatch = false;
    switch (createinfo->type) {
    case SDL_GPU_TEXTURETYPE_2D:
        layersMatch = (createinfo->layer_count_or_depth == 1);
        break;
    case SDL_GPU_TEXTURETYPE_2D_ARRAY:
        layersMatch = (externalTexture.arrayLength == createinfo->layer_count_or_depth);
        break;
    case SDL_GPU_TEXTURETYPE_3D:
        layersMatch = (externalTexture.depth == createinfo->layer_count_or_depth);
        break;
    case SDL_GPU_TEXTURETYPE_CUBE:
        layersMatch = (createinfo->layer_count_or_depth == 6);
        break;
    case SDL_GPU_TEXTURETYPE_CUBE_ARRAY:
        layersMatch = (externalTexture.arrayLength * 6 == createinfo->layer_count_or_depth);
        break;
    default:
        layersMatch = false;
        break;
    }
    if (!layersMatch) {
        SET_STRING_ERROR_AND_RETURN("Imported MTLTexture layer or depth count does not match createinfo", NULL);
    }

    if (externalTexture.usage != MTLTextureUsageUnknown) {
        if ((createinfo->usage & (SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET)) &&
            !(externalTexture.usage & MTLTextureUsageRenderTarget)) {
            SET_STRING_ERROR_AND_RETURN("Imported MTLTexture is missing MTLTextureUsageRenderTarget", NULL);
        }
        if ((createinfo->usage & (SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_GRAPHICS_STORAGE_READ | SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_READ)) &&
            !(externalTexture.usage & MTLTextureUsageShaderRead)) {
            SET_STRING_ERROR_AND_RETURN("Imported MTLTexture is missing MTLTextureUsageShaderRead", NULL);
        }
        if ((createinfo->usage & (SDL_GPU_TEXTUREUSAGE_GRAPHICS_STORAGE_WRITE |
                                  SDL_GPU_TEXTUREUSAGE_GRAPHICS_STORAGE_SIMULTANEOUS_READ_WRITE |
                                  SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE |
                                  SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_SIMULTANEOUS_READ_WRITE)) &&
            !(externalTexture.usage & MTLTextureUsageShaderWrite)) {
            SET_STRING_ERROR_AND_RETURN("Imported MTLTexture is missing MTLTextureUsageShaderWrite", NULL);
        }
    }

    MetalTexture *texture = SDL_calloc(1, sizeof(MetalTexture));
    if (texture == NULL) {
        return NULL;
    }
    texture->handle = externalTexture;
    SDL_SetAtomicInt(&texture->referenceCount, 0);

    MetalTextureContainer *container = SDL_calloc(1, sizeof(MetalTextureContainer));
    if (container == NULL) {
        texture->handle = nil;
        SDL_free(texture);
        return NULL;
    }

    container->canBeCycled = 0;
    container->header.info = *createinfo;
    container->header.info.props = SDL_CreateProperties();
    if (createinfo->props) {
        SDL_CopyProperties(createinfo->props, container->header.info.props);
    }

    container->activeTexture = texture;
    container->textureCapacity = 1;
    SDL_GPU_InitTextureBacking(&container->header, METAL_INTERNAL_UsesMemorylessStorage(texture));
    container->textures = SDL_calloc(container->textureCapacity, sizeof(MetalTexture *));
    if (container->textures == NULL) {
        SDL_DestroyProperties(container->header.info.props);
        texture->handle = nil;
        SDL_free(texture);
        SDL_free(container);
        return NULL;
    }
    container->textures[0] = texture;
    container->debugName = NULL;

    if (createinfo->props != 0 && SDL_HasProperty(createinfo->props, SDL_PROP_GPU_TEXTURE_CREATE_NAME_STRING)) {
        const char *debugName = SDL_GetStringProperty(createinfo->props, SDL_PROP_GPU_TEXTURE_CREATE_NAME_STRING, NULL);
        if (debugName != NULL) {
            container->debugName = SDL_strdup(debugName);
            texture->handle.label = @(debugName);
        }
    }

    return container;
}

static SDL_GPUTexture *METAL_CreateTexture(
    SDL_GPURenderer *driverData,
    const SDL_GPUTextureCreateInfo *createinfo)
{
    @autoreleasepool {
        MetalRenderer *renderer = (MetalRenderer *)driverData;
        MetalTextureContainer *container;
        MetalTexture *texture;

        void *externalTexturePtr = (createinfo->props != 0)
            ? SDL_GetPointerProperty(
                  createinfo->props,
                  SDL_PROP_GPU_TEXTURE_CREATE_METAL_TEXTURE_POINTER,
                  NULL)
            : NULL;
        if (externalTexturePtr != NULL) {
            id<MTLTexture> externalTexture = (__bridge id<MTLTexture>)externalTexturePtr;
            return (SDL_GPUTexture *)METAL_INTERNAL_CreateExternalTextureContainer(
                renderer,
                externalTexture,
                createinfo);
        }

        texture = METAL_INTERNAL_CreateTexture(
            renderer,
            createinfo,
            SDL_GetStringProperty(createinfo->props, SDL_PROP_GPU_TEXTURE_CREATE_NAME_STRING, NULL));

        if (texture == NULL) {
            SET_STRING_ERROR_AND_RETURN("Failed to create texture", NULL);
        }

        container = SDL_calloc(1, sizeof(MetalTextureContainer));
        container->canBeCycled = 1;

        // Copy properties so we don't lose information when the client destroys them
        container->header.info = *createinfo;
        container->header.info.props = SDL_CreateProperties();
        if (createinfo->props) {
            SDL_CopyProperties(createinfo->props, container->header.info.props);
        }

        container->activeTexture = texture;
        container->textureCapacity = 1;
        SDL_GPU_InitTextureBacking(&container->header, METAL_INTERNAL_UsesMemorylessStorage(texture));
        container->textures = SDL_calloc(
            container->textureCapacity, sizeof(MetalTexture *));
        container->textures[0] = texture;
        container->debugName = NULL;

        if (SDL_HasProperty(createinfo->props, SDL_PROP_GPU_TEXTURE_CREATE_NAME_STRING)) {
            container->debugName = SDL_strdup(SDL_GetStringProperty(createinfo->props, SDL_PROP_GPU_TEXTURE_CREATE_NAME_STRING, NULL));
        }

        return (SDL_GPUTexture *)container;
    }
}

// This function assumes that it's called from within an autorelease pool
static MetalTexture *METAL_INTERNAL_PrepareTextureForWrite(
    MetalRenderer *renderer,
    MetalTextureContainer *container,
    bool cycle)
{
    Uint32 i;

    // Cycle the active texture handle if needed
    if (cycle && container->canBeCycled) {
        for (i = 0; i < container->header.backing_count; i += 1) {
            if (SDL_GetAtomicInt(&container->textures[i]->referenceCount) == 0) {
                container->activeTexture = container->textures[i];
                return container->activeTexture;
            }
        }

        EXPAND_ARRAY_IF_NEEDED(
            container->textures,
            MetalTexture *,
            container->header.backing_count + 1,
            container->textureCapacity,
            container->textureCapacity + 1);

        MetalTexture *texture = METAL_INTERNAL_CreateTexture(
            renderer,
            &container->header.info,
            container->debugName);
        if (!texture) {
            return container->activeTexture;
        }
        container->textures[container->header.backing_count] = texture;
        SDL_GPU_AddTextureBacking(&container->header, METAL_INTERNAL_UsesMemorylessStorage(texture));
        container->activeTexture = texture;
    }

    return container->activeTexture;
}

// This function assumes that it's called from within an autorelease pool
static id<MTLTexture> METAL_INTERNAL_FetchLayeredAttachmentTexture(
    MetalRenderer *renderer,
    MetalTexture *texture,
    Uint32 baseLayer,
    Uint32 layerCount)
{
    if (baseLayer == 0) {
        return texture->handle;
    }

    SDL_LockMutex(renderer->layeredViewLock);

    for (Uint32 i = 0; i < texture->layeredViewCount; i += 1) {
        if (texture->layeredViews[i]->baseLayer == baseLayer &&
            texture->layeredViews[i]->layerCount == layerCount) {
            id<MTLTexture> cachedView = texture->layeredViews[i]->view;
            SDL_UnlockMutex(renderer->layeredViewLock);
            return cachedView;
        }
    }

    MTLTextureType viewType = texture->handle.textureType;
    if (viewType == MTLTextureTypeCube || viewType == MTLTextureTypeCubeArray) {
        viewType = MTLTextureType2DArray;
    }

    id<MTLTexture> view = [texture->handle
        newTextureViewWithPixelFormat:texture->handle.pixelFormat
                          textureType:viewType
                               levels:NSMakeRange(0, texture->handle.mipmapLevelCount)
                               slices:NSMakeRange(baseLayer, layerCount)];
    if (view == nil) {
        SDL_UnlockMutex(renderer->layeredViewLock);
        SDL_SetError("Failed to create layered Metal texture view (base_layer=%u, layers=%u)", baseLayer, layerCount);
        return nil;
    }

    MetalLayeredTextureView *entry = (MetalLayeredTextureView *)SDL_calloc(1, sizeof(MetalLayeredTextureView));
    if (entry == NULL) {
        view = nil;
        SDL_UnlockMutex(renderer->layeredViewLock);
        return nil;
    }
    entry->baseLayer = baseLayer;
    entry->layerCount = layerCount;
    entry->view = view;

    if (texture->layeredViewCount >= texture->layeredViewCapacity) {
        const Uint32 newCapacity = (texture->layeredViewCapacity == 0) ? 2 : (texture->layeredViewCapacity * 2);
        MetalLayeredTextureView **newViews = (MetalLayeredTextureView **)SDL_realloc(
            texture->layeredViews,
            newCapacity * sizeof(MetalLayeredTextureView *));
        if (newViews == NULL) {
            entry->view = nil;
            SDL_free(entry);
            view = nil;
            SDL_UnlockMutex(renderer->layeredViewLock);
            return nil;
        }
        texture->layeredViews = newViews;
        texture->layeredViewCapacity = newCapacity;
    }

    texture->layeredViews[texture->layeredViewCount] = entry;
    texture->layeredViewCount += 1;

    SDL_UnlockMutex(renderer->layeredViewLock);
    return view;
}

// This function assumes that it's called from within an autorelease pool
static MetalBuffer *METAL_INTERNAL_CreateBuffer(
    MetalRenderer *renderer,
    Uint32 size,
    MTLResourceOptions resourceOptions,
    const char *debugName)
{
    id<MTLBuffer> bufferHandle;
    MetalBuffer *metalBuffer;

    // Storage buffers have to be 4-aligned, so might as well align them all
    size = METAL_INTERNAL_NextHighestAlignment(size, 4);

    bufferHandle = [renderer->device newBufferWithLength:size options:resourceOptions];
    if (bufferHandle == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_GPU, "Could not create buffer");
        return NULL;
    }

    metalBuffer = SDL_calloc(1, sizeof(MetalBuffer));
    metalBuffer->handle = bufferHandle;
    SDL_SetAtomicInt(&metalBuffer->referenceCount, 0);

    if (debugName != NULL) {
        metalBuffer->handle.label = @(debugName);
    }

    return metalBuffer;
}

// This function assumes that it's called from within an autorelease pool
static MetalBufferContainer *METAL_INTERNAL_CreateBufferContainer(
    MetalRenderer *renderer,
    Uint32 size,
    SDL_GPUBufferUsageFlags usage,
    bool isPrivate,
    bool isWriteOnly,
    bool persistentMap,
    const char *debugName)
{
    MetalBufferContainer *container = SDL_calloc(1, sizeof(MetalBufferContainer));
    MTLResourceOptions resourceOptions;

    container->header.size = size;
    container->header.usage = usage;
    container->header.persistent_mapped = persistentMap;

    container->size = size;
    container->bufferCapacity = 1;
    container->bufferCount = 1;
    container->buffers = SDL_calloc(
        container->bufferCapacity, sizeof(MetalBuffer *));
    container->isPrivate = isPrivate;
    container->isWriteOnly = isWriteOnly;
    if (debugName != NULL) {
        container->debugName = SDL_strdup(debugName);
    }

    if (isPrivate) {
        resourceOptions = MTLResourceStorageModePrivate;
    } else if (persistentMap) {
        resourceOptions = MTLResourceStorageModeShared | MTLResourceCPUCacheModeWriteCombined;
    } else {
        if (isWriteOnly) {
            resourceOptions = MTLResourceCPUCacheModeWriteCombined;
        } else {
            resourceOptions = MTLResourceCPUCacheModeDefaultCache;
        }
    }

    container->buffers[0] = METAL_INTERNAL_CreateBuffer(
        renderer,
        size,
        resourceOptions,
        debugName);
    if (container->buffers[0] == NULL) {
        SDL_free(container->buffers);
        SDL_free(container->debugName);
        SDL_free(container);
        return NULL;
    }

    container->activeBuffer = container->buffers[0];

    return container;
}

static SDL_GPUBuffer *METAL_CreateBuffer(
    SDL_GPURenderer *driverData,
    SDL_GPUBufferUsageFlags usage,
    Uint32 size,
    bool persistentMap,
    const char *debugName)
{
    @autoreleasepool {
        return (SDL_GPUBuffer *)METAL_INTERNAL_CreateBufferContainer(
            (MetalRenderer *)driverData,
            size,
            usage,
            !persistentMap,
            persistentMap,
            persistentMap,
            debugName);
    }
}

static void *METAL_GetBufferMappedPointer(
    SDL_GPURenderer *driverData,
    SDL_GPUBuffer *buffer)
{
    MetalBufferContainer *container = (MetalBufferContainer *)buffer;
    (void)driverData;

    if (!container->header.persistent_mapped ||
        container->activeBuffer == NULL ||
        container->activeBuffer->handle == nil) {
        SDL_SetError("Buffer is not persistently mapped");
        return NULL;
    }

    return [container->activeBuffer->handle contents];
}

static bool METAL_FlushBufferRange(
    SDL_GPURenderer *driverData,
    SDL_GPUBuffer *buffer,
    Uint32 offset,
    Uint32 size)
{
    MetalBufferContainer *container = (MetalBufferContainer *)buffer;
    (void)driverData;
    (void)offset;
    (void)size;

    if (!container->header.persistent_mapped ||
        container->activeBuffer == NULL ||
        container->activeBuffer->handle == nil) {
        SDL_SetError("Buffer is not persistently mapped");
        return false;
    }

    // Persistent mapped buffers use MTLResourceStorageModeShared, whose CPU writes
    // before [commandBuffer commit] are automatically visible to the GPU.
    return true;
}

static SDL_GPUTransferBuffer *METAL_CreateTransferBuffer(
    SDL_GPURenderer *driverData,
    SDL_GPUTransferBufferUsage usage,
    Uint32 size,
    const char *debugName)
{
    @autoreleasepool {
        return (SDL_GPUTransferBuffer *)METAL_INTERNAL_CreateBufferContainer(
            (MetalRenderer *)driverData,
            size,
            0,
            false,
            usage == SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD,
            false,
            debugName);
    }
}

// This function assumes that it's called from within an autorelease pool
static MetalUniformBuffer *METAL_INTERNAL_CreateUniformBuffer(
    MetalRenderer *renderer,
    Uint32 size)
{
    MetalUniformBuffer *uniformBuffer;
    id<MTLBuffer> bufferHandle;

    bufferHandle = [renderer->device newBufferWithLength:size options:MTLResourceCPUCacheModeWriteCombined];
    if (bufferHandle == nil) {
        SDL_LogError(SDL_LOG_CATEGORY_GPU, "Could not create uniform buffer");
        return NULL;
    }

    uniformBuffer = SDL_calloc(1, sizeof(MetalUniformBuffer));
    uniformBuffer->handle = bufferHandle;
    uniformBuffer->writeOffset = 0;
    uniformBuffer->drawOffset = 0;

    return uniformBuffer;
}

// This function assumes that it's called from within an autorelease pool
static MetalBuffer *METAL_INTERNAL_PrepareBufferForWrite(
    MetalRenderer *renderer,
    MetalBufferContainer *container,
    bool cycle)
{
    MTLResourceOptions resourceOptions;
    Uint32 i;

    // Cycle if needed
    if (cycle && !container->header.persistent_mapped && SDL_GetAtomicInt(&container->activeBuffer->referenceCount) > 0) {
        for (i = 0; i < container->bufferCount; i += 1) {
            if (SDL_GetAtomicInt(&container->buffers[i]->referenceCount) == 0) {
                container->activeBuffer = container->buffers[i];
                return container->activeBuffer;
            }
        }

        EXPAND_ARRAY_IF_NEEDED(
            container->buffers,
            MetalBuffer *,
            container->bufferCount + 1,
            container->bufferCapacity,
            container->bufferCapacity + 1);

        if (container->isPrivate) {
            resourceOptions = MTLResourceStorageModePrivate;
        } else {
            if (container->isWriteOnly) {
                resourceOptions = MTLResourceCPUCacheModeWriteCombined;
            } else {
                resourceOptions = MTLResourceCPUCacheModeDefaultCache;
            }
        }

        container->buffers[container->bufferCount] = METAL_INTERNAL_CreateBuffer(
            renderer,
            container->size,
            resourceOptions,
            container->debugName);
        container->bufferCount += 1;

        container->activeBuffer = container->buffers[container->bufferCount - 1];
    }

    return container->activeBuffer;
}

// TransferBuffer Data

static void *METAL_MapTransferBuffer(
    SDL_GPURenderer *driverData,
    SDL_GPUTransferBuffer *transferBuffer,
    bool cycle)
{
    @autoreleasepool {
        MetalRenderer *renderer = (MetalRenderer *)driverData;
        MetalBufferContainer *container = (MetalBufferContainer *)transferBuffer;
        MetalBuffer *buffer = METAL_INTERNAL_PrepareBufferForWrite(renderer, container, cycle);
        return [buffer->handle contents];
    }
}

static void METAL_UnmapTransferBuffer(
    SDL_GPURenderer *driverData,
    SDL_GPUTransferBuffer *transferBuffer)
{
#ifdef SDL_PLATFORM_MACOS
    @autoreleasepool {
        // FIXME: Is this necessary?
        MetalBufferContainer *container = (MetalBufferContainer *)transferBuffer;
        MetalBuffer *buffer = container->activeBuffer;
        if (buffer->handle.storageMode == MTLStorageModeManaged) {
            [buffer->handle didModifyRange:NSMakeRange(0, container->size)];
        }
    }
#endif
}

// Synchronize counter samples before resolving them. The signal value does not
// matter here, the event alone prevents reordering on affected Apple drivers.
// https://dawn.googlesource.com/dawn/+/f5fcc294c56511b3052afe928f0d37d1bdc9caeb
static void METAL_INTERNAL_ResolveTimestampSynchronizationHack(MetalCommandBuffer *commandBuffer) API_AVAILABLE(macos(11.0), ios(14.0), tvos(14.0))
{
    [commandBuffer->handle encodeSignalEvent:commandBuffer->renderer->resolveTimestampHackSharedEvent value:1];
    [commandBuffer->handle encodeWaitForEvent:commandBuffer->renderer->resolveTimestampHackSharedEvent value:1];
}

static bool METAL_INTERNAL_AcquireCounterSampleBufferIndex(MetalCommandBuffer *commandBuffer)
{
    MetalRenderer *renderer = commandBuffer->renderer;

    if (commandBuffer->usedCounterSampleBufferIndicesCount == commandBuffer->usedCounterSampleBufferIndicesCapacity) {
        Uint32 capacity = commandBuffer->usedCounterSampleBufferIndicesCapacity;
        if (capacity >= MAX_TIMESTAMP_QUERIES) {
            return false;
        }
        capacity = SDL_min(MAX_TIMESTAMP_QUERIES, capacity ? capacity * 2 : 8);
        Uint32 *indices = SDL_realloc(commandBuffer->usedCounterSampleBufferIndices, capacity * sizeof(*indices));
        if (!indices) {
            return false;
        }
        commandBuffer->usedCounterSampleBufferIndices = indices;
        commandBuffer->usedCounterSampleBufferIndicesCapacity = capacity;
    }

    SDL_LockMutex(renderer->acquireCounterSampleIndexLock);

    if (renderer->availableCounterSampleIndicesCount == 0) {
        SDL_UnlockMutex(renderer->acquireCounterSampleIndexLock);
        return false;
    }

    commandBuffer->counterSampleBufferIndex = renderer->availableCounterSampleIndices[renderer->availableCounterSampleIndicesCount - 1];
    renderer->availableCounterSampleIndicesCount -= 1;
    SDL_UnlockMutex(renderer->acquireCounterSampleIndexLock);

    commandBuffer->usedCounterSampleBufferIndices[commandBuffer->usedCounterSampleBufferIndicesCount] = commandBuffer->counterSampleBufferIndex;
    commandBuffer->usedCounterSampleBufferIndicesCount += 1;

    return true;
}

// The next-pass query pool and the per-pass timestamp buffer are independent.
// Keep their sample indices separate even when both are requested by a pass.
typedef struct MetalTimestampAttachment
{
    id sampleBuffer; // id<MTLCounterSampleBuffer>
    NSUInteger startIndex;
    NSUInteger endIndex;
    bool allStages;
} MetalTimestampAttachment;

static Uint32 METAL_INTERNAL_PreparePassTimestamps(
    MetalCommandBuffer *commandBuffer,
    MetalTimestampPassType passType,
    const SDL_GPUTimestampInfo *timestampInfo,
    MetalTimestampAttachment attachments[2]) API_AVAILABLE(macos(11.0), ios(14.0), tvos(14.0))
{
    MetalRenderer *renderer = commandBuffer->renderer;
    MetalPassTimestampBinding binding;
    Uint32 count = 0;

    METAL_INTERNAL_ConsumePassTimestamps(commandBuffer, passType, &binding);
    if (binding.pool != NULL) {
        MetalTimestampAttachment *attachment = &attachments[count++];
        attachment->sampleBuffer = binding.pool->sampleBuffer;
        attachment->allStages = binding.attachAllStages;
        if (binding.attachAllStages) {
            attachment->startIndex = binding.sampleBase;
            attachment->endIndex = binding.sampleBase + (passType == METAL_TS_PASS_RENDER ? 3 : 1);
        } else {
            attachment->startIndex = (binding.legacyBegin == SDL_GPU_TIMESTAMP_DONT_SAMPLE) ? MTLCounterDontSample : binding.legacyBegin;
            attachment->endIndex = (binding.legacyEnd == SDL_GPU_TIMESTAMP_DONT_SAMPLE) ? MTLCounterDontSample : binding.legacyEnd;
        }
    }

    if (timestampInfo != NULL) {
        if (renderer->timestampCounterSampleBuffer == nil) {
            if (!renderer->timestampSupportWarned) {
                SDL_LogWarn(SDL_LOG_CATEGORY_GPU, "Metal pass timestamps are not available");
                renderer->timestampSupportWarned = true;
            }
        } else if (METAL_INTERNAL_AcquireCounterSampleBufferIndex(commandBuffer)) {
            MetalTimestampAttachment *attachment = &attachments[count++];
            attachment->sampleBuffer = renderer->timestampCounterSampleBuffer;
            attachment->startIndex = commandBuffer->counterSampleBufferIndex;
            attachment->endIndex = commandBuffer->counterSampleBufferIndex + 1;
            attachment->allStages = false;

            commandBuffer->timestampBuffer = METAL_INTERNAL_PrepareBufferForWrite(
                renderer, (MetalBufferContainer *)timestampInfo->timestamp_buffer, false);
            METAL_INTERNAL_TrackBuffer(commandBuffer, commandBuffer->timestampBuffer);
            commandBuffer->passStartTimestampOffset = timestampInfo->pass_start_timestamp_offset;
            commandBuffer->passEndTimestampOffset = timestampInfo->pass_end_timestamp_offset;
        }
    }

    return count;
}

static void METAL_INTERNAL_ResolvePassTimestamps(MetalCommandBuffer *commandBuffer)
{
    if (commandBuffer->timestampBuffer == NULL) {
        return;
    }

    if (@available(macOS 11.0, iOS 14.0, tvOS 14.0, *)) {
        METAL_INTERNAL_ResolveTimestampSynchronizationHack(commandBuffer);
        id<MTLBlitCommandEncoder> blitEncoder = [commandBuffer->handle blitCommandEncoder];
        [blitEncoder resolveCounters:commandBuffer->renderer->timestampCounterSampleBuffer
                            inRange:NSMakeRange(commandBuffer->counterSampleBufferIndex, 1)
                  destinationBuffer:commandBuffer->timestampBuffer->handle
                  destinationOffset:commandBuffer->passStartTimestampOffset];
        [blitEncoder resolveCounters:commandBuffer->renderer->timestampCounterSampleBuffer
                            inRange:NSMakeRange(commandBuffer->counterSampleBufferIndex + 1, 1)
                  destinationBuffer:commandBuffer->timestampBuffer->handle
                  destinationOffset:commandBuffer->passEndTimestampOffset];
        [blitEncoder endEncoding];
    }
    commandBuffer->timestampBuffer = NULL;
}

// Copy Pass

static void METAL_BeginCopyPass(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_GPUCopyPassInfo *copyPassInfo)
{
    @autoreleasepool {
        MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;

        if (@available(macOS 11.0, iOS 14, tvOS 14, *)) {
            MTLBlitPassDescriptor *passDescriptor = [MTLBlitPassDescriptor blitPassDescriptor];
            MetalTimestampAttachment attachments[2];
            Uint32 count = METAL_INTERNAL_PreparePassTimestamps(
                metalCommandBuffer, METAL_TS_PASS_ENCODER, copyPassInfo->timestamp_info, attachments);
            for (Uint32 i = 0; i < count; i += 1) {
                MTLBlitPassSampleBufferAttachmentDescriptor *attachment = passDescriptor.sampleBufferAttachments[i];
                attachment.sampleBuffer = attachments[i].sampleBuffer;
                attachment.startOfEncoderSampleIndex = attachments[i].startIndex;
                attachment.endOfEncoderSampleIndex = attachments[i].endIndex;
            }

            metalCommandBuffer->blitEncoder = [metalCommandBuffer->handle blitCommandEncoderWithDescriptor:passDescriptor];
        } else {
            metalCommandBuffer->blitEncoder = [metalCommandBuffer->handle blitCommandEncoder];

            if (copyPassInfo->timestamp_info != NULL) {
                SDL_LogWarn(SDL_LOG_CATEGORY_GPU, "Timestamps are not supported on older Apple devices!");
            }
        }
    }
}

static void METAL_INTERNAL_CopyBufferToBuffer(
    MetalCommandBuffer *metalCommandBuffer,
    MetalBufferContainer *sourceBufferContainer,
    Uint32 sourceOffset,
    MetalBufferContainer *destinationBufferContainer,
    Uint32 destinationOffset,
    Uint32 destinationSize,
    bool cycle)
{
    @autoreleasepool {
        MetalRenderer *renderer = metalCommandBuffer->renderer;

        MetalBuffer *metalBuffer = METAL_INTERNAL_PrepareBufferForWrite(
            renderer,
            destinationBufferContainer,
            cycle);

        [metalCommandBuffer->blitEncoder
               copyFromBuffer:sourceBufferContainer->activeBuffer->handle
                 sourceOffset:sourceOffset
                     toBuffer:metalBuffer->handle
            destinationOffset:destinationOffset
                         size:destinationSize];

        METAL_INTERNAL_TrackBuffer(metalCommandBuffer, metalBuffer);
        METAL_INTERNAL_TrackBuffer(metalCommandBuffer, sourceBufferContainer->activeBuffer);
    }
}

static void METAL_INTERNAL_CopyTextureToBuffer(
    MetalCommandBuffer *metalCommandBuffer,
    MetalTextureContainer *textureContainer,
    Uint32 mipLevel,
    Uint32 layer,
    MTLOrigin regionOrigin,
    MTLSize regionSize,
    MetalBufferContainer *bufferContainer,
    Uint32 bufferOffset,
    Uint32 pixelsPerRow,
    Uint32 rowsPerLayer,
    bool cycle)
{
    @autoreleasepool {
        MetalRenderer *renderer = metalCommandBuffer->renderer;
        MetalTexture *metalTexture = textureContainer->activeTexture;
        Uint32 bufferStride = pixelsPerRow;
        Uint32 bufferImageHeight = rowsPerLayer;
        Uint32 bytesPerRow, bytesPerDepthSlice;

        MetalBuffer *dstBuffer = METAL_INTERNAL_PrepareBufferForWrite(
            renderer,
            bufferContainer,
            cycle);

        if (bufferStride == 0 || bufferImageHeight == 0) {
            bufferStride = regionSize.width;
            bufferImageHeight = regionSize.height;
        }

        bytesPerRow = BytesPerRow(bufferStride, textureContainer->header.info.format);
        bytesPerDepthSlice = bytesPerRow * bufferImageHeight;

        [metalCommandBuffer->blitEncoder
                     copyFromTexture:metalTexture->handle
                         sourceSlice:layer
                         sourceLevel:mipLevel
                        sourceOrigin:regionOrigin
                          sourceSize:regionSize
                            toBuffer:dstBuffer->handle
                   destinationOffset:bufferOffset
              destinationBytesPerRow:bytesPerRow
            destinationBytesPerImage:bytesPerDepthSlice];

        METAL_INTERNAL_TrackTexture(metalCommandBuffer, metalTexture);
        METAL_INTERNAL_TrackBuffer(metalCommandBuffer, dstBuffer);
    }
}

static void METAL_INTERNAL_CopyBufferToTexture(
    MetalCommandBuffer *metalCommandBuffer,
    MetalBufferContainer *bufferContainer,
    Uint32 offset,
    Uint32 pixelsPerRow,
    Uint32 rowsPerLayer,
    MetalTextureContainer *textureContainer,
    Uint32 mipLevel,
    Uint32 layer,
    MTLOrigin origin,
    MTLSize size,
    bool cycle)
{
    @autoreleasepool {
        MetalRenderer *renderer = metalCommandBuffer->renderer;

        MetalTexture *metalTexture = METAL_INTERNAL_PrepareTextureForWrite(
            renderer,
            textureContainer,
            cycle);

        if (pixelsPerRow == 0) {
            pixelsPerRow = size.width;
        }

        if (rowsPerLayer == 0) {
            rowsPerLayer = size.height;
        }

        [metalCommandBuffer->blitEncoder
                 copyFromBuffer:bufferContainer->activeBuffer->handle
                   sourceOffset:offset
              sourceBytesPerRow:BytesPerRow(pixelsPerRow, textureContainer->header.info.format)
            // sourceBytesPerImage expects the stride between 2D images (slices) of a 3D texture, not the size of the entire region
            sourceBytesPerImage:SDL_CalculateGPUTextureFormatSize(textureContainer->header.info.format, pixelsPerRow, rowsPerLayer, 1)
                     sourceSize:size
                      toTexture:metalTexture->handle
               destinationSlice:layer
               destinationLevel:mipLevel
              destinationOrigin:origin];

        METAL_INTERNAL_TrackTexture(metalCommandBuffer, metalTexture);
        METAL_INTERNAL_TrackBuffer(metalCommandBuffer, bufferContainer->activeBuffer);
    }
}

static void METAL_UploadToTexture(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_GPUTextureTransferInfo *source,
    const SDL_GPUTextureRegion *destination,
    bool cycle)
{
    METAL_INTERNAL_CopyBufferToTexture(
        (MetalCommandBuffer*)commandBuffer,
        (MetalBufferContainer*)source->transfer_buffer,
        source->offset,
        source->pixels_per_row,
        source->rows_per_layer,
        (MetalTextureContainer*)destination->texture,
        destination->mip_level,
        destination->layer,
        MTLOriginMake(destination->x, destination->y, destination->z),
        MTLSizeMake(destination->w, destination->h, destination->d),
        cycle);
}

static void METAL_UploadToBuffer(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_GPUTransferBufferLocation *source,
    const SDL_GPUBufferRegion *destination,
    bool cycle)
{
    METAL_INTERNAL_CopyBufferToBuffer(
        (MetalCommandBuffer*)commandBuffer,
        (MetalBufferContainer*)source->transfer_buffer,
        source->offset,
        (MetalBufferContainer*)destination->buffer,
        destination->offset,
        destination->size,
        cycle);
}

static void METAL_CopyTextureToTexture(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_GPUTextureLocation *source,
    const SDL_GPUTextureLocation *destination,
    Uint32 w,
    Uint32 h,
    Uint32 d,
    bool cycle)
{
    @autoreleasepool {
        MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
        MetalRenderer *renderer = metalCommandBuffer->renderer;
        MetalTextureContainer *srcContainer = (MetalTextureContainer *)source->texture;
        MetalTextureContainer *dstContainer = (MetalTextureContainer *)destination->texture;

        MetalTexture *srcTexture = srcContainer->activeTexture;
        MetalTexture *dstTexture = METAL_INTERNAL_PrepareTextureForWrite(
            renderer,
            dstContainer,
            cycle);

        [metalCommandBuffer->blitEncoder
              copyFromTexture:srcTexture->handle
                  sourceSlice:source->layer
                  sourceLevel:source->mip_level
                 sourceOrigin:MTLOriginMake(source->x, source->y, source->z)
                   sourceSize:MTLSizeMake(w, h, d)
                    toTexture:dstTexture->handle
             destinationSlice:destination->layer
             destinationLevel:destination->mip_level
            destinationOrigin:MTLOriginMake(destination->x, destination->y, destination->z)];

        METAL_INTERNAL_TrackTexture(metalCommandBuffer, srcTexture);
        METAL_INTERNAL_TrackTexture(metalCommandBuffer, dstTexture);
    }
}

static void METAL_CopyTextureToBuffer(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_GPUTextureRegion *source,
    const SDL_GPUTextureCopyInfo *destination,
    bool cycle)
{
    METAL_INTERNAL_CopyTextureToBuffer(
        (MetalCommandBuffer*)commandBuffer,
        (MetalTextureContainer*)source->texture,
        source->mip_level,
        source->layer,
        MTLOriginMake(source->x, source->y, source->z),
        MTLSizeMake(source->w, source->h, source->d),
        (MetalBufferContainer*)destination->buffer,
        destination->offset,
        destination->pixels_per_row,
        destination->rows_per_layer,
        cycle);
}

static void METAL_CopyBufferToBuffer(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_GPUBufferLocation *source,
    const SDL_GPUBufferLocation *destination,
    Uint32 size,
    bool cycle)
{
    METAL_INTERNAL_CopyBufferToBuffer(
        (MetalCommandBuffer*)commandBuffer,
        (MetalBufferContainer*)source->buffer,
        source->offset,
        (MetalBufferContainer*)destination->buffer,
        destination->offset,
        size,
        cycle);
}

static void METAL_CopyBufferToTexture(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_GPUTextureCopyInfo *source,
    const SDL_GPUTextureRegion *destination,
    bool cycle)
{
    METAL_INTERNAL_CopyBufferToTexture(
        (MetalCommandBuffer*)commandBuffer,
        (MetalBufferContainer*)source->buffer,
        source->offset,
        source->pixels_per_row,
        source->rows_per_layer,
        (MetalTextureContainer*)destination->texture,
        destination->mip_level,
        destination->layer,
        MTLOriginMake(destination->x, destination->y, destination->z),
        MTLSizeMake(destination->w, destination->h, destination->d),
        cycle);
}

static void METAL_DownloadFromTexture(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_GPUTextureRegion *source,
    const SDL_GPUTextureTransferInfo *destination)
{
    METAL_INTERNAL_CopyTextureToBuffer(
        (MetalCommandBuffer*)commandBuffer,
        (MetalTextureContainer*)source->texture,
        source->mip_level,
        source->layer,
        MTLOriginMake(source->x, source->y, source->z),
        MTLSizeMake(source->w, source->h, source->d),
        (MetalBufferContainer*)destination->transfer_buffer,
        destination->offset,
        destination->pixels_per_row,
        destination->rows_per_layer,
        false);
}

static void METAL_DownloadFromBuffer(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_GPUBufferRegion *source,
    const SDL_GPUTransferBufferLocation *destination)
{
    METAL_INTERNAL_CopyBufferToBuffer(
        (MetalCommandBuffer*)commandBuffer,
        (MetalBufferContainer*)source->buffer,
        source->offset,
        (MetalBufferContainer*)destination->transfer_buffer,
        destination->offset,
        source->size,
        false);
}

static void METAL_EndCopyPass(
    SDL_GPUCommandBuffer *commandBuffer)
{
    @autoreleasepool {
        MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;

        [metalCommandBuffer->blitEncoder endEncoding];
        metalCommandBuffer->blitEncoder = nil;
        METAL_INTERNAL_ResolvePassTimestamps(metalCommandBuffer);
    }
}

static void METAL_GenerateMipmaps(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUTexture *texture)
{
    @autoreleasepool {
        MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
        MetalTextureContainer *container = (MetalTextureContainer *)texture;
        MetalTexture *metalTexture = container->activeTexture;

        METAL_BeginCopyPass(commandBuffer, &(SDL_GPUCopyPassInfo){});
        [metalCommandBuffer->blitEncoder
            generateMipmapsForTexture:metalTexture->handle];
        METAL_EndCopyPass(commandBuffer);

        METAL_INTERNAL_TrackTexture(metalCommandBuffer, metalTexture);
    }
}

// Graphics State

static id<MTLCounterSet> METAL_INTERNAL_GetCounterSets(id<MTLDevice> device, MTLCommonCounterSet commonSet) API_AVAILABLE(macos(11.0), ios(14.0), tvos(14.0)) {
    for (id<MTLCounterSet> counterSet in device.counterSets) {
        if ([counterSet.name isEqualToString:commonSet]) {
            return counterSet;
        }
    }
    return nil;
}

static bool CounterSetContainsCounter(id<MTLCounterSet> counterSet, MTLCommonCounter targetCounterName) API_AVAILABLE(macos(11.0), ios(14.0), tvos(14.0)) {
    if (!counterSet) {
        return false;
    }

    for (id<MTLCounter> counter in counterSet.counters) {
        if ([counter.name isEqualToString:targetCounterName]) {
            return true;
        }
    }

    return false;
}

static void METAL_INTERNAL_AllocateCommandBuffers(
    MetalRenderer *renderer,
    Uint32 allocateCount)
{
    MetalCommandBuffer *commandBuffer;

    renderer->availableCommandBufferCapacity += allocateCount;

    renderer->availableCommandBuffers = SDL_realloc(
        renderer->availableCommandBuffers,
        sizeof(MetalCommandBuffer *) * renderer->availableCommandBufferCapacity);

    for (Uint32 i = 0; i < allocateCount; i += 1) {
        commandBuffer = SDL_calloc(1, sizeof(MetalCommandBuffer));
        commandBuffer->renderer = renderer;

        // The native Metal command buffer is created in METAL_AcquireCommandBuffer

        commandBuffer->windowDataCapacity = 1;
        commandBuffer->windowDataCount = 0;
        commandBuffer->windowDatas = SDL_calloc(
            commandBuffer->windowDataCapacity, sizeof(MetalWindowData *));

        // Reference Counting
        commandBuffer->usedBufferCapacity = 4;
        commandBuffer->usedBufferCount = 0;
        commandBuffer->usedBuffers = SDL_calloc(
            commandBuffer->usedBufferCapacity, sizeof(MetalBuffer *));

        commandBuffer->usedTextureCapacity = 4;
        commandBuffer->usedTextureCount = 0;
        commandBuffer->usedTextures = SDL_calloc(
            commandBuffer->usedTextureCapacity, sizeof(MetalTexture *));

        renderer->availableCommandBuffers[renderer->availableCommandBufferCount] = commandBuffer;
        renderer->availableCommandBufferCount += 1;
    }
}

static MetalCommandBuffer *METAL_INTERNAL_GetInactiveCommandBufferFromPool(
    MetalRenderer *renderer)
{
    MetalCommandBuffer *commandBuffer;

    if (renderer->availableCommandBufferCount == 0) {
        METAL_INTERNAL_AllocateCommandBuffers(
            renderer,
            renderer->availableCommandBufferCapacity);
    }

    commandBuffer = renderer->availableCommandBuffers[renderer->availableCommandBufferCount - 1];
    renderer->availableCommandBufferCount -= 1;

    return commandBuffer;
}

static Uint8 METAL_INTERNAL_CreateFence(
    MetalRenderer *renderer)
{
    MetalFence *fence;

    fence = SDL_calloc(1, sizeof(MetalFence));
    SDL_SetAtomicInt(&fence->referenceCount, 0);

    // Add it to the available pool
    // FIXME: Should this be EXPAND_IF_NEEDED?
    if (renderer->availableFenceCount >= renderer->availableFenceCapacity) {
        renderer->availableFenceCapacity *= 2;

        renderer->availableFences = SDL_realloc(
            renderer->availableFences,
            sizeof(MetalFence *) * renderer->availableFenceCapacity);
    }

    renderer->availableFences[renderer->availableFenceCount] = fence;
    renderer->availableFenceCount += 1;

    return 1;
}

static bool METAL_INTERNAL_AcquireFence(
    MetalRenderer *renderer,
    MetalCommandBuffer *commandBuffer)
{
    MetalFence *fence;

    // Acquire a fence from the pool
    SDL_LockMutex(renderer->fenceLock);

    if (renderer->availableFenceCount == 0) {
        if (!METAL_INTERNAL_CreateFence(renderer)) {
            SDL_UnlockMutex(renderer->fenceLock);
            SDL_LogError(SDL_LOG_CATEGORY_GPU, "Failed to create fence!");
            return false;
        }
    }

    fence = renderer->availableFences[renderer->availableFenceCount - 1];
    renderer->availableFenceCount -= 1;

    SDL_UnlockMutex(renderer->fenceLock);

    // Associate the fence with the command buffer
    commandBuffer->fence = fence;
    fence->commandBuffer = commandBuffer->handle;
    fence->prevCommandBuffer = nil;
    fence->prevGpuEnd = 0.0;
    fence->timingEnabled = commandBuffer->timingEnabled;
    (void)SDL_AtomicIncRef(&commandBuffer->fence->referenceCount);

    return true;
}

static SDL_GPUCommandBuffer *METAL_AcquireCommandBuffer(
    SDL_GPURenderer *driverData)
{
    @autoreleasepool {
        MetalRenderer *renderer = (MetalRenderer *)driverData;
        MetalCommandBuffer *commandBuffer;

        SDL_LockMutex(renderer->acquireCommandBufferLock);

        commandBuffer = METAL_INTERNAL_GetInactiveCommandBufferFromPool(renderer);
        commandBuffer->handle = [renderer->queue commandBuffer];
        commandBuffer->timingEnabled = false;
        commandBuffer->pendingTimestampPool = NULL;
        commandBuffer->pendingTimestampBegin = SDL_GPU_TIMESTAMP_DONT_SAMPLE;
        commandBuffer->pendingTimestampEnd = SDL_GPU_TIMESTAMP_DONT_SAMPLE;
        commandBuffer->activeTimestampGroupPool = NULL;
        commandBuffer->activeTimestampGroupBegin = SDL_GPU_TIMESTAMP_DONT_SAMPLE;
        commandBuffer->activeTimestampGroupInteriorCount = 0;

        commandBuffer->boundRenderResourceTable = NULL;
        commandBuffer->boundComputeResourceTable = NULL;
        commandBuffer->activeRenderResourceTable = NULL;
        commandBuffer->activeComputeResourceTable = NULL;
        commandBuffer->activeRenderResourceTableStages = 0;
        commandBuffer->activeRenderResourceTableVersion = 0;
        commandBuffer->activeComputeResourceTableVersion = 0;
        commandBuffer->needBindRenderResourceTable = false;
        commandBuffer->needBindComputeResourceTable = false;
        for (Uint32 i = 0; i < MAX_COMPUTE_ACCELERATION_STRUCTURES; i += 1) {
            commandBuffer->activeComputeResidentTlas[i] = NULL;
        }

        commandBuffer->graphics_pipeline = NULL;
        commandBuffer->compute_pipeline = NULL;
        commandBuffer->activeViewportCount = 1;
        for (Uint32 i = 0; i < MAX_UNIFORM_BUFFERS_PER_STAGE; i += 1) {
            commandBuffer->vertexUniformBuffers[i] = NULL;
            commandBuffer->fragmentUniformBuffers[i] = NULL;
            commandBuffer->computeUniformBuffers[i] = NULL;
        }

        SDL_UnlockMutex(renderer->acquireCommandBufferLock);

        return (SDL_GPUCommandBuffer *)commandBuffer;
    }
}

// This function assumes that it's called from within an autorelease pool
static MetalUniformBuffer *METAL_INTERNAL_AcquireUniformBufferFromPool(
    MetalCommandBuffer *commandBuffer)
{
    MetalRenderer *renderer = commandBuffer->renderer;
    MetalUniformBuffer *uniformBuffer;

    SDL_LockMutex(renderer->acquireUniformBufferLock);

    if (renderer->uniformBufferPoolCount > 0) {
        uniformBuffer = renderer->uniformBufferPool[renderer->uniformBufferPoolCount - 1];
        renderer->uniformBufferPoolCount -= 1;
    } else {
        uniformBuffer = METAL_INTERNAL_CreateUniformBuffer(
            renderer,
            UNIFORM_BUFFER_SIZE);
    }

    SDL_UnlockMutex(renderer->acquireUniformBufferLock);

    METAL_INTERNAL_TrackUniformBuffer(commandBuffer, uniformBuffer);

    return uniformBuffer;
}

static void METAL_INTERNAL_ReturnUniformBufferToPool(
    MetalRenderer *renderer,
    MetalUniformBuffer *uniformBuffer)
{
    if (renderer->uniformBufferPoolCount >= renderer->uniformBufferPoolCapacity) {
        renderer->uniformBufferPoolCapacity *= 2;
        renderer->uniformBufferPool = SDL_realloc(
            renderer->uniformBufferPool,
            renderer->uniformBufferPoolCapacity * sizeof(MetalUniformBuffer *));
    }

    renderer->uniformBufferPool[renderer->uniformBufferPoolCount] = uniformBuffer;
    renderer->uniformBufferPoolCount += 1;

    uniformBuffer->writeOffset = 0;
    uniformBuffer->drawOffset = 0;
}

static Uint32 METAL_INTERNAL_MaxViewports(id<MTLDevice> device)
{
#ifdef SDL_PLATFORM_VISIONOS
    (void)device;
    return MAX_VIEWPORT_COUNT;
#elif defined(SDL_PLATFORM_MACOS)
    if (@available(macOS 10.15, *)) {
        return ([device supportsFamily:MTLGPUFamilyApple5] || [device supportsFamily:MTLGPUFamilyMac2])
            ? MAX_VIEWPORT_COUNT
            : 1;
    }
    return 1;
#else
    if (@available(iOS 13.0, tvOS 13.0, *)) {
        return [device supportsFamily:MTLGPUFamilyApple5] ? MAX_VIEWPORT_COUNT : 1;
    }
    return 1;
#endif
}

static Uint32 METAL_INTERNAL_MaxMultiviewViews(id<MTLDevice> device)
{
    Uint32 maxViews = 0;
    if (@available(macOS 10.15.4, iOS 13.0, tvOS 16.0, *)) {
        for (Uint32 count = 2; count <= MAX_VIEWPORT_COUNT; count += 1) {
            if ([device supportsVertexAmplificationCount:count]) {
                maxViews = count;
            } else {
                break;
            }
        }
    }
    return maxViews;
}

static bool METAL_INTERNAL_SupportsMultisampleArray(id<MTLDevice> device)
{
#ifdef SDL_PLATFORM_VISIONOS
    (void)device;
    return true;
#elif defined(SDL_PLATFORM_MACOS)
    if (@available(macOS 10.15, *)) {
        return [device supportsFamily:MTLGPUFamilyApple4] || [device supportsFamily:MTLGPUFamilyMac2];
    }
    if (@available(macOS 10.14, *)) {
        return [device supportsFeatureSet:MTLFeatureSet_macOS_GPUFamily2_v1];
    }
    return false;
#else
    if (@available(iOS 14.0, tvOS 16.0, *)) {
        return [device supportsFamily:MTLGPUFamilyApple4];
    }
    return false;
#endif
}

static void METAL_INTERNAL_SetViewports(
    MetalCommandBuffer *metalCommandBuffer,
    const SDL_GPUViewport *viewports,
    Uint32 numViewports)
{
    MetalRenderer *renderer = metalCommandBuffer->renderer;
    MTLViewport metalViewports[MAX_VIEWPORT_COUNT];
    const Uint32 maxViewports = SDL_min(renderer->maxViewports, (Uint32)MAX_VIEWPORT_COUNT);
    const Uint32 providedCount = SDL_min(numViewports, maxViewports);
    const Uint32 targetCount = SDL_min(SDL_max(providedCount, metalCommandBuffer->activeViewportCount), maxViewports);

    for (Uint32 i = 0; i < targetCount; i += 1) {
        const SDL_GPUViewport *src = &viewports[(i < providedCount) ? i : (providedCount - 1)];
        metalViewports[i].originX = src->x;
        metalViewports[i].originY = src->y;
        metalViewports[i].width = src->w;
        metalViewports[i].height = src->h;
        metalViewports[i].znear = src->min_depth;
        metalViewports[i].zfar = src->max_depth;
    }

    if (targetCount > 1) {
        if (@available(macOS 10.13, iOS 12.0, tvOS 12.0, *)) {
            [metalCommandBuffer->renderEncoder setViewports:metalViewports count:targetCount];
        } else {
            [metalCommandBuffer->renderEncoder setViewport:metalViewports[0]];
        }
    } else {
        [metalCommandBuffer->renderEncoder setViewport:metalViewports[0]];
    }
}

static void METAL_SetViewport(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_GPUViewport *viewport)
{
    @autoreleasepool {
        METAL_INTERNAL_SetViewports((MetalCommandBuffer *)commandBuffer, viewport, 1);
    }
}

static void METAL_SetViewports(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_GPUViewport *viewports,
    Uint32 numViewports)
{
    @autoreleasepool {
        METAL_INTERNAL_SetViewports((MetalCommandBuffer *)commandBuffer, viewports, numViewports);
    }
}

static void METAL_INTERNAL_SetScissors(
    MetalCommandBuffer *metalCommandBuffer,
    const SDL_Rect *scissors,
    Uint32 numScissors)
{
    MetalRenderer *renderer = metalCommandBuffer->renderer;
    MTLScissorRect metalScissors[MAX_VIEWPORT_COUNT];
    const Uint32 maxViewports = SDL_min(renderer->maxViewports, (Uint32)MAX_VIEWPORT_COUNT);
    const Uint32 providedCount = SDL_min(numScissors, maxViewports);
    const Uint32 targetCount = SDL_min(SDL_max(providedCount, metalCommandBuffer->activeViewportCount), maxViewports);

    for (Uint32 i = 0; i < targetCount; i += 1) {
        const SDL_Rect *src = &scissors[(i < providedCount) ? i : (providedCount - 1)];
        metalScissors[i].x = src->x;
        metalScissors[i].y = src->y;
        metalScissors[i].width = src->w;
        metalScissors[i].height = src->h;
    }

    if (targetCount > 1) {
        if (@available(macOS 10.13, iOS 12.0, tvOS 12.0, *)) {
            [metalCommandBuffer->renderEncoder setScissorRects:metalScissors count:targetCount];
        } else {
            [metalCommandBuffer->renderEncoder setScissorRect:metalScissors[0]];
        }
    } else {
        [metalCommandBuffer->renderEncoder setScissorRect:metalScissors[0]];
    }
}

static void METAL_SetScissor(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_Rect *scissor)
{
    @autoreleasepool {
        METAL_INTERNAL_SetScissors((MetalCommandBuffer *)commandBuffer, scissor, 1);
    }
}

static void METAL_SetScissors(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_Rect *scissors,
    Uint32 numScissors)
{
    @autoreleasepool {
        METAL_INTERNAL_SetScissors((MetalCommandBuffer *)commandBuffer, scissors, numScissors);
    }
}

static void METAL_SetBlendConstants(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_FColor blendConstants)
{
    @autoreleasepool {
        MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
        [metalCommandBuffer->renderEncoder setBlendColorRed:blendConstants.r
                                                      green:blendConstants.g
                                                       blue:blendConstants.b
                                                      alpha:blendConstants.a];
    }
}

static void METAL_SetStencilReference(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint8 reference)
{
    @autoreleasepool {
        MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
        [metalCommandBuffer->renderEncoder setStencilReferenceValue:reference];
    }
}

static bool METAL_BeginRenderPass(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_GPURenderPassInfo *renderPassInfo,
    const SDL_GPURenderPassCreateInfo *createinfo)
{
    @autoreleasepool {
        MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
        MetalRenderer *renderer = metalCommandBuffer->renderer;
        MTLRenderPassDescriptor *passDescriptor = [MTLRenderPassDescriptor renderPassDescriptor];
        Uint32 vpWidth = UINT_MAX;
        Uint32 vpHeight = UINT_MAX;
        SDL_GPUViewport viewport;
        SDL_Rect scissorRect;
        SDL_FColor blendConstants;
        const Uint32 viewMask = createinfo ? createinfo->view_mask : 0;
        const Uint32 requiredLayers = (viewMask != 0) ? SDL_GPU_ViewMaskRequiredLayers(viewMask) : 1;
        const bool isLayered = (requiredLayers > 1);
        MetalRasterizationRateMap *metalRrm = createinfo ? (MetalRasterizationRateMap *)createinfo->rasterization_rate_map : NULL;

        if (viewMask != 0 && (renderer->maxMultiviewViews == 0 || requiredLayers > renderer->maxMultiviewViews)) {
            SDL_SetError("Render pass view_mask requires %u views, but Metal device supports at most %u",
                         requiredLayers, renderer->maxMultiviewViews);
            return false;
        }

        if (metalRrm != NULL) {
            if (renderer->foveationCaps.method != SDL_GPU_FOVEATIONMETHOD_RASTERIZATION_RATE_MAP ||
                metalRrm->handle == nil) {
                SDL_SetError("Metal rasterization rate map is not available on this device");
                return false;
            }
            if (@available(macOS 10.15.4, iOS 13.0, tvOS 16.0, *)) {
                passDescriptor.rasterizationRateMap = (id<MTLRasterizationRateMap>)metalRrm->handle;
            } else {
                SDL_SetError("Metal rasterization rate maps are unavailable on this OS version");
                return false;
            }
        }

        if (isLayered) {
            if (@available(macOS 10.11, iOS 12.0, tvOS 14.5, *)) {
                passDescriptor.renderTargetArrayLength = requiredLayers;
            }
        }

        const SDL_GPUColorTargetInfo *colorTargetInfos = renderPassInfo->color_target_infos;
        Uint32 numColorTargets = renderPassInfo->num_color_targets;
        const SDL_GPUDepthStencilTargetInfo2 *depthStencilTargetInfo = renderPassInfo->depth_stencil_target_info;

        for (Uint32 i = 0; i < numColorTargets; i += 1) {
            MetalTextureContainer *container = (MetalTextureContainer *)colorTargetInfos[i].texture;
            MetalTexture *texture = METAL_INTERNAL_PrepareTextureForWrite(
                renderer,
                container,
                colorTargetInfos[i].cycle);
            id<MTLTexture> attachmentTexture = texture->handle;

            if (isLayered) {
                attachmentTexture = METAL_INTERNAL_FetchLayeredAttachmentTexture(
                    renderer,
                    texture,
                    colorTargetInfos[i].layer_or_depth_plane,
                    requiredLayers);
                if (attachmentTexture == nil) {
                    return false;
                }
            }

            passDescriptor.colorAttachments[i].texture = attachmentTexture;
            passDescriptor.colorAttachments[i].level = colorTargetInfos[i].mip_level;
            if (isLayered) {
                passDescriptor.colorAttachments[i].slice = 0;
            } else if (container->header.info.type == SDL_GPU_TEXTURETYPE_3D) {
                passDescriptor.colorAttachments[i].depthPlane = colorTargetInfos[i].layer_or_depth_plane;
            } else {
                passDescriptor.colorAttachments[i].slice = colorTargetInfos[i].layer_or_depth_plane;
            }
            passDescriptor.colorAttachments[i].clearColor = MTLClearColorMake(
                colorTargetInfos[i].clear_color.r,
                colorTargetInfos[i].clear_color.g,
                colorTargetInfos[i].clear_color.b,
                colorTargetInfos[i].clear_color.a);
            passDescriptor.colorAttachments[i].loadAction = SDLToMetal_LoadOp[colorTargetInfos[i].load_op];
            passDescriptor.colorAttachments[i].storeAction = SDLToMetal_StoreOp[colorTargetInfos[i].store_op];

            METAL_INTERNAL_TrackTexture(metalCommandBuffer, texture);

            if (colorTargetInfos[i].store_op == SDL_GPU_STOREOP_RESOLVE || colorTargetInfos[i].store_op == SDL_GPU_STOREOP_RESOLVE_AND_STORE) {
                MetalTextureContainer *resolveContainer = (MetalTextureContainer *)colorTargetInfos[i].resolve_texture;
                MetalTexture *resolveTexture = METAL_INTERNAL_PrepareTextureForWrite(
                    renderer,
                    resolveContainer,
                    colorTargetInfos[i].cycle_resolve_texture);
                id<MTLTexture> resolveAttachmentTexture = resolveTexture->handle;

                if (isLayered) {
                    resolveAttachmentTexture = METAL_INTERNAL_FetchLayeredAttachmentTexture(
                        renderer,
                        resolveTexture,
                        colorTargetInfos[i].resolve_layer,
                        requiredLayers);
                    if (resolveAttachmentTexture == nil) {
                        return false;
                    }
                }

                passDescriptor.colorAttachments[i].resolveTexture = resolveAttachmentTexture;
                passDescriptor.colorAttachments[i].resolveSlice = isLayered ? 0 : colorTargetInfos[i].resolve_layer;
                passDescriptor.colorAttachments[i].resolveLevel = colorTargetInfos[i].resolve_mip_level;

                METAL_INTERNAL_TrackTexture(metalCommandBuffer, resolveTexture);
            }
        }

        if (depthStencilTargetInfo != NULL) {
            MetalTextureContainer *container = (MetalTextureContainer *)depthStencilTargetInfo->texture;
            MetalTexture *texture = METAL_INTERNAL_PrepareTextureForWrite(
                renderer,
                container,
                depthStencilTargetInfo->cycle);
            id<MTLTexture> depthAttachmentTexture = texture->handle;

            if (isLayered) {
                depthAttachmentTexture = METAL_INTERNAL_FetchLayeredAttachmentTexture(
                    renderer,
                    texture,
                    depthStencilTargetInfo->layer,
                    requiredLayers);
                if (depthAttachmentTexture == nil) {
                    return false;
                }
            }

            passDescriptor.depthAttachment.texture = depthAttachmentTexture;
            passDescriptor.depthAttachment.level = depthStencilTargetInfo->mip_level;
            passDescriptor.depthAttachment.slice = isLayered ? 0 : depthStencilTargetInfo->layer;
            passDescriptor.depthAttachment.loadAction = SDLToMetal_LoadOp[depthStencilTargetInfo->load_op];
            passDescriptor.depthAttachment.storeAction = SDLToMetal_StoreOp[depthStencilTargetInfo->store_op];
            passDescriptor.depthAttachment.clearDepth = depthStencilTargetInfo->clear_depth;

            if (IsStencilFormat(container->header.info.format)) {
                passDescriptor.stencilAttachment.texture = depthAttachmentTexture;
                passDescriptor.stencilAttachment.level = depthStencilTargetInfo->mip_level;
                passDescriptor.stencilAttachment.slice = isLayered ? 0 : depthStencilTargetInfo->layer;
                passDescriptor.stencilAttachment.loadAction = SDLToMetal_LoadOp[depthStencilTargetInfo->stencil_load_op];
                passDescriptor.stencilAttachment.storeAction = SDLToMetal_StoreOp[depthStencilTargetInfo->stencil_store_op];
                passDescriptor.stencilAttachment.clearStencil = depthStencilTargetInfo->clear_stencil;
            }

            METAL_INTERNAL_TrackTexture(metalCommandBuffer, texture);
        }

        // Barriers on read-write storage resources.

        for (Uint32 i = 0; i < renderPassInfo->num_readwrite_vertex_storage_texture_bindings; i += 1) {
            MetalTextureContainer *textureContainer = (MetalTextureContainer *)renderPassInfo->readwrite_vertex_storage_texture_bindings[i].texture;
            MetalTexture *texture = METAL_INTERNAL_PrepareTextureForWrite(
                renderer,
                textureContainer,
                renderPassInfo->readwrite_vertex_storage_texture_bindings[i].cycle);

            METAL_INTERNAL_TrackTexture(metalCommandBuffer, texture);

            id<MTLTexture> textureView = [texture->handle newTextureViewWithPixelFormat:SDLToMetal_TextureFormat(textureContainer->header.info.format)
                                                                            textureType:SDLToMetal_TextureType(textureContainer->header.info.type, false)
                                                                                 levels:NSMakeRange(renderPassInfo->readwrite_vertex_storage_texture_bindings[i].mip_level, 1)
                                                                                 slices:NSMakeRange(renderPassInfo->readwrite_vertex_storage_texture_bindings[i].layer, 1)];

            metalCommandBuffer->vertexReadWriteStorageTextures[i] = textureView;
        }

        for (Uint32 i = 0; i < renderPassInfo->num_readwrite_vertex_storage_buffer_bindings; i += 1) {
            MetalBufferContainer *bufferContainer = (MetalBufferContainer*)renderPassInfo->readwrite_vertex_storage_buffer_bindings[i].buffer;

            MetalBuffer *buffer = METAL_INTERNAL_PrepareBufferForWrite(
                metalCommandBuffer->renderer,
                bufferContainer,
                renderPassInfo->readwrite_vertex_storage_buffer_bindings[i].cycle);

            METAL_INTERNAL_TrackBuffer(
                metalCommandBuffer,
                buffer);

            metalCommandBuffer->vertexReadWriteStorageBuffers[i] = buffer->handle;
        }

        for (Uint32 i = 0; i < renderPassInfo->num_readwrite_fragment_storage_texture_bindings; i += 1) {
            MetalTextureContainer *textureContainer = (MetalTextureContainer*)renderPassInfo->readwrite_fragment_storage_texture_bindings[i].texture;
            MetalTexture *texture = METAL_INTERNAL_PrepareTextureForWrite(
                renderer,
                textureContainer,
                renderPassInfo->readwrite_fragment_storage_texture_bindings[i].cycle);

            METAL_INTERNAL_TrackTexture(metalCommandBuffer, texture);

            id<MTLTexture> textureView = [texture->handle newTextureViewWithPixelFormat:SDLToMetal_TextureFormat(textureContainer->header.info.format)
                                                                            textureType:SDLToMetal_TextureType(textureContainer->header.info.type, false)
                                                                                 levels:NSMakeRange(renderPassInfo->readwrite_fragment_storage_texture_bindings[i].mip_level, 1)
                                                                                 slices:NSMakeRange(renderPassInfo->readwrite_fragment_storage_texture_bindings[i].layer, 1)];

            metalCommandBuffer->fragmentReadWriteStorageTextures[i] = textureView;
        }

        for (Uint32 i = 0; i < renderPassInfo->num_readwrite_fragment_storage_buffer_bindings; i += 1) {
            MetalBufferContainer *bufferContainer = (MetalBufferContainer*)renderPassInfo->readwrite_fragment_storage_buffer_bindings[i].buffer;

            MetalBuffer *buffer = METAL_INTERNAL_PrepareBufferForWrite(
                metalCommandBuffer->renderer,
                bufferContainer,
                renderPassInfo->readwrite_fragment_storage_buffer_bindings[i].cycle);

            METAL_INTERNAL_TrackBuffer(
                metalCommandBuffer,
                buffer);

            metalCommandBuffer->fragmentReadWriteStorageBuffers[i] = buffer->handle;
        }

        // Set up occlusion buffer

        if (renderPassInfo->occlusion_buffer != NULL) {
            MetalBuffer *visibilityBuffer = METAL_INTERNAL_PrepareBufferForWrite(
                metalCommandBuffer->renderer,
                (MetalBufferContainer*)renderPassInfo->occlusion_buffer,
                false);

            METAL_INTERNAL_TrackBuffer(metalCommandBuffer, visibilityBuffer);

            passDescriptor.visibilityResultBuffer = visibilityBuffer->handle;
        }

        if (@available(macOS 11.0, iOS 14.0, tvOS 14.0, *)) {
            MetalTimestampAttachment attachments[2];
            Uint32 count = METAL_INTERNAL_PreparePassTimestamps(
                metalCommandBuffer, METAL_TS_PASS_RENDER, renderPassInfo->timestamp_info, attachments);
            for (Uint32 i = 0; i < count; i += 1) {
                MTLRenderPassSampleBufferAttachmentDescriptor *attachment = passDescriptor.sampleBufferAttachments[i];
                attachment.sampleBuffer = attachments[i].sampleBuffer;
                attachment.startOfVertexSampleIndex = attachments[i].startIndex;
                attachment.endOfVertexSampleIndex = attachments[i].allStages ? attachments[i].startIndex + 1 : MTLCounterDontSample;
                attachment.startOfFragmentSampleIndex = attachments[i].allStages ? attachments[i].startIndex + 2 : MTLCounterDontSample;
                attachment.endOfFragmentSampleIndex = attachments[i].endIndex;
            }
        } else if (renderPassInfo->timestamp_info != NULL) {
            SDL_LogWarn(SDL_LOG_CATEGORY_GPU, "Render timestamps are not supported on older Apple devices!");
        }

        metalCommandBuffer->renderEncoder = [metalCommandBuffer->handle renderCommandEncoderWithDescriptor:passDescriptor];
        if (metalCommandBuffer->renderEncoder == nil) {
            metalCommandBuffer->timestampBuffer = NULL;
            SET_STRING_ERROR_AND_RETURN("Failed to create Metal render command encoder", false);
        }

        metalCommandBuffer->activeViewportCount =
            (viewMask != 0) ? SDL_min(requiredLayers, renderer->maxViewports) : 1;

        if (viewMask != 0) {
            if (@available(macOS 10.15.4, iOS 13.0, tvOS 16.0, *)) {
                MTLVertexAmplificationViewMapping mappings[MAX_VIEWPORT_COUNT];
                Uint32 mappingCount = 0;
                for (Uint32 bit = 0; bit < requiredLayers && mappingCount < MAX_VIEWPORT_COUNT; bit += 1) {
                    if (viewMask & (1u << bit)) {
                        mappings[mappingCount].viewportArrayIndexOffset =
                            (bit < renderer->maxViewports) ? bit : 0;
                        mappings[mappingCount].renderTargetArrayIndexOffset = bit;
                        mappingCount += 1;
                    }
                }
                if (mappingCount > 1 ||
                    (mappingCount == 1 && (mappings[0].viewportArrayIndexOffset != 0 ||
                                           mappings[0].renderTargetArrayIndexOffset != 0))) {
                    [metalCommandBuffer->renderEncoder
                        setVertexAmplificationCount:mappingCount
                                       viewMappings:mappings];
                }
            }
        }

        if (metalRrm != NULL) {
            // Metal rasterization rate map viewports and scissors operate in logical screen space.
            vpWidth = metalRrm->header.screen_width;
            vpHeight = metalRrm->header.screen_height;
        } else {
            // The viewport cannot be larger than the smallest target.
            for (Uint32 i = 0; i < numColorTargets; i += 1) {
                MetalTextureContainer *container = (MetalTextureContainer *)colorTargetInfos[i].texture;
                Uint32 w = SDL_max(1u, container->header.info.width >> colorTargetInfos[i].mip_level);
                Uint32 h = SDL_max(1u, container->header.info.height >> colorTargetInfos[i].mip_level);

                if (w < vpWidth) {
                    vpWidth = w;
                }

                if (h < vpHeight) {
                    vpHeight = h;
                }
            }

            if (depthStencilTargetInfo != NULL) {
                MetalTextureContainer *container = (MetalTextureContainer *)depthStencilTargetInfo->texture;
                Uint32 w = SDL_max(1u, container->header.info.width >> depthStencilTargetInfo->mip_level);
                Uint32 h = SDL_max(1u, container->header.info.height >> depthStencilTargetInfo->mip_level);

                if (w < vpWidth) {
                    vpWidth = w;
                }

                if (h < vpHeight) {
                    vpHeight = h;
                }
            }
        }

        // Set sensible default states
        viewport.x = 0;
        viewport.y = 0;
        viewport.w = vpWidth;
        viewport.h = vpHeight;
        viewport.min_depth = 0;
        viewport.max_depth = 1;
        METAL_INTERNAL_SetViewports(metalCommandBuffer, &viewport, 1);

        scissorRect.x = 0;
        scissorRect.y = 0;
        scissorRect.w = vpWidth;
        scissorRect.h = vpHeight;
        METAL_INTERNAL_SetScissors(metalCommandBuffer, &scissorRect, 1);

        blendConstants.r = 1.0f;
        blendConstants.g = 1.0f;
        blendConstants.b = 1.0f;
        blendConstants.a = 1.0f;
        METAL_SetBlendConstants(
            commandBuffer,
            blendConstants);

        METAL_SetStencilReference(
            commandBuffer,
            0);

        metalCommandBuffer->boundRenderResourceTable = NULL;
        metalCommandBuffer->activeRenderResourceTable = NULL;
        metalCommandBuffer->activeRenderResourceTableStages = 0;
        metalCommandBuffer->activeRenderResourceTableVersion = 0;
        metalCommandBuffer->needBindRenderResourceTable = false;

        return true;
    }
}

static void METAL_BindGraphicsPipeline(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUGraphicsPipeline *graphicsPipeline)
{
    @autoreleasepool {
        MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
        MetalGraphicsPipeline *pipeline = (MetalGraphicsPipeline *)graphicsPipeline;
        SDL_GPURasterizerState *rast = &pipeline->rasterizerState;
        Uint32 i;

        // Switching pipelines may expose vertex slots previously occupied by
        // storage buffers or the resource table, and vice versa.
        metalCommandBuffer->needVertexBufferBind = true;
        metalCommandBuffer->graphics_pipeline = pipeline;

        [metalCommandBuffer->renderEncoder setRenderPipelineState:pipeline->handle];

        // Apply rasterizer state
        [metalCommandBuffer->renderEncoder setTriangleFillMode:SDLToMetal_PolygonMode[pipeline->rasterizerState.fill_mode]];
        [metalCommandBuffer->renderEncoder setCullMode:SDLToMetal_CullMode[pipeline->rasterizerState.cull_mode]];
        [metalCommandBuffer->renderEncoder setFrontFacingWinding:SDLToMetal_FrontFace[pipeline->rasterizerState.front_face]];
#ifndef SDL_PLATFORM_VISIONOS
        [metalCommandBuffer->renderEncoder setDepthClipMode:SDLToMetal_DepthClipMode(pipeline->rasterizerState.enable_depth_clip)];
#endif
        [metalCommandBuffer->renderEncoder
            setDepthBias:((rast->enable_depth_bias) ? rast->depth_bias_constant_factor : 0)
              slopeScale:((rast->enable_depth_bias) ? rast->depth_bias_slope_factor : 0)
              clamp:((rast->enable_depth_bias) ? rast->depth_bias_clamp : 0)];

        // Apply depth-stencil state
        if (pipeline->depth_stencil_state != NULL) {
            [metalCommandBuffer->renderEncoder
                setDepthStencilState:pipeline->depth_stencil_state];
        }

        if (pipeline->header.num_vertex_readwrite_storage_textures > 0) {
            [metalCommandBuffer->renderEncoder setVertexTextures:metalCommandBuffer->vertexReadWriteStorageTextures
                                                  withRange:NSMakeRange(
                                                        pipeline->header.num_vertex_samplers +
                                                            pipeline->header.num_vertex_readonly_storage_textures,
                                                        pipeline->header.num_vertex_readwrite_storage_textures)];
        }

        NSUInteger offsets[MAX_STORAGE_WRITE_BUFFERS] = { 0 };
        if (pipeline->header.num_vertex_readwrite_storage_buffers > 0) {
            [metalCommandBuffer->renderEncoder setVertexBuffers:metalCommandBuffer->vertexReadWriteStorageBuffers
                                                   offsets:offsets
                                                 withRange:NSMakeRange(
                                                        pipeline->header.num_vertex_uniform_buffers +
                                                            pipeline->header.num_vertex_readonly_storage_buffers,
                                                        pipeline->header.num_vertex_readwrite_storage_buffers)];
        }

        if (pipeline->header.num_fragment_readwrite_storage_textures > 0) {
            [metalCommandBuffer->renderEncoder setFragmentTextures:metalCommandBuffer->fragmentReadWriteStorageTextures
                                                  withRange:NSMakeRange(
                                                        pipeline->header.num_fragment_samplers +
                                                            pipeline->header.num_fragment_readonly_storage_textures,
                                                        pipeline->header.num_fragment_readwrite_storage_textures)];
        }

        if (pipeline->header.num_fragment_readwrite_storage_buffers > 0) {
            [metalCommandBuffer->renderEncoder setFragmentBuffers:metalCommandBuffer->fragmentReadWriteStorageBuffers
                                                   offsets:offsets
                                                 withRange:NSMakeRange(
                                                        pipeline->header.num_fragment_uniform_buffers +
                                                            pipeline->header.num_fragment_readonly_storage_buffers,
                                                        pipeline->header.num_fragment_readwrite_storage_buffers)];
        }

        // Mark that bindings are needed. Bindless resource table residency persists
        // across pipeline switches on the same render encoder and is validated by
        // active table, version, and required stages in METAL_INTERNAL_BindGraphicsResources.
        metalCommandBuffer->needVertexSamplerBind = true;
        metalCommandBuffer->needVertexReadOnlyStorageTextureBind = true;
        metalCommandBuffer->needVertexReadOnlyStorageBufferBind = true;
        metalCommandBuffer->needFragmentSamplerBind = true;
        metalCommandBuffer->needFragmentReadOnlyStorageTextureBind = true;
        metalCommandBuffer->needFragmentReadOnlyStorageBufferBind = true;

        for (i = 0; i < MAX_UNIFORM_BUFFERS_PER_STAGE; i += 1) {
            metalCommandBuffer->needVertexUniformBufferBind[i] = true;
            metalCommandBuffer->needFragmentUniformBufferBind[i] = true;
        }

        for (i = 0; i < pipeline->header.num_vertex_uniform_buffers; i += 1) {
            if (metalCommandBuffer->vertexUniformBuffers[i] == NULL) {
                metalCommandBuffer->vertexUniformBuffers[i] = METAL_INTERNAL_AcquireUniformBufferFromPool(
                    metalCommandBuffer);
            }
        }

        for (i = 0; i < pipeline->header.num_fragment_uniform_buffers; i += 1) {
            if (metalCommandBuffer->fragmentUniformBuffers[i] == NULL) {
                metalCommandBuffer->fragmentUniformBuffers[i] = METAL_INTERNAL_AcquireUniformBufferFromPool(
                    metalCommandBuffer);
            }
        }
    }
}

static void METAL_BindVertexBuffers(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 firstSlot,
    const SDL_GPUBufferBinding *bindings,
    Uint32 numBindings)
{
    MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;

    for (Uint32 i = 0; i < numBindings; i += 1) {
        MetalBuffer *currentBuffer = ((MetalBufferContainer *)bindings[i].buffer)->activeBuffer;
        if (metalCommandBuffer->vertexBuffers[firstSlot + i] != currentBuffer->handle || metalCommandBuffer->vertexBufferOffsets[firstSlot + i] != bindings[i].offset) {
            metalCommandBuffer->vertexBuffers[firstSlot + i] = currentBuffer->handle;
            metalCommandBuffer->vertexBufferOffsets[firstSlot + i] = bindings[i].offset;
            metalCommandBuffer->needVertexBufferBind = true;
            METAL_INTERNAL_TrackBuffer(metalCommandBuffer, currentBuffer);
        }
    }

    metalCommandBuffer->vertexBufferCount =
        SDL_max(metalCommandBuffer->vertexBufferCount, firstSlot + numBindings);
}

static void METAL_BindIndexBuffer(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_GPUBufferBinding *binding,
    SDL_GPUIndexElementSize indexElementSize)
{
    MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
    metalCommandBuffer->indexBuffer = ((MetalBufferContainer *)binding->buffer)->activeBuffer;
    metalCommandBuffer->indexBufferOffset = binding->offset;
    metalCommandBuffer->index_element_size = indexElementSize;

    METAL_INTERNAL_TrackBuffer(metalCommandBuffer, metalCommandBuffer->indexBuffer);
}

static void METAL_BindVertexSamplers(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 firstSlot,
    const SDL_GPUTextureSamplerBinding *textureSamplerBindings,
    Uint32 numBindings)
{
    MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
    MetalTextureContainer *textureContainer;
    MetalSampler *sampler;

    for (Uint32 i = 0; i < numBindings; i += 1) {
        textureContainer = (MetalTextureContainer *)textureSamplerBindings[i].texture;
        sampler = (MetalSampler *)textureSamplerBindings[i].sampler;

        if (metalCommandBuffer->vertexSamplers[firstSlot + i] != sampler->handle) {
            metalCommandBuffer->vertexSamplers[firstSlot + i] = sampler->handle;
            metalCommandBuffer->needVertexSamplerBind  = true;
        }

        if (metalCommandBuffer->vertexTextures[firstSlot + i] != textureContainer->activeTexture->handle) {
            METAL_INTERNAL_TrackTexture(
                metalCommandBuffer,
                textureContainer->activeTexture);

            metalCommandBuffer->vertexTextures[firstSlot + i] =
                textureContainer->activeTexture->handle;

            metalCommandBuffer->needVertexSamplerBind  = true;
        }
    }
}

static void METAL_BindVertexStorageTextures(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 firstSlot,
    SDL_GPUTexture *const *storageTextures,
    Uint32 numBindings)
{
    MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
    MetalTextureContainer *textureContainer;

    for (Uint32 i = 0; i < numBindings; i += 1) {
        textureContainer = (MetalTextureContainer *)storageTextures[i];

        if (metalCommandBuffer->vertexReadOnlyStorageTextures[firstSlot + i] != textureContainer->activeTexture->handle) {
            METAL_INTERNAL_TrackTexture(
                metalCommandBuffer,
                textureContainer->activeTexture);

            metalCommandBuffer->vertexReadOnlyStorageTextures[firstSlot + i] =
                textureContainer->activeTexture->handle;

            metalCommandBuffer->needVertexReadOnlyStorageTextureBind = true;
        }
    }
}

static void METAL_BindVertexStorageBuffers(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 firstSlot,
    SDL_GPUBuffer *const *storageBuffers,
    Uint32 numBindings)
{
    MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
    MetalBufferContainer *bufferContainer;

    for (Uint32 i = 0; i < numBindings; i += 1) {
        bufferContainer = (MetalBufferContainer *)storageBuffers[i];

        if (metalCommandBuffer->vertexReadOnlyStorageBuffers[firstSlot + i] != bufferContainer->activeBuffer->handle) {
            METAL_INTERNAL_TrackBuffer(
                metalCommandBuffer,
                bufferContainer->activeBuffer);

            metalCommandBuffer->vertexReadOnlyStorageBuffers[firstSlot + i] =
                bufferContainer->activeBuffer->handle;

            metalCommandBuffer->needVertexReadOnlyStorageBufferBind = true;
        }
    }
}

static void METAL_BindFragmentSamplers(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 firstSlot,
    const SDL_GPUTextureSamplerBinding *textureSamplerBindings,
    Uint32 numBindings)
{
    MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
    MetalTextureContainer *textureContainer;
    MetalSampler *sampler;

    for (Uint32 i = 0; i < numBindings; i += 1) {
        textureContainer = (MetalTextureContainer *)textureSamplerBindings[i].texture;
        sampler = (MetalSampler *)textureSamplerBindings[i].sampler;

        if (metalCommandBuffer->fragmentSamplers[firstSlot + i] != sampler->handle) {
            metalCommandBuffer->fragmentSamplers[firstSlot + i] = sampler->handle;
            metalCommandBuffer->needFragmentSamplerBind  = true;
        }

        if (metalCommandBuffer->fragmentTextures[firstSlot + i] != textureContainer->activeTexture->handle) {
            METAL_INTERNAL_TrackTexture(
                metalCommandBuffer,
                textureContainer->activeTexture);

            metalCommandBuffer->fragmentTextures[firstSlot + i] =
                textureContainer->activeTexture->handle;

            metalCommandBuffer->needFragmentSamplerBind  = true;
        }
    }
}

static void METAL_BindFragmentStorageTextures(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 firstSlot,
    SDL_GPUTexture *const *storageTextures,
    Uint32 numBindings)
{
    MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
    MetalTextureContainer *textureContainer;

    for (Uint32 i = 0; i < numBindings; i += 1) {
        textureContainer = (MetalTextureContainer *)storageTextures[i];

        if (metalCommandBuffer->fragmentReadOnlyStorageTextures[firstSlot + i] != textureContainer->activeTexture->handle) {
            METAL_INTERNAL_TrackTexture(
                metalCommandBuffer,
                textureContainer->activeTexture);

            metalCommandBuffer->fragmentReadOnlyStorageTextures[firstSlot + i] =
                textureContainer->activeTexture->handle;

            metalCommandBuffer->needFragmentReadOnlyStorageTextureBind = true;
        }
    }
}

static void METAL_BindFragmentStorageBuffers(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 firstSlot,
    SDL_GPUBuffer *const *storageBuffers,
    Uint32 numBindings)
{
    MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
    MetalBufferContainer *bufferContainer;

    for (Uint32 i = 0; i < numBindings; i += 1) {
        bufferContainer = (MetalBufferContainer *)storageBuffers[i];

        if (metalCommandBuffer->fragmentReadOnlyStorageBuffers[firstSlot + i] != bufferContainer->activeBuffer->handle) {
            METAL_INTERNAL_TrackBuffer(
                metalCommandBuffer,
                bufferContainer->activeBuffer);

            metalCommandBuffer->fragmentReadOnlyStorageBuffers[firstSlot + i] =
                bufferContainer->activeBuffer->handle;

            metalCommandBuffer->needFragmentReadOnlyStorageBufferBind = true;
        }
    }
}

// This function assumes that it's called from within an autorelease pool
static void METAL_INTERNAL_BindGraphicsResources(
    MetalCommandBuffer *commandBuffer)
{
    MetalGraphicsPipeline *graphicsPipeline = commandBuffer->graphics_pipeline;
    NSUInteger offsets[MAX_STORAGE_BUFFERS_PER_STAGE] = { 0 };

    // Vertex Buffers
    if (commandBuffer->needVertexBufferBind) {
        id<MTLBuffer> metalBuffers[MAX_VERTEX_BUFFERS];
        NSUInteger bufferOffsets[MAX_VERTEX_BUFFERS];
        const Uint32 first = graphicsPipeline->firstVertexBufferSlot;
        const Uint32 end = SDL_min(commandBuffer->vertexBufferCount, graphicsPipeline->vertexBufferSlotLimit);
        if (first < end) {
            NSRange range = NSMakeRange(METAL_FIRST_VERTEX_BUFFER_SLOT + first, end - first);
            for (Uint32 i = first; i < end; i += 1) {
                metalBuffers[i - first] = commandBuffer->vertexBuffers[i];
                bufferOffsets[i - first] = commandBuffer->vertexBufferOffsets[i];
            }
            [commandBuffer->renderEncoder setVertexBuffers:metalBuffers offsets:bufferOffsets withRange:range];
            if (METAL_FIRST_VERTEX_BUFFER_SLOT + end > METAL_BINDLESS_STORAGE_BUFFER_SLOT) {
                commandBuffer->activeRenderResourceTableStages &= ~1u;
            }
        }
        commandBuffer->needVertexBufferBind = false;
    }

    // Vertex Samplers+Textures

    if (commandBuffer->needVertexSamplerBind) {
        if (graphicsPipeline->header.num_vertex_samplers > 0) {
            [commandBuffer->renderEncoder setVertexSamplerStates:commandBuffer->vertexSamplers
                                                       withRange:NSMakeRange(0, graphicsPipeline->header.num_vertex_samplers)];
            [commandBuffer->renderEncoder setVertexTextures:commandBuffer->vertexTextures
                                                  withRange:NSMakeRange(0, graphicsPipeline->header.num_vertex_samplers)];
        }
        commandBuffer->needVertexSamplerBind = false;
    }

    // Vertex Storage Textures

    if (commandBuffer->needVertexReadOnlyStorageTextureBind) {
        if (graphicsPipeline->header.num_vertex_readonly_storage_textures > 0) {
            [commandBuffer->renderEncoder setVertexTextures:commandBuffer->vertexReadOnlyStorageTextures
                                                  withRange:NSMakeRange(graphicsPipeline->header.num_vertex_samplers,
                                                                        graphicsPipeline->header.num_vertex_readonly_storage_textures)];
        }
        commandBuffer->needVertexReadOnlyStorageTextureBind = false;
    }

    // Vertex Storage Buffers

    if (commandBuffer->needVertexReadOnlyStorageBufferBind) {
        if (graphicsPipeline->header.num_vertex_readonly_storage_buffers > 0) {
            [commandBuffer->renderEncoder setVertexBuffers:commandBuffer->vertexReadOnlyStorageBuffers
                                                   offsets:offsets
                                                 withRange:NSMakeRange(graphicsPipeline->header.num_vertex_uniform_buffers,
                                                                       graphicsPipeline->header.num_vertex_readonly_storage_buffers)];
        }
        commandBuffer->needVertexReadOnlyStorageBufferBind = false;
    }

    // Vertex Uniform Buffers

    for (Uint32 i = 0; i < graphicsPipeline->header.num_vertex_uniform_buffers; i += 1) {
        if (commandBuffer->needVertexUniformBufferBind[i]) {
            if (graphicsPipeline->header.num_vertex_uniform_buffers > i) {
                [commandBuffer->renderEncoder
                    setVertexBuffer:commandBuffer->vertexUniformBuffers[i]->handle
                             offset:commandBuffer->vertexUniformBuffers[i]->drawOffset
                            atIndex:i];
            }
            commandBuffer->needVertexUniformBufferBind[i] = false;
        }
    }

    // Fragment Samplers+Textures

    if (commandBuffer->needFragmentSamplerBind) {
        if (graphicsPipeline->header.num_fragment_samplers > 0) {
            [commandBuffer->renderEncoder setFragmentSamplerStates:commandBuffer->fragmentSamplers
                                                         withRange:NSMakeRange(0, graphicsPipeline->header.num_fragment_samplers)];
            [commandBuffer->renderEncoder setFragmentTextures:commandBuffer->fragmentTextures
                                                    withRange:NSMakeRange(0, graphicsPipeline->header.num_fragment_samplers)];
        }
        commandBuffer->needFragmentSamplerBind = false;
    }

    // Fragment Storage Textures

    if (commandBuffer->needFragmentReadOnlyStorageTextureBind) {
        if (graphicsPipeline->header.num_fragment_readonly_storage_textures > 0) {
            [commandBuffer->renderEncoder setFragmentTextures:commandBuffer->fragmentReadOnlyStorageTextures
                                                    withRange:NSMakeRange(graphicsPipeline->header.num_fragment_samplers,
                                                                          graphicsPipeline->header.num_fragment_readonly_storage_textures)];
        }
        commandBuffer->needFragmentReadOnlyStorageTextureBind = false;
    }

    // Fragment Storage Buffers

    if (commandBuffer->needFragmentReadOnlyStorageBufferBind) {
        if (graphicsPipeline->header.num_fragment_readonly_storage_buffers > 0) {
            [commandBuffer->renderEncoder setFragmentBuffers:commandBuffer->fragmentReadOnlyStorageBuffers
                                                     offsets:offsets
                                                   withRange:NSMakeRange(graphicsPipeline->header.num_fragment_uniform_buffers,
                                                                         graphicsPipeline->header.num_fragment_readonly_storage_buffers)];
        }
        commandBuffer->needFragmentReadOnlyStorageBufferBind = false;
    }

    // Fragment Uniform Buffers

    for (Uint32 i = 0; i < graphicsPipeline->header.num_fragment_uniform_buffers; i += 1) {
        if (commandBuffer->needFragmentUniformBufferBind[i]) {
            if (graphicsPipeline->header.num_fragment_uniform_buffers > i) {
                [commandBuffer->renderEncoder
                    setFragmentBuffer:commandBuffer->fragmentUniformBuffers[i]->handle
                            offset:commandBuffer->fragmentUniformBuffers[i]->drawOffset
                            atIndex:i];
            }
            commandBuffer->needFragmentUniformBufferBind[i] = false;
        }
    }

    // Bindless Resource Table
    if (commandBuffer->boundRenderResourceTable != NULL &&
        (graphicsPipeline->usesVertexResourceTable || graphicsPipeline->usesFragmentResourceTable)) {
        MetalResourceTable *table = commandBuffer->boundRenderResourceTable;
        const Uint32 reqStages =
            (graphicsPipeline->usesVertexResourceTable ? 1u : 0u) |
            (graphicsPipeline->usesFragmentResourceTable ? 2u : 0u);
        const int currentVersion = SDL_GetAtomicInt(&table->residencyVersion);
        const bool sameTableAndVersion =
            (commandBuffer->activeRenderResourceTable == table) &&
            (commandBuffer->activeRenderResourceTableVersion == currentVersion);
        const Uint32 missingStages = sameTableAndVersion
            ? (reqStages & ~commandBuffer->activeRenderResourceTableStages)
            : reqStages;

        if (missingStages != 0) {
            SDL_LockMutex(table->lock);
            const int lockedVersion = SDL_GetAtomicInt(&table->residencyVersion);
            const bool stillSame =
                (commandBuffer->activeRenderResourceTable == table) &&
                (commandBuffer->activeRenderResourceTableVersion == lockedVersion);
            const Uint32 stagesToBind = stillSame
                ? (reqStages & ~commandBuffer->activeRenderResourceTableStages)
                : reqStages;

            METAL_INTERNAL_RebuildResourceTableResidency(table);
            if (commandBuffer->activeRenderResourceTable != table) {
                METAL_INTERNAL_TrackResourceTable(commandBuffer, table);
            }

            if (stagesToBind & 1u) {
                if (table->textureIdBuffer != nil) {
                    [commandBuffer->renderEncoder setVertexBuffer:table->textureIdBuffer offset:0 atIndex:METAL_BINDLESS_TEXTURE_BUFFER_SLOT];
                }
                if (table->samplerIdBuffer != nil) {
                    [commandBuffer->renderEncoder setVertexBuffer:table->samplerIdBuffer offset:0 atIndex:METAL_BINDLESS_SAMPLER_BUFFER_SLOT];
                }
                if (table->storageBufferAddrBuffer != nil) {
                    [commandBuffer->renderEncoder setVertexBuffer:table->storageBufferAddrBuffer offset:0 atIndex:METAL_BINDLESS_STORAGE_BUFFER_SLOT];
                }
            }
            if (stagesToBind & 2u) {
                if (table->textureIdBuffer != nil) {
                    [commandBuffer->renderEncoder setFragmentBuffer:table->textureIdBuffer offset:0 atIndex:METAL_BINDLESS_TEXTURE_BUFFER_SLOT];
                }
                if (table->samplerIdBuffer != nil) {
                    [commandBuffer->renderEncoder setFragmentBuffer:table->samplerIdBuffer offset:0 atIndex:METAL_BINDLESS_SAMPLER_BUFFER_SLOT];
                }
                if (table->storageBufferAddrBuffer != nil) {
                    [commandBuffer->renderEncoder setFragmentBuffer:table->storageBufferAddrBuffer offset:0 atIndex:METAL_BINDLESS_STORAGE_BUFFER_SLOT];
                }
            }
            if (table->residentResourceCount > 0 && stagesToBind != 0) {
                if (@available(macOS 10.15, iOS 13.0, tvOS 13.0, *)) {
                    MTLRenderStages stages = 0;
                    if (stagesToBind & 1u) {
                        stages |= MTLRenderStageVertex;
                    }
                    if (stagesToBind & 2u) {
                        stages |= MTLRenderStageFragment;
                    }
                    [commandBuffer->renderEncoder
                        useResources:table->residentResources
                               count:table->residentResourceCount
                               usage:MTLResourceUsageRead
                              stages:stages];
                }
            }
            SDL_UnlockMutex(table->lock);

            commandBuffer->activeRenderResourceTable = table;
            commandBuffer->activeRenderResourceTableVersion = lockedVersion;
            commandBuffer->activeRenderResourceTableStages = stillSame
                ? (commandBuffer->activeRenderResourceTableStages | stagesToBind)
                : stagesToBind;
        }
        commandBuffer->needBindRenderResourceTable = false;
    }
}

// This function assumes that it's called from within an autorelease pool
static void METAL_INTERNAL_BindComputeResources(
    MetalCommandBuffer *commandBuffer)
{
    MetalComputePipeline *computePipeline = commandBuffer->compute_pipeline;
    NSUInteger offsets[MAX_STORAGE_BUFFERS_PER_STAGE] = { 0 };

    if (commandBuffer->needComputeSamplerBind) {
        if (computePipeline->header.numSamplers > 0) {
            [commandBuffer->computeEncoder setTextures:commandBuffer->computeSamplerTextures
                                             withRange:NSMakeRange(0, computePipeline->header.numSamplers)];
            [commandBuffer->computeEncoder setSamplerStates:commandBuffer->computeSamplers
                                                  withRange:NSMakeRange(0, computePipeline->header.numSamplers)];
        }
        commandBuffer->needComputeSamplerBind = false;
    }

    if (commandBuffer->needComputeReadOnlyStorageTextureBind) {
        if (computePipeline->header.numReadonlyStorageTextures > 0) {
            [commandBuffer->computeEncoder setTextures:commandBuffer->computeReadOnlyTextures
                                             withRange:NSMakeRange(
                                                           computePipeline->header.numSamplers,
                                                           computePipeline->header.numReadonlyStorageTextures)];
        }
        commandBuffer->needComputeReadOnlyStorageTextureBind = false;
    }

    if (commandBuffer->needComputeReadOnlyStorageBufferBind) {
        if (computePipeline->header.numReadonlyStorageBuffers > 0) {
            [commandBuffer->computeEncoder setBuffers:commandBuffer->computeReadOnlyBuffers
                                              offsets:offsets
                                            withRange:NSMakeRange(computePipeline->header.numUniformBuffers,
                                                                  computePipeline->header.numReadonlyStorageBuffers)];
        }
        commandBuffer->needComputeReadOnlyStorageBufferBind = false;
    }

    for (Uint32 i = 0; i < MAX_UNIFORM_BUFFERS_PER_STAGE; i += 1) {
        if (commandBuffer->needComputeUniformBufferBind[i]) {
            if (computePipeline->header.numUniformBuffers > i) {
                [commandBuffer->computeEncoder
                    setBuffer:commandBuffer->computeUniformBuffers[i]->handle
                    offset:commandBuffer->computeUniformBuffers[i]->drawOffset
                    atIndex:i];
            }
        }
        commandBuffer->needComputeUniformBufferBind[i] = false;
    }

    // Bindless Resource Table
    if (commandBuffer->boundComputeResourceTable != NULL &&
        computePipeline->header.uses_resource_table) {
        MetalResourceTable *table = commandBuffer->boundComputeResourceTable;
        const int currentVersion = SDL_GetAtomicInt(&table->residencyVersion);
        if (commandBuffer->activeComputeResourceTable != table ||
            commandBuffer->activeComputeResourceTableVersion != currentVersion) {
            SDL_LockMutex(table->lock);
            const int lockedVersion = SDL_GetAtomicInt(&table->residencyVersion);
            const bool needBuffers = (commandBuffer->activeComputeResourceTable != table);
            METAL_INTERNAL_RebuildResourceTableResidency(table);
            if (needBuffers) {
                METAL_INTERNAL_TrackResourceTable(commandBuffer, table);
                if (table->textureIdBuffer != nil) {
                    [commandBuffer->computeEncoder setBuffer:table->textureIdBuffer offset:0 atIndex:METAL_BINDLESS_TEXTURE_BUFFER_SLOT];
                }
                if (table->samplerIdBuffer != nil) {
                    [commandBuffer->computeEncoder setBuffer:table->samplerIdBuffer offset:0 atIndex:METAL_BINDLESS_SAMPLER_BUFFER_SLOT];
                }
                if (table->storageBufferAddrBuffer != nil) {
                    [commandBuffer->computeEncoder setBuffer:table->storageBufferAddrBuffer offset:0 atIndex:METAL_BINDLESS_STORAGE_BUFFER_SLOT];
                }
            }
            if (table->residentResourceCount > 0) {
                if (@available(macOS 10.13, iOS 11.0, tvOS 11.0, *)) {
                    [commandBuffer->computeEncoder
                        useResources:table->residentResources
                               count:table->residentResourceCount
                               usage:MTLResourceUsageRead];
                }
            }
            SDL_UnlockMutex(table->lock);
            commandBuffer->activeComputeResourceTable = table;
            commandBuffer->activeComputeResourceTableVersion = lockedVersion;
        }
        commandBuffer->needBindComputeResourceTable = false;
    }

    // Ray Tracing Acceleration Structures
    if (commandBuffer->needComputeAccelerationStructureBind) {
        if (computePipeline->header.numAccelerationStructures > 0) {
            if (@available(macOS 12.0, iOS 15.0, tvOS 16.0, *)) {
                const NSUInteger baseSlot =
                    computePipeline->header.numUniformBuffers +
                    computePipeline->header.numReadonlyStorageBuffers +
                    computePipeline->header.numReadWriteStorageBuffers;
                for (Uint32 i = 0; i < computePipeline->header.numAccelerationStructures; i += 1) {
                    MetalAccelerationStructure *tlas = commandBuffer->computeAccelerationStructures[i];
                    if (tlas != NULL && tlas->handle != nil) {
                        [commandBuffer->computeEncoder
                            setAccelerationStructure:(id<MTLAccelerationStructure>)tlas->handle
                                       atBufferIndex:baseSlot + i];
                        if (commandBuffer->activeComputeResidentTlas[i] != tlas) {
                            if (tlas->residentBlasCount > 0 && tlas->residentBlasResources != NULL) {
                                [commandBuffer->computeEncoder
                                    useResources:tlas->residentBlasResources
                                           count:tlas->residentBlasCount
                                           usage:MTLResourceUsageRead];
                            }
                            commandBuffer->activeComputeResidentTlas[i] = tlas;
                        }
                    }
                }
            }
        }
        commandBuffer->needComputeAccelerationStructureBind = false;
    }
}

static void METAL_DrawIndexedPrimitives(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 numIndices,
    Uint32 numInstances,
    Uint32 firstIndex,
    Sint32 vertexOffset,
    Uint32 firstInstance)
{
    @autoreleasepool {
        MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
        SDL_GPUPrimitiveType primitiveType = metalCommandBuffer->graphics_pipeline->primitiveType;
        Uint32 indexSize = IndexSize(metalCommandBuffer->index_element_size);

        METAL_INTERNAL_BindGraphicsResources(metalCommandBuffer);

        [metalCommandBuffer->renderEncoder
            drawIndexedPrimitives:SDLToMetal_PrimitiveType[primitiveType]
                       indexCount:numIndices
                        indexType:SDLToMetal_IndexType[metalCommandBuffer->index_element_size]
                      indexBuffer:metalCommandBuffer->indexBuffer->handle
                indexBufferOffset:metalCommandBuffer->indexBufferOffset + (firstIndex * indexSize)
                    instanceCount:numInstances
                       baseVertex:vertexOffset
                     baseInstance:firstInstance];
    }
}

static void METAL_DrawPrimitives(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 numVertices,
    Uint32 numInstances,
    Uint32 firstVertex,
    Uint32 firstInstance)
{
    @autoreleasepool {
        MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
        SDL_GPUPrimitiveType primitiveType = metalCommandBuffer->graphics_pipeline->primitiveType;

        METAL_INTERNAL_BindGraphicsResources(metalCommandBuffer);

        [metalCommandBuffer->renderEncoder
            drawPrimitives:SDLToMetal_PrimitiveType[primitiveType]
               vertexStart:firstVertex
               vertexCount:numVertices
             instanceCount:numInstances
              baseInstance:firstInstance];
    }
}

static void METAL_DrawPrimitivesIndirect(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUBuffer *buffer,
    Uint32 offset,
    Uint32 drawCount)
{
    @autoreleasepool {
        MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
        MetalBuffer *metalBuffer = ((MetalBufferContainer *)buffer)->activeBuffer;
        SDL_GPUPrimitiveType primitiveType = metalCommandBuffer->graphics_pipeline->primitiveType;

        METAL_INTERNAL_BindGraphicsResources(metalCommandBuffer);

        /* Metal: "We have multi-draw at home!"
         * Multi-draw at home:
         */
        for (Uint32 i = 0; i < drawCount; i += 1) {
            [metalCommandBuffer->renderEncoder
                      drawPrimitives:SDLToMetal_PrimitiveType[primitiveType]
                      indirectBuffer:metalBuffer->handle
                indirectBufferOffset:offset + (sizeof(SDL_GPUIndirectDrawCommand) * i)];
        }

        METAL_INTERNAL_TrackBuffer(metalCommandBuffer, metalBuffer);
    }
}

static void METAL_DrawIndexedPrimitivesIndirect(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUBuffer *buffer,
    Uint32 offset,
    Uint32 drawCount)
{
    @autoreleasepool {
        MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
        MetalBuffer *metalBuffer = ((MetalBufferContainer *)buffer)->activeBuffer;
        SDL_GPUPrimitiveType primitiveType = metalCommandBuffer->graphics_pipeline->primitiveType;

        METAL_INTERNAL_BindGraphicsResources(metalCommandBuffer);

        for (Uint32 i = 0; i < drawCount; i += 1) {
            [metalCommandBuffer->renderEncoder
                drawIndexedPrimitives:SDLToMetal_PrimitiveType[primitiveType]
                            indexType:SDLToMetal_IndexType[metalCommandBuffer->index_element_size]
                          indexBuffer:metalCommandBuffer->indexBuffer->handle
                    indexBufferOffset:metalCommandBuffer->indexBufferOffset
                       indirectBuffer:metalBuffer->handle
                 indirectBufferOffset:offset + (sizeof(SDL_GPUIndexedIndirectDrawCommand) * i)];
        }

        METAL_INTERNAL_TrackBuffer(metalCommandBuffer, metalBuffer);
    }
}

static void METAL_DrawPrimitivesIndirectCount(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUBuffer *buffer,
    Uint32 offset,
    SDL_GPUBuffer *countBuffer,
    Uint32 countOffset,
    Uint32 maxDrawCount)
{
    (void)commandBuffer;
    (void)buffer;
    (void)offset;
    (void)countBuffer;
    (void)countOffset;
    (void)maxDrawCount;
    SDL_LogError(SDL_LOG_CATEGORY_GPU, "DrawPrimitivesIndirectCount is not supported by the Metal backend");
}

static void METAL_DrawIndexedPrimitivesIndirectCount(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUBuffer *buffer,
    Uint32 offset,
    SDL_GPUBuffer *countBuffer,
    Uint32 countOffset,
    Uint32 maxDrawCount)
{
    (void)commandBuffer;
    (void)buffer;
    (void)offset;
    (void)countBuffer;
    (void)countOffset;
    (void)maxDrawCount;
    SDL_LogError(SDL_LOG_CATEGORY_GPU, "DrawIndexedPrimitivesIndirectCount is not supported by the Metal backend");
}

static void METAL_BeginOcclusionQuery(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUOcclusionQueryType type,
    Uint32 offset)
{
    @autoreleasepool {
        MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer*)commandBuffer;

        MTLVisibilityResultMode mode = type == SDL_GPU_OCCLUSION_QUERY_BINARY ? MTLVisibilityResultModeBoolean : MTLVisibilityResultModeCounting;
        [metalCommandBuffer->renderEncoder setVisibilityResultMode:mode
                                                            offset:offset];
    }
}

static void METAL_EndOcclusionQuery(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 offset)
{
    @autoreleasepool {
        MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer*)commandBuffer;

        [metalCommandBuffer->renderEncoder setVisibilityResultMode:MTLVisibilityResultModeDisabled
                                                            offset:offset];
    }
}

static void METAL_EndRenderPass(
    SDL_GPUCommandBuffer *commandBuffer)
{
    @autoreleasepool {
        MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;

        [metalCommandBuffer->renderEncoder endEncoding];
        metalCommandBuffer->renderEncoder = nil;
        metalCommandBuffer->activeViewportCount = 1;

        for (Uint32 i = 0; i < MAX_VERTEX_BUFFERS; i += 1) {
            metalCommandBuffer->vertexBuffers[i] = nil;
            metalCommandBuffer->vertexBufferOffsets[i] = 0;
            metalCommandBuffer->vertexBufferCount = 0;
        }
        for (Uint32 i = 0; i < MAX_TEXTURE_SAMPLERS_PER_STAGE; i += 1) {
            metalCommandBuffer->vertexSamplers[i] = nil;
            metalCommandBuffer->vertexTextures[i] = nil;
            metalCommandBuffer->fragmentSamplers[i] = nil;
            metalCommandBuffer->fragmentTextures[i] = nil;
        }
        for (Uint32 i = 0; i < MAX_STORAGE_TEXTURES_PER_STAGE; i += 1) {
            metalCommandBuffer->vertexReadOnlyStorageTextures[i] = nil;
            metalCommandBuffer->fragmentReadOnlyStorageTextures[i] = nil;
        }
        for (Uint32 i = 0; i < MAX_STORAGE_WRITE_TEXTURES; i += 1) {
            metalCommandBuffer->vertexReadWriteStorageTextures[i] = nil;
            metalCommandBuffer->fragmentReadWriteStorageTextures[i] = nil;
        }
        for (Uint32 i = 0; i < MAX_STORAGE_BUFFERS_PER_STAGE; i += 1) {
            metalCommandBuffer->vertexReadOnlyStorageBuffers[i] = nil;
            metalCommandBuffer->fragmentReadOnlyStorageBuffers[i] = nil;
        }
        for (Uint32 i = 0; i < MAX_STORAGE_WRITE_BUFFERS; i += 1) {
            metalCommandBuffer->vertexReadWriteStorageBuffers[i] = nil;
            metalCommandBuffer->fragmentReadWriteStorageBuffers[i] = nil;
        }

        METAL_INTERNAL_ResolvePassTimestamps(metalCommandBuffer);
        metalCommandBuffer->boundRenderResourceTable = NULL;
        metalCommandBuffer->activeRenderResourceTable = NULL;
        metalCommandBuffer->activeRenderResourceTableStages = 0;
        metalCommandBuffer->activeRenderResourceTableVersion = 0;
        metalCommandBuffer->needBindRenderResourceTable = false;
    }
}

// This function assumes that it's called from within an autorelease pool
static void METAL_INTERNAL_PushUniformData(
    MetalCommandBuffer *metalCommandBuffer,
    SDL_GPUShaderStage shaderStage,
    Uint32 slotIndex,
    const void *data,
    Uint32 length)
{
    MetalUniformBuffer *metalUniformBuffer;
    Uint32 alignedDataLength;

    if (shaderStage == SDL_GPU_SHADERSTAGE_VERTEX) {
        if (metalCommandBuffer->vertexUniformBuffers[slotIndex] == NULL) {
            metalCommandBuffer->vertexUniformBuffers[slotIndex] = METAL_INTERNAL_AcquireUniformBufferFromPool(
                metalCommandBuffer);
        }
        metalUniformBuffer = metalCommandBuffer->vertexUniformBuffers[slotIndex];
    } else if (shaderStage == SDL_GPU_SHADERSTAGE_FRAGMENT) {
        if (metalCommandBuffer->fragmentUniformBuffers[slotIndex] == NULL) {
            metalCommandBuffer->fragmentUniformBuffers[slotIndex] = METAL_INTERNAL_AcquireUniformBufferFromPool(
                metalCommandBuffer);
        }
        metalUniformBuffer = metalCommandBuffer->fragmentUniformBuffers[slotIndex];
    } else if (shaderStage == SDL_GPU_SHADERSTAGE_COMPUTE) {
        if (metalCommandBuffer->computeUniformBuffers[slotIndex] == NULL) {
            metalCommandBuffer->computeUniformBuffers[slotIndex] = METAL_INTERNAL_AcquireUniformBufferFromPool(
                metalCommandBuffer);
        }
        metalUniformBuffer = metalCommandBuffer->computeUniformBuffers[slotIndex];
    } else {
        SDL_LogError(SDL_LOG_CATEGORY_GPU, "Unrecognized shader stage!");
        return;
    }

    alignedDataLength = METAL_INTERNAL_NextHighestAlignment(
        length,
        256);

    if (metalUniformBuffer->writeOffset + alignedDataLength >= UNIFORM_BUFFER_SIZE) {
        metalUniformBuffer = METAL_INTERNAL_AcquireUniformBufferFromPool(
            metalCommandBuffer);

        metalUniformBuffer->writeOffset = 0;
        metalUniformBuffer->drawOffset = 0;

        if (shaderStage == SDL_GPU_SHADERSTAGE_VERTEX) {
            metalCommandBuffer->vertexUniformBuffers[slotIndex] = metalUniformBuffer;
        } else if (shaderStage == SDL_GPU_SHADERSTAGE_FRAGMENT) {
            metalCommandBuffer->fragmentUniformBuffers[slotIndex] = metalUniformBuffer;
        } else if (shaderStage == SDL_GPU_SHADERSTAGE_COMPUTE) {
            metalCommandBuffer->computeUniformBuffers[slotIndex] = metalUniformBuffer;
        } else {
            SDL_LogError(SDL_LOG_CATEGORY_GPU, "Unrecognized shader stage!");
            return;
        }
    }

    metalUniformBuffer->drawOffset = metalUniformBuffer->writeOffset;

    SDL_memcpy(
        (metalUniformBuffer->handle).contents + metalUniformBuffer->writeOffset,
        data,
        length);

    metalUniformBuffer->writeOffset += alignedDataLength;

    if (shaderStage == SDL_GPU_SHADERSTAGE_VERTEX) {
        metalCommandBuffer->needVertexUniformBufferBind[slotIndex] = true;
    } else if (shaderStage == SDL_GPU_SHADERSTAGE_FRAGMENT) {
        metalCommandBuffer->needFragmentUniformBufferBind[slotIndex] = true;
    } else if (shaderStage == SDL_GPU_SHADERSTAGE_COMPUTE) {
        metalCommandBuffer->needComputeUniformBufferBind[slotIndex] = true;
    } else {
        SDL_LogError(SDL_LOG_CATEGORY_GPU, "Unrecognized shader stage!");
    }
}

static void METAL_PushVertexUniformData(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 slotIndex,
    const void *data,
    Uint32 length)
{
    @autoreleasepool {
        METAL_INTERNAL_PushUniformData(
            (MetalCommandBuffer *)commandBuffer,
            SDL_GPU_SHADERSTAGE_VERTEX,
            slotIndex,
            data,
            length);
    }
}

static void METAL_PushFragmentUniformData(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 slotIndex,
    const void *data,
    Uint32 length)
{
    @autoreleasepool {
        METAL_INTERNAL_PushUniformData(
            (MetalCommandBuffer *)commandBuffer,
            SDL_GPU_SHADERSTAGE_FRAGMENT,
            slotIndex,
            data,
            length);
    }
}

// Blit

static void METAL_Blit(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_GPUBlitInfo *info)
{
    MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
    MetalRenderer *renderer = (MetalRenderer *)metalCommandBuffer->renderer;

    SDL_GPU_BlitCommon(
        commandBuffer,
        info,
        renderer->blitLinearSampler,
        renderer->blitNearestSampler,
        renderer->blitVertexShader,
        renderer->blitFrom2DShader,
        renderer->blitFrom2DArrayShader,
        renderer->blitFrom3DShader,
        renderer->blitFromCubeShader,
        renderer->blitFromCubeArrayShader,
        &renderer->blitPipelines,
        &renderer->blitPipelineCount,
        &renderer->blitPipelineCapacity);
}

// Compute State

static void METAL_BeginComputePass(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_GPUComputePassInfo *computePassInfo)
{
    @autoreleasepool {
        MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;

        MetalTextureContainer *textureContainer;
        MetalTexture *texture;
        id<MTLTexture> textureView;
        MetalBufferContainer *bufferContainer;
        MetalBuffer *buffer;

        const SDL_GPUStorageTextureReadWriteBinding *storageTextureBindings = computePassInfo->readwrite_storage_texture_bindings;
        Uint32 numStorageTextureBindings = computePassInfo->num_readwrite_storage_texture_bindings;
        const SDL_GPUStorageBufferReadWriteBinding *storageBufferBindings = computePassInfo->readwrite_storage_buffer_bindings;
        Uint32 numStorageBufferBindings = computePassInfo->num_readwrite_storage_buffer_bindings;

        if (@available(macOS 11.0, iOS 14, tvOS 14, *)) {
            MTLComputePassDescriptor *passDescriptor = [MTLComputePassDescriptor computePassDescriptor];
            MetalTimestampAttachment attachments[2];
            Uint32 count = METAL_INTERNAL_PreparePassTimestamps(
                metalCommandBuffer, METAL_TS_PASS_ENCODER, computePassInfo->timestamp_info, attachments);
            for (Uint32 i = 0; i < count; i += 1) {
                MTLComputePassSampleBufferAttachmentDescriptor *attachment = passDescriptor.sampleBufferAttachments[i];
                attachment.sampleBuffer = attachments[i].sampleBuffer;
                attachment.startOfEncoderSampleIndex = attachments[i].startIndex;
                attachment.endOfEncoderSampleIndex = attachments[i].endIndex;
            }

            metalCommandBuffer->computeEncoder = [metalCommandBuffer->handle computeCommandEncoderWithDescriptor:passDescriptor];
        } else {
            metalCommandBuffer->computeEncoder = [metalCommandBuffer->handle computeCommandEncoder];

            if (computePassInfo->timestamp_info != NULL) {
                SDL_LogWarn(SDL_LOG_CATEGORY_GPU, "Compute timestamps are not supported on older Apple devices!");
            }
        }

        for (Uint32 i = 0; i < numStorageTextureBindings; i += 1) {
            textureContainer = (MetalTextureContainer *)storageTextureBindings[i].texture;

            texture = METAL_INTERNAL_PrepareTextureForWrite(
                metalCommandBuffer->renderer,
                textureContainer,
                storageTextureBindings[i].cycle);

            METAL_INTERNAL_TrackTexture(metalCommandBuffer, texture);

            const bool bindAllLayers = (storageTextureBindings[i].layer == SDL_GPU_STORAGE_TEXTURE_ALL_LAYERS);
            const SDL_GPUTextureType texType = textureContainer->header.info.type;
            const MTLPixelFormat targetFormat = SDLToMetal_TextureFormat(textureContainer->header.info.format);
            MTLTextureType viewType = SDLToMetal_TextureType(texType, false);
            NSRange sliceRange;
            if (bindAllLayers) {
                if (texType == SDL_GPU_TEXTURETYPE_2D_ARRAY ||
                    texType == SDL_GPU_TEXTURETYPE_CUBE ||
                    texType == SDL_GPU_TEXTURETYPE_CUBE_ARRAY) {
                    viewType = MTLTextureType2DArray;
                    sliceRange = NSMakeRange(0, textureContainer->header.info.layer_count_or_depth);
                } else {
                    sliceRange = NSMakeRange(0, 1);
                }
            } else {
                sliceRange = NSMakeRange(storageTextureBindings[i].layer, 1);
            }

            if (texture->handle.pixelFormat == targetFormat &&
                texture->handle.textureType == viewType &&
                storageTextureBindings[i].mip_level == 0 &&
                texture->handle.mipmapLevelCount == 1 &&
                sliceRange.location == 0 &&
                sliceRange.length == texture->handle.arrayLength) {
                textureView = texture->handle;
            } else {
                textureView = [texture->handle newTextureViewWithPixelFormat:targetFormat
                                                                 textureType:viewType
                                                                      levels:NSMakeRange(storageTextureBindings[i].mip_level, 1)
                                                                      slices:sliceRange];
            }

            metalCommandBuffer->computeReadWriteTextures[i] = textureView;
        }

        for (Uint32 i = 0; i < numStorageBufferBindings; i += 1) {
            bufferContainer = (MetalBufferContainer *)storageBufferBindings[i].buffer;

            buffer = METAL_INTERNAL_PrepareBufferForWrite(
                metalCommandBuffer->renderer,
                bufferContainer,
                storageBufferBindings[i].cycle);

            METAL_INTERNAL_TrackBuffer(
                metalCommandBuffer,
                buffer);

            metalCommandBuffer->computeReadWriteBuffers[i] = buffer->handle;
        }
        metalCommandBuffer->boundComputeResourceTable = NULL;
        metalCommandBuffer->activeComputeResourceTable = NULL;
        metalCommandBuffer->activeComputeResourceTableVersion = 0;
        metalCommandBuffer->needBindComputeResourceTable = false;
        for (Uint32 i = 0; i < MAX_COMPUTE_ACCELERATION_STRUCTURES; i += 1) {
            metalCommandBuffer->activeComputeResidentTlas[i] = NULL;
        }
    }
}

static void METAL_BindComputePipeline(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUComputePipeline *computePipeline)
{
    @autoreleasepool {
        MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
        MetalComputePipeline *pipeline = (MetalComputePipeline *)computePipeline;

        metalCommandBuffer->compute_pipeline = pipeline;

        [metalCommandBuffer->computeEncoder setComputePipelineState:pipeline->handle];

        for (Uint32 i = 0; i < MAX_UNIFORM_BUFFERS_PER_STAGE; i += 1) {
            metalCommandBuffer->needComputeUniformBufferBind[i] = true;
        }

        for (Uint32 i = 0; i < pipeline->header.numUniformBuffers; i += 1) {
            if (metalCommandBuffer->computeUniformBuffers[i] == NULL) {
                metalCommandBuffer->computeUniformBuffers[i] = METAL_INTERNAL_AcquireUniformBufferFromPool(
                    metalCommandBuffer);
            }
        }

        metalCommandBuffer->needComputeSamplerBind = true;
        metalCommandBuffer->needComputeReadOnlyStorageTextureBind = true;
        metalCommandBuffer->needComputeReadOnlyStorageBufferBind = true;
        metalCommandBuffer->needComputeAccelerationStructureBind = true;

        // Bind write-only resources
        if (pipeline->header.numReadWriteStorageTextures > 0) {
            [metalCommandBuffer->computeEncoder setTextures:metalCommandBuffer->computeReadWriteTextures
                                                  withRange:NSMakeRange(
                                                        pipeline->header.numSamplers +
                                                            pipeline->header.numReadonlyStorageTextures,
                                                        pipeline->header.numReadWriteStorageTextures)];
        }

        NSUInteger offsets[MAX_STORAGE_WRITE_BUFFERS] = { 0 };
        if (pipeline->header.numReadWriteStorageBuffers > 0) {
            [metalCommandBuffer->computeEncoder setBuffers:metalCommandBuffer->computeReadWriteBuffers
                                                   offsets:offsets
                                                 withRange:NSMakeRange(
                                                        pipeline->header.numUniformBuffers +
                                                            pipeline->header.numReadonlyStorageBuffers,
                                                        pipeline->header.numReadWriteStorageBuffers)];
        }
    }
}

static void METAL_BindComputeSamplers(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 firstSlot,
    const SDL_GPUTextureSamplerBinding *textureSamplerBindings,
    Uint32 numBindings)
{
    MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
    MetalTextureContainer *textureContainer;
    MetalSampler *sampler;

    for (Uint32 i = 0; i < numBindings; i += 1) {
        textureContainer = (MetalTextureContainer *)textureSamplerBindings[i].texture;
        sampler = (MetalSampler *)textureSamplerBindings[i].sampler;

        if (metalCommandBuffer->computeSamplers[firstSlot + i] != sampler->handle) {
            metalCommandBuffer->computeSamplers[firstSlot + i] = sampler->handle;
            metalCommandBuffer->needComputeSamplerBind = true;
        }

        if (metalCommandBuffer->computeSamplerTextures[firstSlot + i] != textureContainer->activeTexture->handle) {
            METAL_INTERNAL_TrackTexture(
                metalCommandBuffer,
                textureContainer->activeTexture);

            metalCommandBuffer->computeSamplerTextures[firstSlot + i] =
                textureContainer->activeTexture->handle;

            metalCommandBuffer->needComputeSamplerBind = true;
        }
    }
}

static void METAL_BindComputeStorageTextures(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 firstSlot,
    SDL_GPUTexture *const *storageTextures,
    Uint32 numBindings)
{
    MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
    MetalTextureContainer *textureContainer;

    for (Uint32 i = 0; i < numBindings; i += 1) {
        textureContainer = (MetalTextureContainer *)storageTextures[i];

        if (metalCommandBuffer->computeReadOnlyTextures[firstSlot + i] != textureContainer->activeTexture->handle) {
            METAL_INTERNAL_TrackTexture(
                metalCommandBuffer,
                textureContainer->activeTexture);

            metalCommandBuffer->computeReadOnlyTextures[firstSlot + i] =
                textureContainer->activeTexture->handle;

            metalCommandBuffer->needComputeReadOnlyStorageTextureBind = true;
        }
    }
}

static void METAL_BindComputeStorageBuffers(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 firstSlot,
    SDL_GPUBuffer *const *storageBuffers,
    Uint32 numBindings)
{
    MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
    MetalBufferContainer *bufferContainer;

    for (Uint32 i = 0; i < numBindings; i += 1) {
        bufferContainer = (MetalBufferContainer *)storageBuffers[i];

        if (metalCommandBuffer->computeReadOnlyBuffers[firstSlot + i] != bufferContainer->activeBuffer->handle) {
            METAL_INTERNAL_TrackBuffer(
                metalCommandBuffer,
                bufferContainer->activeBuffer);

            metalCommandBuffer->computeReadOnlyBuffers[firstSlot + i] =
                bufferContainer->activeBuffer->handle;

            metalCommandBuffer->needComputeReadOnlyStorageBufferBind = true;
        }
    }
}

static void METAL_PushComputeUniformData(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 slotIndex,
    const void *data,
    Uint32 length)
{
    @autoreleasepool {
        METAL_INTERNAL_PushUniformData(
            (MetalCommandBuffer *)commandBuffer,
            SDL_GPU_SHADERSTAGE_COMPUTE,
            slotIndex,
            data,
            length);
    }
}

static void METAL_DispatchCompute(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 groupcountX,
    Uint32 groupcountY,
    Uint32 groupcountZ)
{
    @autoreleasepool {
        MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
        MTLSize threadgroups = MTLSizeMake(groupcountX, groupcountY, groupcountZ);
        MTLSize threadsPerThreadgroup = MTLSizeMake(
            metalCommandBuffer->compute_pipeline->threadcountX,
            metalCommandBuffer->compute_pipeline->threadcountY,
            metalCommandBuffer->compute_pipeline->threadcountZ);

        METAL_INTERNAL_BindComputeResources(metalCommandBuffer);

        [metalCommandBuffer->computeEncoder
             dispatchThreadgroups:threadgroups
            threadsPerThreadgroup:threadsPerThreadgroup];
    }
}

static void METAL_DispatchComputeIndirect(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUBuffer *buffer,
    Uint32 offset)
{
    @autoreleasepool {
        MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
        MetalBuffer *metalBuffer = ((MetalBufferContainer *)buffer)->activeBuffer;
        MTLSize threadsPerThreadgroup = MTLSizeMake(
            metalCommandBuffer->compute_pipeline->threadcountX,
            metalCommandBuffer->compute_pipeline->threadcountY,
            metalCommandBuffer->compute_pipeline->threadcountZ);

        METAL_INTERNAL_BindComputeResources(metalCommandBuffer);

        [metalCommandBuffer->computeEncoder
            dispatchThreadgroupsWithIndirectBuffer:metalBuffer->handle
                              indirectBufferOffset:offset
                             threadsPerThreadgroup:threadsPerThreadgroup];

        METAL_INTERNAL_TrackBuffer(metalCommandBuffer, metalBuffer);
    }
}

static void METAL_EndComputePass(
    SDL_GPUCommandBuffer *commandBuffer)
{
    @autoreleasepool {
        MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;

        [metalCommandBuffer->computeEncoder endEncoding];
        metalCommandBuffer->computeEncoder = nil;

        for (Uint32 i = 0; i < MAX_TEXTURE_SAMPLERS_PER_STAGE; i += 1) {
            metalCommandBuffer->computeSamplers[i] = nil;
            metalCommandBuffer->computeSamplerTextures[i] = nil;
        }
        for (Uint32 i = 0; i < MAX_STORAGE_WRITE_TEXTURES; i += 1) {
            metalCommandBuffer->computeReadWriteTextures[i] = nil;
        }
        for (Uint32 i = 0; i < MAX_STORAGE_WRITE_BUFFERS; i += 1) {
            metalCommandBuffer->computeReadWriteBuffers[i] = nil;
        }
        for (Uint32 i = 0; i < MAX_STORAGE_TEXTURES_PER_STAGE; i += 1) {
            metalCommandBuffer->computeReadOnlyTextures[i] = nil;
        }
        for (Uint32 i = 0; i < MAX_STORAGE_BUFFERS_PER_STAGE; i += 1) {
            metalCommandBuffer->computeReadOnlyBuffers[i] = nil;
        }
        for (Uint32 i = 0; i < MAX_COMPUTE_ACCELERATION_STRUCTURES; i += 1) {
            metalCommandBuffer->computeAccelerationStructures[i] = NULL;
            metalCommandBuffer->activeComputeResidentTlas[i] = NULL;
        }
        metalCommandBuffer->needComputeAccelerationStructureBind = false;
        metalCommandBuffer->boundComputeResourceTable = NULL;
        metalCommandBuffer->activeComputeResourceTable = NULL;
        metalCommandBuffer->activeComputeResourceTableVersion = 0;
        metalCommandBuffer->needBindComputeResourceTable = false;

        METAL_INTERNAL_ResolvePassTimestamps(metalCommandBuffer);
    }
}

// Fence Cleanup

static void METAL_INTERNAL_ReleaseFenceToPool(
    MetalRenderer *renderer,
    MetalFence *fence)
{
    SDL_LockMutex(renderer->fenceLock);

    // FIXME: Should this use EXPAND_IF_NEEDED?
    if (renderer->availableFenceCount == renderer->availableFenceCapacity) {
        renderer->availableFenceCapacity *= 2;
        renderer->availableFences = SDL_realloc(
            renderer->availableFences,
            renderer->availableFenceCapacity * sizeof(MetalFence *));
    }
    renderer->availableFences[renderer->availableFenceCount] = fence;
    renderer->availableFenceCount += 1;

    SDL_UnlockMutex(renderer->fenceLock);
}

static void METAL_ReleaseFence(
    SDL_GPURenderer *driverData,
    SDL_GPUFence *fence)
{
    MetalFence *metalFence = (MetalFence *)fence;
    if (SDL_AtomicDecRef(&metalFence->referenceCount)) {
        // Nothing references the fence anymore, so the command buffer can go too.
        metalFence->commandBuffer = nil;
        metalFence->prevCommandBuffer = nil;
        metalFence->prevGpuEnd = 0.0;
        METAL_INTERNAL_ReleaseFenceToPool(
            (MetalRenderer *)driverData,
            (MetalFence *)fence);
    }
}

// Cleanup

static void METAL_INTERNAL_CleanCommandBuffer(
    MetalRenderer *renderer,
    MetalCommandBuffer *commandBuffer,
    bool cancel)
{
    Uint32 i;

    // End any active passes
    if (commandBuffer->renderEncoder) {
        [commandBuffer->renderEncoder endEncoding];
        commandBuffer->renderEncoder = nil;
    }
    if (commandBuffer->computeEncoder) {
        [commandBuffer->computeEncoder endEncoding];
        commandBuffer->computeEncoder = nil;
    }
    if (commandBuffer->blitEncoder) {
        [commandBuffer->blitEncoder endEncoding];
        commandBuffer->blitEncoder = nil;
    }

    SDL_GPU_ClearPreSubmitCallbacks((SDL_GPUCommandBuffer *)commandBuffer);

    // Uniform buffers are now available

    SDL_LockMutex(renderer->acquireUniformBufferLock);

    for (i = 0; i < commandBuffer->usedUniformBufferCount; i += 1) {
        METAL_INTERNAL_ReturnUniformBufferToPool(
            renderer,
            commandBuffer->usedUniformBuffers[i]);
    }
    commandBuffer->usedUniformBufferCount = 0;

    SDL_UnlockMutex(renderer->acquireUniformBufferLock);

    // Sample indices are now available

    SDL_LockMutex(renderer->acquireCounterSampleIndexLock);

    for (i = 0; i < commandBuffer->usedCounterSampleBufferIndicesCount; i += 1) {
        renderer->availableCounterSampleIndices[renderer->availableCounterSampleIndicesCount] = commandBuffer->usedCounterSampleBufferIndices[i];
        renderer->availableCounterSampleIndicesCount += 1;
    }
    commandBuffer->usedCounterSampleBufferIndicesCount = 0;

    SDL_UnlockMutex(renderer->acquireCounterSampleIndexLock);

    commandBuffer->timestampBuffer = NULL;

    // Reference Counting

    for (i = 0; i < commandBuffer->usedBufferCount; i += 1) {
        (void)SDL_AtomicDecRef(&commandBuffer->usedBuffers[i]->referenceCount);
    }
    commandBuffer->usedBufferCount = 0;

    for (i = 0; i < commandBuffer->usedTextureCount; i += 1) {
        (void)SDL_AtomicDecRef(&commandBuffer->usedTextures[i]->referenceCount);
    }
    commandBuffer->usedTextureCount = 0;

    for (i = 0; i < commandBuffer->usedResourceTableCount; i += 1) {
        (void)SDL_AtomicDecRef(&commandBuffer->usedResourceTables[i]->referenceCount);
    }
    commandBuffer->usedResourceTableCount = 0;
    commandBuffer->boundRenderResourceTable = NULL;
    commandBuffer->boundComputeResourceTable = NULL;
    commandBuffer->activeRenderResourceTable = NULL;
    commandBuffer->activeComputeResourceTable = NULL;
    commandBuffer->activeRenderResourceTableStages = 0;
    commandBuffer->activeRenderResourceTableVersion = 0;
    commandBuffer->activeComputeResourceTableVersion = 0;
    commandBuffer->needBindRenderResourceTable = false;
    commandBuffer->needBindComputeResourceTable = false;

    for (i = 0; i < commandBuffer->usedAccelerationStructureCount; i += 1) {
        (void)SDL_AtomicDecRef(&commandBuffer->usedAccelerationStructures[i]->referenceCount);
    }
    commandBuffer->usedAccelerationStructureCount = 0;
    for (i = 0; i < MAX_COMPUTE_ACCELERATION_STRUCTURES; i += 1) {
        commandBuffer->computeAccelerationStructures[i] = NULL;
        commandBuffer->activeComputeResidentTlas[i] = NULL;
    }
    commandBuffer->needComputeAccelerationStructureBind = false;
    commandBuffer->asEncoder = nil;

    commandBuffer->pendingTimestampPool = NULL;
    commandBuffer->pendingTimestampBegin = SDL_GPU_TIMESTAMP_DONT_SAMPLE;
    commandBuffer->pendingTimestampEnd = SDL_GPU_TIMESTAMP_DONT_SAMPLE;
    commandBuffer->activeTimestampGroupPool = NULL;
    commandBuffer->activeTimestampGroupBegin = SDL_GPU_TIMESTAMP_DONT_SAMPLE;
    commandBuffer->activeTimestampGroupInteriorCount = 0;

    METAL_INTERNAL_ReturnRTStagingBuffers(renderer, commandBuffer);

    // Reset presentation
    commandBuffer->windowDataCount = 0;
    METAL_INTERNAL_ClearExternalPresents(commandBuffer);
    if (cancel) {
        commandBuffer->handle = nil;
    }

    // Reset bindings
    for (i = 0; i < MAX_VERTEX_BUFFERS; i += 1) {
        commandBuffer->vertexBuffers[i] = nil;
        commandBuffer->vertexBufferOffsets[i] = 0;
    }
    commandBuffer->vertexBufferCount = 0;
    commandBuffer->indexBuffer = NULL;
    for (i = 0; i < MAX_TEXTURE_SAMPLERS_PER_STAGE; i += 1) {
        commandBuffer->vertexSamplers[i] = nil;
        commandBuffer->vertexTextures[i] = nil;
        commandBuffer->fragmentSamplers[i] = nil;
        commandBuffer->fragmentTextures[i] = nil;
        commandBuffer->computeSamplers[i] = nil;
        commandBuffer->computeSamplerTextures[i] = nil;
    }
    for (i = 0; i < MAX_STORAGE_TEXTURES_PER_STAGE; i += 1) {
        commandBuffer->vertexReadOnlyStorageTextures[i] = nil;
        commandBuffer->fragmentReadOnlyStorageTextures[i] = nil;
        commandBuffer->computeReadOnlyTextures[i] = nil;
    }
    for (i = 0; i < MAX_STORAGE_BUFFERS_PER_STAGE; i += 1) {
        commandBuffer->vertexReadOnlyStorageBuffers[i] = nil;
        commandBuffer->fragmentReadOnlyStorageBuffers[i] = nil;
        commandBuffer->computeReadOnlyBuffers[i] = nil;
    }
    for (i = 0; i < MAX_STORAGE_WRITE_TEXTURES; i += 1) {
        commandBuffer->vertexReadWriteStorageTextures[i] = nil;
        commandBuffer->fragmentReadWriteStorageTextures[i] = nil;
        commandBuffer->computeReadWriteTextures[i] = nil;
    }
    for (i = 0; i < MAX_STORAGE_WRITE_BUFFERS; i += 1) {
        commandBuffer->vertexReadWriteStorageBuffers[i] = nil;
        commandBuffer->fragmentReadWriteStorageBuffers[i] = nil;
        commandBuffer->computeReadWriteBuffers[i] = nil;
    }

    commandBuffer->needVertexBufferBind = false;
    commandBuffer->needVertexSamplerBind = false;
    commandBuffer->needVertexReadOnlyStorageBufferBind = false;
    commandBuffer->needVertexReadOnlyStorageTextureBind = false;
    SDL_zeroa(commandBuffer->needVertexUniformBufferBind);

    commandBuffer->needFragmentSamplerBind = false;
    commandBuffer->needFragmentReadOnlyStorageBufferBind = false;
    commandBuffer->needFragmentReadOnlyStorageTextureBind = false;
    SDL_zeroa(commandBuffer->needFragmentUniformBufferBind);

    commandBuffer->needComputeSamplerBind = false;
    commandBuffer->needComputeReadOnlyStorageBufferBind = false;
    commandBuffer->needComputeReadOnlyStorageTextureBind = false;
    SDL_zeroa(commandBuffer->needComputeUniformBufferBind);

    // Drop the command buffer's reference to the fence. A cancelled
    // command buffer never acquired one.
    if (!cancel) {
        METAL_ReleaseFence(
            (SDL_GPURenderer *)renderer,
            (SDL_GPUFence *)commandBuffer->fence);
    }

    // Return command buffer to pool
    SDL_LockMutex(renderer->acquireCommandBufferLock);
    // FIXME: Should this use EXPAND_IF_NEEDED?
    if (renderer->availableCommandBufferCount == renderer->availableCommandBufferCapacity) {
        renderer->availableCommandBufferCapacity += 1;
        renderer->availableCommandBuffers = SDL_realloc(
            renderer->availableCommandBuffers,
            renderer->availableCommandBufferCapacity * sizeof(MetalCommandBuffer *));
    }
    renderer->availableCommandBuffers[renderer->availableCommandBufferCount] = commandBuffer;
    renderer->availableCommandBufferCount += 1;
    SDL_UnlockMutex(renderer->acquireCommandBufferLock);

    // Remove this command buffer from the submitted list
    if (!cancel) {
        for (i = 0; i < renderer->submittedCommandBufferCount; i += 1) {
            if (renderer->submittedCommandBuffers[i] == commandBuffer) {
                renderer->submittedCommandBuffers[i] = renderer->submittedCommandBuffers[renderer->submittedCommandBufferCount - 1];
                renderer->submittedCommandBufferCount -= 1;
            }
        }
    }
}

// This function assumes that it's called from within an autorelease pool
static void METAL_INTERNAL_PerformPendingDestroys(
    MetalRenderer *renderer)
{
    Sint32 referenceCount = 0;
    Sint32 i;
    Uint32 j;

    SDL_LockMutex(renderer->disposeLock);

    for (i = renderer->bufferContainersToDestroyCount - 1; i >= 0; i -= 1) {
        referenceCount = 0;
        for (j = 0; j < renderer->bufferContainersToDestroy[i]->bufferCount; j += 1) {
            referenceCount += SDL_GetAtomicInt(&renderer->bufferContainersToDestroy[i]->buffers[j]->referenceCount);
        }

        if (referenceCount == 0) {
            METAL_INTERNAL_DestroyBufferContainer(
                renderer->bufferContainersToDestroy[i]);

            renderer->bufferContainersToDestroy[i] = renderer->bufferContainersToDestroy[renderer->bufferContainersToDestroyCount - 1];
            renderer->bufferContainersToDestroyCount -= 1;
        }
    }

    for (i = renderer->textureContainersToDestroyCount - 1; i >= 0; i -= 1) {
        referenceCount = 0;
        for (j = 0; j < renderer->textureContainersToDestroy[i]->header.backing_count; j += 1) {
            referenceCount += SDL_GetAtomicInt(&renderer->textureContainersToDestroy[i]->textures[j]->referenceCount);
        }

        if (referenceCount == 0) {
            METAL_INTERNAL_DestroyTextureContainer(
                renderer->textureContainersToDestroy[i]);

            renderer->textureContainersToDestroy[i] = renderer->textureContainersToDestroy[renderer->textureContainersToDestroyCount - 1];
            renderer->textureContainersToDestroyCount -= 1;
        }
    }

    for (i = renderer->resourceTablesToDestroyCount - 1; i >= 0; i -= 1) {
        if (SDL_GetAtomicInt(&renderer->resourceTablesToDestroy[i]->referenceCount) == 0) {
            METAL_INTERNAL_DestroyResourceTable(renderer->resourceTablesToDestroy[i]);
            renderer->resourceTablesToDestroy[i] = renderer->resourceTablesToDestroy[renderer->resourceTablesToDestroyCount - 1];
            renderer->resourceTablesToDestroyCount -= 1;
        }
    }

    for (i = renderer->accelerationStructuresToDestroyCount - 1; i >= 0; i -= 1) {
        if (SDL_GetAtomicInt(&renderer->accelerationStructuresToDestroy[i]->referenceCount) == 0) {
            METAL_INTERNAL_DestroyAccelerationStructure(renderer->accelerationStructuresToDestroy[i]);
            renderer->accelerationStructuresToDestroy[i] = renderer->accelerationStructuresToDestroy[renderer->accelerationStructuresToDestroyCount - 1];
            renderer->accelerationStructuresToDestroyCount -= 1;
        }
    }

    SDL_UnlockMutex(renderer->disposeLock);
}

static SDL_GPUResourceTable *METAL_CreateResourceTable(
    SDL_GPURenderer *driverData,
    const SDL_GPUResourceTableCreateInfo *createinfo)
{
    @autoreleasepool {
        MetalRenderer *renderer = (MetalRenderer *)driverData;
        if (!renderer->supportsBindless) {
            SET_STRING_ERROR_AND_RETURN("Bindless resource tables are not supported by this Metal device", NULL);
        }

        MetalResourceTable *table = (MetalResourceTable *)SDL_calloc(1, sizeof(MetalResourceTable));
        if (table == NULL) {
            return NULL;
        }
        table->header.max_textures = createinfo->max_textures;
        table->header.max_samplers = createinfo->max_samplers;
        table->header.max_storage_buffers = createinfo->max_storage_buffers;
        table->lock = SDL_CreateMutex();
        SDL_SetAtomicInt(&table->referenceCount, 0);
        SDL_SetAtomicInt(&table->residencyVersion, 0);

        const char *debugName = (renderer->debugMode && SDL_HasProperty(createinfo->props, SDL_PROP_GPU_RESOURCETABLE_CREATE_NAME_STRING))
            ? SDL_GetStringProperty(createinfo->props, SDL_PROP_GPU_RESOURCETABLE_CREATE_NAME_STRING, NULL)
            : NULL;

        if (createinfo->max_textures > 0) {
            table->textureIdBuffer = [renderer->device newBufferWithLength:(NSUInteger)createinfo->max_textures * sizeof(Uint64)
                                                                   options:MTLResourceStorageModeShared];
            if (table->textureIdBuffer == nil) {
                METAL_INTERNAL_DestroyResourceTable(table);
                SET_STRING_ERROR_AND_RETURN("Failed to allocate Metal bindless texture ID buffer", NULL);
            }
            SDL_memset(table->textureIdBuffer.contents, 0, (size_t)createinfo->max_textures * sizeof(Uint64));
            if (debugName != NULL) {
                table->textureIdBuffer.label = [NSString stringWithFormat:@"%s (textures)", debugName];
            }
            table->retainedTextures = (void **)SDL_calloc(createinfo->max_textures, sizeof(void *));
        }

        if (createinfo->max_samplers > 0) {
            table->samplerIdBuffer = [renderer->device newBufferWithLength:(NSUInteger)createinfo->max_samplers * sizeof(Uint64)
                                                                   options:MTLResourceStorageModeShared];
            if (table->samplerIdBuffer == nil) {
                METAL_INTERNAL_DestroyResourceTable(table);
                SET_STRING_ERROR_AND_RETURN("Failed to allocate Metal bindless sampler ID buffer", NULL);
            }
            SDL_memset(table->samplerIdBuffer.contents, 0, (size_t)createinfo->max_samplers * sizeof(Uint64));
            if (debugName != NULL) {
                table->samplerIdBuffer.label = [NSString stringWithFormat:@"%s (samplers)", debugName];
            }
        }

        if (createinfo->max_storage_buffers > 0) {
            table->storageBufferAddrBuffer = [renderer->device newBufferWithLength:(NSUInteger)createinfo->max_storage_buffers * sizeof(Uint64)
                                                                           options:MTLResourceStorageModeShared];
            if (table->storageBufferAddrBuffer == nil) {
                METAL_INTERNAL_DestroyResourceTable(table);
                SET_STRING_ERROR_AND_RETURN("Failed to allocate Metal bindless storage buffer address buffer", NULL);
            }
            SDL_memset(table->storageBufferAddrBuffer.contents, 0, (size_t)createinfo->max_storage_buffers * sizeof(Uint64));
            if (debugName != NULL) {
                table->storageBufferAddrBuffer.label = [NSString stringWithFormat:@"%s (buffers)", debugName];
            }
            table->retainedBuffers = (void **)SDL_calloc(createinfo->max_storage_buffers, sizeof(void *));
        }

        const Uint32 maxResident = createinfo->max_textures + createinfo->max_storage_buffers;
        if (maxResident > 0) {
            table->residentResources = (__unsafe_unretained id<MTLResource> *)SDL_calloc(maxResident, sizeof(id<MTLResource>));
        }

        return (SDL_GPUResourceTable *)table;
    }
}

static void METAL_ReleaseResourceTable(
    SDL_GPURenderer *driverData,
    SDL_GPUResourceTable *resourceTable)
{
    @autoreleasepool {
        MetalRenderer *renderer = (MetalRenderer *)driverData;
        MetalResourceTable *table = (MetalResourceTable *)resourceTable;

        SDL_LockMutex(renderer->disposeLock);
        EXPAND_ARRAY_IF_NEEDED(
            renderer->resourceTablesToDestroy,
            MetalResourceTable *,
            renderer->resourceTablesToDestroyCount + 1,
            renderer->resourceTablesToDestroyCapacity,
            renderer->resourceTablesToDestroyCapacity + 4);
        renderer->resourceTablesToDestroy[renderer->resourceTablesToDestroyCount] = table;
        renderer->resourceTablesToDestroyCount += 1;
        SDL_UnlockMutex(renderer->disposeLock);
    }
}

static bool METAL_UpdateResourceTableTextures(
    SDL_GPURenderer *driverData,
    SDL_GPUResourceTable *resourceTable,
    Uint32 firstSlot,
    SDL_GPUTexture *const *textures,
    Uint32 count)
{
    @autoreleasepool {
        MetalRenderer *renderer = (MetalRenderer *)driverData;
        MetalResourceTable *table = (MetalResourceTable *)resourceTable;
        if (@available(macOS 13.0, iOS 16.0, tvOS 16.0, *)) {
            SDL_LockMutex(table->lock);
            MTLResourceID *dst = (MTLResourceID *)table->textureIdBuffer.contents;
            Uint64 *dstRaw = (Uint64 *)table->textureIdBuffer.contents;
            bool changed = false;
            for (Uint32 i = 0; i < count; i += 1) {
                const Uint32 slot = firstSlot + i;
                id<MTLTexture> newTex = nil;
                if (textures[i] != NULL) {
                    MetalTextureContainer *container = (MetalTextureContainer *)textures[i];
                    newTex = container->activeTexture->handle;
                }
                id<MTLTexture> oldTex = (__bridge id<MTLTexture>)table->retainedTextures[slot];
                if (oldTex == newTex) {
                    continue;
                }
                if (table->retainedTextures[slot] != NULL) {
                    CFBridgingRelease(table->retainedTextures[slot]);
                    table->retainedTextures[slot] = NULL;
                }
                if (newTex != nil) {
                    table->retainedTextures[slot] = (void *)CFBridgingRetain(newTex);
                    dst[slot] = newTex.gpuResourceID;
                    if (slot + 1 > table->maxTextureSlot) {
                        table->maxTextureSlot = slot + 1;
                    }
                } else {
                    dstRaw[slot] = 0;
                }
                changed = true;
            }
            if (changed) {
                table->residencyDirty = true;
                SDL_AddAtomicInt(&table->residencyVersion, 1);
            }
            SDL_UnlockMutex(table->lock);
            return true;
        }
        SET_STRING_ERROR_AND_RETURN("Metal bindless textures require macOS 13+ / iOS 16+", false);
    }
}

static bool METAL_UpdateResourceTableSamplers(
    SDL_GPURenderer *driverData,
    SDL_GPUResourceTable *resourceTable,
    Uint32 firstSlot,
    SDL_GPUSampler *const *samplers,
    Uint32 count)
{
    @autoreleasepool {
        MetalRenderer *renderer = (MetalRenderer *)driverData;
        MetalResourceTable *table = (MetalResourceTable *)resourceTable;
        if (@available(macOS 13.0, iOS 16.0, tvOS 16.0, *)) {
            SDL_LockMutex(table->lock);
            MTLResourceID *dst = (MTLResourceID *)table->samplerIdBuffer.contents;
            Uint64 *dstRaw = (Uint64 *)table->samplerIdBuffer.contents;
            for (Uint32 i = 0; i < count; i += 1) {
                const Uint32 slot = firstSlot + i;
                if (samplers[i] != NULL) {
                    MetalSampler *sampler = (MetalSampler *)samplers[i];
                    dst[slot] = sampler->handle.gpuResourceID;
                } else {
                    dstRaw[slot] = 0;
                }
            }
            SDL_UnlockMutex(table->lock);
            return true;
        }
        SET_STRING_ERROR_AND_RETURN("Metal bindless samplers require macOS 13+ / iOS 16+", false);
    }
}

static bool METAL_UpdateResourceTableStorageBuffers(
    SDL_GPURenderer *driverData,
    SDL_GPUResourceTable *resourceTable,
    Uint32 firstSlot,
    SDL_GPUBuffer *const *buffers,
    Uint32 count)
{
    @autoreleasepool {
        MetalRenderer *renderer = (MetalRenderer *)driverData;
        MetalResourceTable *table = (MetalResourceTable *)resourceTable;
        if (@available(macOS 13.0, iOS 16.0, tvOS 16.0, *)) {
            SDL_LockMutex(table->lock);
            Uint64 *dst = (Uint64 *)table->storageBufferAddrBuffer.contents;
            bool changed = false;
            for (Uint32 i = 0; i < count; i += 1) {
                const Uint32 slot = firstSlot + i;
                id<MTLBuffer> newBuf = nil;
                if (buffers[i] != NULL) {
                    MetalBufferContainer *container = (MetalBufferContainer *)buffers[i];
                    newBuf = container->activeBuffer->handle;
                }
                id<MTLBuffer> oldBuf = (__bridge id<MTLBuffer>)table->retainedBuffers[slot];
                if (oldBuf == newBuf) {
                    continue;
                }
                if (table->retainedBuffers[slot] != NULL) {
                    CFBridgingRelease(table->retainedBuffers[slot]);
                    table->retainedBuffers[slot] = NULL;
                }
                if (newBuf != nil) {
                    table->retainedBuffers[slot] = (void *)CFBridgingRetain(newBuf);
                    dst[slot] = newBuf.gpuAddress;
                    if (slot + 1 > table->maxBufferSlot) {
                        table->maxBufferSlot = slot + 1;
                    }
                } else {
                    dst[slot] = 0;
                }
                changed = true;
            }
            if (changed) {
                table->residencyDirty = true;
                SDL_AddAtomicInt(&table->residencyVersion, 1);
            }
            SDL_UnlockMutex(table->lock);
            return true;
        }
        SET_STRING_ERROR_AND_RETURN("Metal bindless storage buffers require macOS 13+ / iOS 16+", false);
    }
}

static void METAL_BindRenderPassResourceTable(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUResourceTable *resourceTable)
{
    MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
    metalCommandBuffer->boundRenderResourceTable = (MetalResourceTable *)resourceTable;
    metalCommandBuffer->needBindRenderResourceTable = (resourceTable != NULL);
}

static void METAL_BindComputeResourceTable(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUResourceTable *resourceTable)
{
    MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
    metalCommandBuffer->boundComputeResourceTable = (MetalResourceTable *)resourceTable;
    metalCommandBuffer->needBindComputeResourceTable = (resourceTable != NULL);
}

// Ray Tracing Acceleration Structures

static MTLAccelerationStructureUsage SDLToMetal_ASBuildFlags(
    SDL_GPUAccelerationStructureBuildFlags flags) API_AVAILABLE(macos(11.0), ios(14.0), tvos(16.0))
{
    MTLAccelerationStructureUsage usage = MTLAccelerationStructureUsageNone;
    if (flags & SDL_GPU_ACCELERATIONSTRUCTUREBUILD_ALLOW_UPDATE) {
        usage |= MTLAccelerationStructureUsageRefit;
    }
    if (flags & SDL_GPU_ACCELERATIONSTRUCTUREBUILD_PREFER_FAST_BUILD) {
        usage |= MTLAccelerationStructureUsagePreferFastBuild;
    }
    return usage;
}

static MTLAttributeFormat SDLToMetal_AttributeFormat(
    SDL_GPUVertexElementFormat format)
{
    switch (format) {
    case SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2:
        return MTLAttributeFormatFloat2;
    case SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3:
        return MTLAttributeFormatFloat3;
    case SDL_GPU_VERTEXELEMENTFORMAT_HALF2:
        return MTLAttributeFormatHalf2;
    case SDL_GPU_VERTEXELEMENTFORMAT_HALF4:
        return MTLAttributeFormatHalf4;
    default:
        return MTLAttributeFormatFloat3;
    }
}

static MTLAccelerationStructureInstanceOptions SDLToMetal_InstanceFlags(
    SDL_GPUAccelerationStructureInstanceFlags flags) API_AVAILABLE(macos(11.0), ios(14.0), tvos(16.0))
{
    MTLAccelerationStructureInstanceOptions options = MTLAccelerationStructureInstanceOptionNone;
    if (flags & SDL_GPU_ACCELERATIONSTRUCTUREINSTANCE_TRIANGLE_FACING_CULL_DISABLE) {
        options |= MTLAccelerationStructureInstanceOptionDisableTriangleCulling;
    }
    if (flags & SDL_GPU_ACCELERATIONSTRUCTUREINSTANCE_TRIANGLE_FLIP_FACING) {
        options |= MTLAccelerationStructureInstanceOptionTriangleFrontFacingWindingCounterClockwise;
    }
    if (flags & SDL_GPU_ACCELERATIONSTRUCTUREINSTANCE_FORCE_OPAQUE) {
        options |= MTLAccelerationStructureInstanceOptionOpaque;
    }
    if (flags & SDL_GPU_ACCELERATIONSTRUCTUREINSTANCE_FORCE_NO_OPAQUE) {
        options |= MTLAccelerationStructureInstanceOptionNonOpaque;
    }
    return options;
}

static MTLPrimitiveAccelerationStructureDescriptor *METAL_INTERNAL_BuildPrimitiveASDescriptor(
    const SDL_GPUAccelerationStructureBuildInfo *buildinfo,
    MetalCommandBuffer *commandBuffer) API_AVAILABLE(macos(12.0), ios(15.0), tvos(16.0))
{
    MTLPrimitiveAccelerationStructureDescriptor *desc = [MTLPrimitiveAccelerationStructureDescriptor descriptor];
    desc.usage = SDLToMetal_ASBuildFlags(buildinfo->flags);

    NSMutableArray<MTLAccelerationStructureGeometryDescriptor *> *geomDescs =
        [NSMutableArray arrayWithCapacity:buildinfo->num_geometries];

    for (Uint32 i = 0; i < buildinfo->num_geometries; i += 1) {
        const SDL_GPUAccelerationStructureGeometryTriangles *src = &buildinfo->geometries[i];
        MTLAccelerationStructureTriangleGeometryDescriptor *tri =
            [MTLAccelerationStructureTriangleGeometryDescriptor descriptor];

        if (src->vertex_buffer != NULL) {
            MetalBuffer *vb = ((MetalBufferContainer *)src->vertex_buffer)->activeBuffer;
            tri.vertexBuffer = vb->handle;
            tri.vertexBufferOffset = src->vertex_offset;
            if (commandBuffer != NULL) {
                METAL_INTERNAL_TrackBuffer(commandBuffer, vb);
            }
        }
        tri.vertexStride = src->vertex_stride;
        if (@available(macOS 13.0, iOS 16.0, tvOS 16.0, *)) {
            tri.vertexFormat = SDLToMetal_AttributeFormat(src->vertex_format);
        }

        if (src->index_count > 0) {
            tri.triangleCount = src->index_count / 3;
            tri.indexType = (src->index_element_size == SDL_GPU_INDEXELEMENTSIZE_16BIT)
                ? MTLIndexTypeUInt16
                : MTLIndexTypeUInt32;
            if (src->index_buffer != NULL) {
                MetalBuffer *ib = ((MetalBufferContainer *)src->index_buffer)->activeBuffer;
                tri.indexBuffer = ib->handle;
                tri.indexBufferOffset = src->index_offset;
                if (commandBuffer != NULL) {
                    METAL_INTERNAL_TrackBuffer(commandBuffer, ib);
                }
            }
        } else {
            tri.triangleCount = src->vertex_count / 3;
            tri.indexBuffer = nil;
        }

        tri.opaque = (src->flags & SDL_GPU_ACCELERATIONSTRUCTUREGEOMETRY_OPAQUE) != 0;
        tri.allowDuplicateIntersectionFunctionInvocation =
            (src->flags & SDL_GPU_ACCELERATIONSTRUCTUREGEOMETRY_NO_DUPLICATE_ANY_HIT) == 0;

        [geomDescs addObject:tri];
    }

    desc.geometryDescriptors = geomDescs;
    return desc;
}

static bool METAL_GetAccelerationStructureBuildSizes(
    SDL_GPURenderer *driverData,
    const SDL_GPUAccelerationStructureBuildInfo *buildinfo,
    SDL_GPUAccelerationStructureSizes *sizes)
{
    @autoreleasepool {
        MetalRenderer *renderer = (MetalRenderer *)driverData;
        if (!renderer->supportsRayTracing) {
            SET_STRING_ERROR_AND_RETURN("Inline ray tracing is not supported by this Metal device", false);
        }
        if (@available(macOS 12.0, iOS 15.0, tvOS 16.0, *)) {
            MTLAccelerationStructureDescriptor *desc = nil;
            if (buildinfo->type == SDL_GPU_ACCELERATIONSTRUCTURETYPE_BOTTOM_LEVEL) {
                desc = METAL_INTERNAL_BuildPrimitiveASDescriptor(buildinfo, NULL);
            } else {
                MTLInstanceAccelerationStructureDescriptor *instDesc =
                    [MTLInstanceAccelerationStructureDescriptor descriptor];
                instDesc.usage = SDLToMetal_ASBuildFlags(buildinfo->flags);
                instDesc.instanceCount = buildinfo->num_instances;
                instDesc.instanceDescriptorType = MTLAccelerationStructureInstanceDescriptorTypeUserID;
                instDesc.instanceDescriptorStride = sizeof(MTLAccelerationStructureUserIDInstanceDescriptor);
                desc = instDesc;
            }
            MTLAccelerationStructureSizes mtlSizes =
                [renderer->device accelerationStructureSizesWithDescriptor:desc];
            sizes->acceleration_structure_size = (Uint64)mtlSizes.accelerationStructureSize;
            sizes->build_scratch_size = (Uint64)mtlSizes.buildScratchBufferSize;
            sizes->update_scratch_size = (Uint64)mtlSizes.refitScratchBufferSize;
            return true;
        }
        SET_STRING_ERROR_AND_RETURN("Metal ray tracing requires macOS 12+ / iOS 15+", false);
    }
}

static SDL_GPUAccelerationStructure *METAL_CreateAccelerationStructure(
    SDL_GPURenderer *driverData,
    const SDL_GPUAccelerationStructureCreateInfo *createinfo)
{
    @autoreleasepool {
        MetalRenderer *renderer = (MetalRenderer *)driverData;
        if (!renderer->supportsRayTracing) {
            SET_STRING_ERROR_AND_RETURN("Inline ray tracing is not supported by this Metal device", NULL);
        }
        if (@available(macOS 12.0, iOS 15.0, tvOS 16.0, *)) {
            id<MTLAccelerationStructure> handle =
                [renderer->device newAccelerationStructureWithSize:(NSUInteger)createinfo->size];
            if (handle == nil) {
                SET_STRING_ERROR_AND_RETURN("Failed to allocate Metal acceleration structure", NULL);
            }
            if (renderer->debugMode &&
                SDL_HasProperty(createinfo->props, SDL_PROP_GPU_ACCELERATIONSTRUCTURE_CREATE_NAME_STRING)) {
                const char *name = SDL_GetStringProperty(
                    createinfo->props,
                    SDL_PROP_GPU_ACCELERATIONSTRUCTURE_CREATE_NAME_STRING,
                    NULL);
                if (name != NULL) {
                    handle.label = @(name);
                }
            }
            MetalAccelerationStructure *as =
                (MetalAccelerationStructure *)SDL_calloc(1, sizeof(MetalAccelerationStructure));
            if (as == NULL) {
                return NULL;
            }
            as->header.type = createinfo->type;
            as->header.size = createinfo->size;
            as->handle = handle;
            SDL_SetAtomicInt(&as->referenceCount, 0);
            return (SDL_GPUAccelerationStructure *)as;
        }
        SET_STRING_ERROR_AND_RETURN("Metal ray tracing requires macOS 12+ / iOS 15+", NULL);
    }
}

static void METAL_ReleaseAccelerationStructure(
    SDL_GPURenderer *driverData,
    SDL_GPUAccelerationStructure *accelerationStructure)
{
    @autoreleasepool {
        MetalRenderer *renderer = (MetalRenderer *)driverData;
        MetalAccelerationStructure *as = (MetalAccelerationStructure *)accelerationStructure;

        SDL_LockMutex(renderer->disposeLock);
        EXPAND_ARRAY_IF_NEEDED(
            renderer->accelerationStructuresToDestroy,
            MetalAccelerationStructure *,
            renderer->accelerationStructuresToDestroyCount + 1,
            renderer->accelerationStructuresToDestroyCapacity,
            renderer->accelerationStructuresToDestroyCapacity ? renderer->accelerationStructuresToDestroyCapacity * 2 : 4);
        renderer->accelerationStructuresToDestroy[renderer->accelerationStructuresToDestroyCount] = as;
        renderer->accelerationStructuresToDestroyCount += 1;
        SDL_UnlockMutex(renderer->disposeLock);
    }
}

static void METAL_BeginAccelerationStructurePass(
    SDL_GPUCommandBuffer *commandBuffer)
{
    @autoreleasepool {
        MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
        if (@available(macOS 12.0, iOS 15.0, tvOS 16.0, *)) {
            MetalPassTimestampBinding tsBinding;
            METAL_INTERNAL_ConsumePassTimestamps(metalCommandBuffer, METAL_TS_PASS_ENCODER, &tsBinding);

            if (tsBinding.pool != NULL) {
                if (@available(macOS 13.0, iOS 16.0, tvOS 16.0, *)) {
                    MTLAccelerationStructurePassDescriptor *passDesc =
                        [MTLAccelerationStructurePassDescriptor accelerationStructurePassDescriptor];
                    passDesc.sampleBufferAttachments[0].sampleBuffer = (id<MTLCounterSampleBuffer>)tsBinding.pool->sampleBuffer;
                    if (tsBinding.attachAllStages) {
                        passDesc.sampleBufferAttachments[0].startOfEncoderSampleIndex = tsBinding.sampleBase + 0;
                        passDesc.sampleBufferAttachments[0].endOfEncoderSampleIndex = tsBinding.sampleBase + 1;
                    } else {
                        passDesc.sampleBufferAttachments[0].startOfEncoderSampleIndex =
                            (tsBinding.legacyBegin == SDL_GPU_TIMESTAMP_DONT_SAMPLE) ? MTLCounterDontSample : tsBinding.legacyBegin;
                        passDesc.sampleBufferAttachments[0].endOfEncoderSampleIndex =
                            (tsBinding.legacyEnd == SDL_GPU_TIMESTAMP_DONT_SAMPLE) ? MTLCounterDontSample : tsBinding.legacyEnd;
                    }
                    metalCommandBuffer->asEncoder =
                        [metalCommandBuffer->handle accelerationStructureCommandEncoderWithDescriptor:passDesc];
                } else {
                    metalCommandBuffer->asEncoder = [metalCommandBuffer->handle accelerationStructureCommandEncoder];
                }
            } else {
                metalCommandBuffer->asEncoder = [metalCommandBuffer->handle accelerationStructureCommandEncoder];
            }
        }
    }
}

static bool METAL_BuildAccelerationStructure(
    SDL_GPUCommandBuffer *commandBuffer,
    const SDL_GPUAccelerationStructureBuildInfo *buildinfo,
    SDL_GPUAccelerationStructure *src,
    SDL_GPUAccelerationStructure *dst,
    SDL_GPUBuffer *scratchBuffer,
    Uint64 scratchOffset)
{
    @autoreleasepool {
        MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
        MetalAccelerationStructure *dstAS = (MetalAccelerationStructure *)dst;
        MetalAccelerationStructure *srcAS = (MetalAccelerationStructure *)(src != NULL ? src : dst);

        if (@available(macOS 12.0, iOS 15.0, tvOS 16.0, *)) {
            id<MTLAccelerationStructureCommandEncoder> encoder =
                (id<MTLAccelerationStructureCommandEncoder>)metalCommandBuffer->asEncoder;
            if (encoder == nil) {
                return SDL_SetError("Failed to create Metal acceleration structure command encoder");
            }
            MTLAccelerationStructureDescriptor *desc = nil;

            if (buildinfo->type == SDL_GPU_ACCELERATIONSTRUCTURETYPE_BOTTOM_LEVEL) {
                desc = METAL_INTERNAL_BuildPrimitiveASDescriptor(buildinfo, metalCommandBuffer);
                if (desc == nil) {
                    return SDL_SetError("Failed to create Metal BLAS descriptor");
                }
            } else {
                MTLInstanceAccelerationStructureDescriptor *instDesc =
                    [MTLInstanceAccelerationStructureDescriptor descriptor];
                if (instDesc == nil) {
                    return SDL_SetError("Failed to create Metal TLAS descriptor");
                }
                instDesc.usage = SDLToMetal_ASBuildFlags(buildinfo->flags);
                instDesc.instanceCount = buildinfo->num_instances;
                instDesc.instanceDescriptorType = MTLAccelerationStructureInstanceDescriptorTypeUserID;
                instDesc.instanceDescriptorStride = sizeof(MTLAccelerationStructureUserIDInstanceDescriptor);

                typedef struct MetalBlasHashEntry
                {
                    MetalAccelerationStructure *blas;
                    Uint32 index;
                } MetalBlasHashEntry;

                MetalBlasHashEntry stackHash[1024];
                MetalAccelerationStructure *stackUniqueBlas[512];
                MetalBlasHashEntry *hashTable = stackHash;
                Uint32 hashCapacity = 1024;
                Uint32 hashMask = 1023;
                bool hashOnHeap = false;

                MetalAccelerationStructure **uniqueBlasPtrs = stackUniqueBlas;
                Uint32 uniqueBlasCount = 0;
                Uint32 uniqueBlasCapacity = 512;
                bool uniqueOnHeap = false;

                if (buildinfo->num_instances > 0) {
                    size_t stagingSize;
                    if (!SDL_size_mul_check_overflow(buildinfo->num_instances, sizeof(MTLAccelerationStructureUserIDInstanceDescriptor), &stagingSize)) {
                        return SDL_SetError("Metal TLAS instance staging buffer is too large");
                    }
                    id<MTLBuffer> stagingBuffer = METAL_INTERNAL_AcquireRTStagingBuffer(
                        metalCommandBuffer,
                        stagingSize);
                    if (stagingBuffer == nil || stagingBuffer.contents == NULL) {
                        return SDL_SetError("Failed to allocate Metal TLAS instance staging buffer");
                    }

                    SDL_memset(stackHash, 0, sizeof(stackHash));

                    MTLAccelerationStructureUserIDInstanceDescriptor *dstInstances =
                        (MTLAccelerationStructureUserIDInstanceDescriptor *)stagingBuffer.contents;
                    const Uint32 initialUsedASCount = metalCommandBuffer->usedAccelerationStructureCount;
                    MetalAccelerationStructure *lastBlas = NULL;
                    Uint32 lastBlasIndex = 0;

                    for (Uint32 i = 0; i < buildinfo->num_instances; i += 1) {
                        const SDL_GPUAccelerationStructureInstance *inst = &buildinfo->instances[i];
                        MetalAccelerationStructure *blas = (MetalAccelerationStructure *)inst->blas;

                        Uint32 blasIndex;
                        if (blas == lastBlas) {
                            blasIndex = lastBlasIndex;
                        } else {
                            uintptr_t key = (uintptr_t)blas;
                            key ^= key >> 33;
                            key *= (uintptr_t)0xff51afd7ed558ccdULL;
                            key ^= key >> 33;
                            Uint32 slot = (Uint32)key & hashMask;
                            while (hashTable[slot].blas != NULL && hashTable[slot].blas != blas) {
                                slot = (slot + 1) & hashMask;
                            }

                            if (hashTable[slot].blas == blas) {
                                blasIndex = hashTable[slot].index;
                            } else {
                                if ((uniqueBlasCount + 1) * 2 > hashCapacity) {
                                    const Uint32 newHashCap = hashCapacity * 2;
                                    MetalBlasHashEntry *newHash = (MetalBlasHashEntry *)SDL_calloc(
                                        newHashCap, sizeof(MetalBlasHashEntry));
                                    if (newHash == NULL) {
                                        if (hashOnHeap) {
                                            SDL_free(hashTable);
                                        }
                                        if (uniqueOnHeap) {
                                            SDL_free(uniqueBlasPtrs);
                                        }
                                        return false;
                                    }
                                    const Uint32 newMask = newHashCap - 1;
                                    for (Uint32 k = 0; k < hashCapacity; k += 1) {
                                        if (hashTable[k].blas != NULL) {
                                            uintptr_t rk = (uintptr_t)hashTable[k].blas;
                                            rk ^= rk >> 33;
                                            rk *= (uintptr_t)0xff51afd7ed558ccdULL;
                                            rk ^= rk >> 33;
                                            Uint32 rslot = (Uint32)rk & newMask;
                                            while (newHash[rslot].blas != NULL) {
                                                rslot = (rslot + 1) & newMask;
                                            }
                                            newHash[rslot] = hashTable[k];
                                        }
                                    }
                                    if (hashOnHeap) {
                                        SDL_free(hashTable);
                                    }
                                    hashTable = newHash;
                                    hashCapacity = newHashCap;
                                    hashMask = newMask;
                                    hashOnHeap = true;

                                    slot = (Uint32)key & hashMask;
                                    while (hashTable[slot].blas != NULL) {
                                        slot = (slot + 1) & hashMask;
                                    }
                                }

                                if (uniqueBlasCount == uniqueBlasCapacity) {
                                    const Uint32 newUniqueCap = uniqueBlasCapacity * 2;
                                    MetalAccelerationStructure **resized;
                                    if (!uniqueOnHeap) {
                                        resized = (MetalAccelerationStructure **)SDL_malloc(
                                            (size_t)newUniqueCap * sizeof(*uniqueBlasPtrs));
                                        if (resized != NULL) {
                                            SDL_memcpy(resized, uniqueBlasPtrs,
                                                (size_t)uniqueBlasCount * sizeof(*uniqueBlasPtrs));
                                        }
                                    } else {
                                        resized = (MetalAccelerationStructure **)SDL_realloc(
                                            uniqueBlasPtrs, (size_t)newUniqueCap * sizeof(*uniqueBlasPtrs));
                                    }
                                    if (resized == NULL) {
                                        if (hashOnHeap) {
                                            SDL_free(hashTable);
                                        }
                                        if (uniqueOnHeap) {
                                            SDL_free(uniqueBlasPtrs);
                                        }
                                        return false;
                                    }
                                    uniqueBlasPtrs = resized;
                                    uniqueBlasCapacity = newUniqueCap;
                                    uniqueOnHeap = true;
                                }

                                blasIndex = uniqueBlasCount;
                                hashTable[slot].blas = blas;
                                hashTable[slot].index = blasIndex;
                                uniqueBlasPtrs[uniqueBlasCount] = blas;
                                uniqueBlasCount += 1;

                                // Every newly inserted unique BLAS is distinct from other entries
                                // added in this loop, so only check pre-existing CB references.
                                bool alreadyTracked = false;
                                for (Uint32 k = 0; k < initialUsedASCount; k += 1) {
                                    if (metalCommandBuffer->usedAccelerationStructures[k] == blas) {
                                        alreadyTracked = true;
                                        break;
                                    }
                                }
                                if (!alreadyTracked) {
                                    if (metalCommandBuffer->usedAccelerationStructureCount == metalCommandBuffer->usedAccelerationStructureCapacity) {
                                        const Uint32 newCap = metalCommandBuffer->usedAccelerationStructureCapacity
                                            ? (metalCommandBuffer->usedAccelerationStructureCapacity * 2)
                                            : 8;
                                        MetalAccelerationStructure **resizedAS = (MetalAccelerationStructure **)SDL_realloc(
                                            metalCommandBuffer->usedAccelerationStructures,
                                            (size_t)newCap * sizeof(MetalAccelerationStructure *));
                                        if (resizedAS == NULL) {
                                            if (hashOnHeap) {
                                                SDL_free(hashTable);
                                            }
                                            if (uniqueOnHeap) {
                                                SDL_free(uniqueBlasPtrs);
                                            }
                                            return false;
                                        }
                                        metalCommandBuffer->usedAccelerationStructures = resizedAS;
                                        metalCommandBuffer->usedAccelerationStructureCapacity = newCap;
                                    }
                                    metalCommandBuffer->usedAccelerationStructures[metalCommandBuffer->usedAccelerationStructureCount] = blas;
                                    metalCommandBuffer->usedAccelerationStructureCount += 1;
                                    SDL_AtomicIncRef(&blas->referenceCount);
                                }
                            }
                            lastBlas = blas;
                            lastBlasIndex = blasIndex;
                        }

                        MTLAccelerationStructureUserIDInstanceDescriptor *outInst = &dstInstances[i];
                        // Transpose neutral row-major 3x4 to Metal column-major MTLPackedFloat4x3.
                        outInst->transformationMatrix.columns[0] = MTLPackedFloat3Make(
                            inst->transform[0][0], inst->transform[1][0], inst->transform[2][0]);
                        outInst->transformationMatrix.columns[1] = MTLPackedFloat3Make(
                            inst->transform[0][1], inst->transform[1][1], inst->transform[2][1]);
                        outInst->transformationMatrix.columns[2] = MTLPackedFloat3Make(
                            inst->transform[0][2], inst->transform[1][2], inst->transform[2][2]);
                        outInst->transformationMatrix.columns[3] = MTLPackedFloat3Make(
                            inst->transform[0][3], inst->transform[1][3], inst->transform[2][3]);
                        outInst->options = SDLToMetal_InstanceFlags(inst->flags);
                        outInst->mask = (uint32_t)inst->mask;
                        outInst->intersectionFunctionTableOffset = 0;
                        outInst->accelerationStructureIndex = blasIndex;
                        outInst->userID = inst->instance_id & 0xFFFFFFu;
                    }

                    instDesc.instanceDescriptorBuffer = stagingBuffer;
                    instDesc.instanceDescriptorBufferOffset = 0;
                }

                // Retain deduplicated BLAS list on the TLAS for automatic compute useResources: residency.
                // Reuse the cached NSArray and residency buffer verbatim when the BLAS list is unchanged.
                if (uniqueBlasCount > 0) {
                    bool blasListSame = (dstAS->residentBlasCount == uniqueBlasCount) &&
                                        (dstAS->cachedBlasArray != nil) &&
                                        (dstAS->residentBlasResources != NULL);
                    if (blasListSame) {
                        for (Uint32 i = 0; i < uniqueBlasCount; i += 1) {
                            if (dstAS->residentBlasResources[i] != (id<MTLResource>)uniqueBlasPtrs[i]->handle) {
                                blasListSame = false;
                                break;
                            }
                        }
                    }

                    if (!blasListSame) {
                        if (uniqueBlasCount > dstAS->residentBlasCapacity) {
                            __unsafe_unretained id<MTLResource> *resizedResident =
                                (__unsafe_unretained id<MTLResource> *)SDL_realloc(
                                    dstAS->residentBlasResources,
                                    (size_t)uniqueBlasCount * sizeof(id<MTLResource>));
                            if (resizedResident == NULL) {
                                if (hashOnHeap) {
                                    SDL_free(hashTable);
                                }
                                if (uniqueOnHeap) {
                                    SDL_free(uniqueBlasPtrs);
                                }
                                return false;
                            }
                            dstAS->residentBlasResources = resizedResident;
                            dstAS->residentBlasCapacity = uniqueBlasCount;
                        }
                        for (Uint32 i = 0; i < uniqueBlasCount; i += 1) {
                            dstAS->residentBlasResources[i] = (id<MTLResource>)uniqueBlasPtrs[i]->handle;
                        }
                        dstAS->residentBlasCount = uniqueBlasCount;
                        NSArray<id<MTLAccelerationStructure>> *newBlasArray =
                            [NSArray arrayWithObjects:(id<MTLAccelerationStructure> __unsafe_unretained *)dstAS->residentBlasResources
                                                count:uniqueBlasCount];
                        if (newBlasArray == nil) {
                            if (hashOnHeap) {
                                SDL_free(hashTable);
                            }
                            if (uniqueOnHeap) {
                                SDL_free(uniqueBlasPtrs);
                            }
                            return SDL_OutOfMemory();
                        }
                        dstAS->cachedBlasArray = newBlasArray;
                    }
                    instDesc.instancedAccelerationStructures =
                        (NSArray<id<MTLAccelerationStructure>> *)dstAS->cachedBlasArray;
                } else {
                    METAL_INTERNAL_ClearAccelerationStructureBlasList(dstAS);
                    instDesc.instancedAccelerationStructures = @[];
                }

                if (hashOnHeap) {
                    SDL_free(hashTable);
                }
                if (uniqueOnHeap) {
                    SDL_free(uniqueBlasPtrs);
                }

                desc = instDesc;
            }

            id<MTLBuffer> scratchHandle = nil;
            if (scratchBuffer != NULL) {
                MetalBuffer *sb = ((MetalBufferContainer *)scratchBuffer)->activeBuffer;
                scratchHandle = sb->handle;
                METAL_INTERNAL_TrackBuffer(metalCommandBuffer, sb);
            }

            METAL_INTERNAL_TrackAccelerationStructure(metalCommandBuffer, dstAS);
            if (srcAS != dstAS) {
                METAL_INTERNAL_TrackAccelerationStructure(metalCommandBuffer, srcAS);
            }

            if (buildinfo->mode == SDL_GPU_ACCELERATIONSTRUCTUREBUILDMODE_UPDATE) {
                [encoder refitAccelerationStructure:(id<MTLAccelerationStructure>)srcAS->handle
                                         descriptor:desc
                                        destination:(id<MTLAccelerationStructure>)dstAS->handle
                                      scratchBuffer:scratchHandle
                                scratchBufferOffset:(NSUInteger)scratchOffset];
            } else {
                [encoder buildAccelerationStructure:(id<MTLAccelerationStructure>)dstAS->handle
                                         descriptor:desc
                                      scratchBuffer:scratchHandle
                                scratchBufferOffset:(NSUInteger)scratchOffset];
            }
            return true;
        }
        return SDL_Unsupported();
    }
}

static void METAL_CopyAccelerationStructure(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUAccelerationStructure *src,
    SDL_GPUAccelerationStructure *dst,
    SDL_GPUAccelerationStructureCopyMode mode)
{
    @autoreleasepool {
        MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
        MetalAccelerationStructure *srcAS = (MetalAccelerationStructure *)src;
        MetalAccelerationStructure *dstAS = (MetalAccelerationStructure *)dst;

        if (@available(macOS 12.0, iOS 15.0, tvOS 16.0, *)) {
            id<MTLAccelerationStructureCommandEncoder> encoder =
                (id<MTLAccelerationStructureCommandEncoder>)metalCommandBuffer->asEncoder;

            METAL_INTERNAL_TrackAccelerationStructure(metalCommandBuffer, srcAS);
            METAL_INTERNAL_TrackAccelerationStructure(metalCommandBuffer, dstAS);

            // Propagate retained BLAS residency list if copying a TLAS.
            if (srcAS->residentBlasCount > 0 && srcAS->residentBlasResources != NULL) {
                if (dstAS->residentBlasCapacity < srcAS->residentBlasCount) {
                    __unsafe_unretained id<MTLResource> *resizedResident =
                        (__unsafe_unretained id<MTLResource> *)SDL_realloc(
                            dstAS->residentBlasResources,
                            (size_t)srcAS->residentBlasCount * sizeof(id<MTLResource>));
                    if (resizedResident != NULL) {
                        dstAS->residentBlasResources = resizedResident;
                        dstAS->residentBlasCapacity = srcAS->residentBlasCount;
                    }
                }
                if (dstAS->residentBlasCapacity >= srcAS->residentBlasCount) {
                    SDL_memcpy(
                        dstAS->residentBlasResources,
                        srcAS->residentBlasResources,
                        (size_t)srcAS->residentBlasCount * sizeof(id<MTLResource>));
                    dstAS->residentBlasCount = srcAS->residentBlasCount;
                    dstAS->cachedBlasArray = srcAS->cachedBlasArray;
                }
            } else {
                METAL_INTERNAL_ClearAccelerationStructureBlasList(dstAS);
            }

            if (mode == SDL_GPU_ACCELERATIONSTRUCTURECOPYMODE_COMPACT) {
                [encoder copyAndCompactAccelerationStructure:(id<MTLAccelerationStructure>)srcAS->handle
                                     toAccelerationStructure:(id<MTLAccelerationStructure>)dstAS->handle];
            } else {
                [encoder copyAccelerationStructure:(id<MTLAccelerationStructure>)srcAS->handle
                           toAccelerationStructure:(id<MTLAccelerationStructure>)dstAS->handle];
            }
        }
    }
}

static bool METAL_WriteAccelerationStructureCompactedSize(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUAccelerationStructure *source,
    SDL_GPUBuffer *dstBuffer,
    Uint32 dstOffset)
{
    @autoreleasepool {
        MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
        MetalAccelerationStructure *srcAS = (MetalAccelerationStructure *)source;
        MetalBuffer *dstMetalBuffer = ((MetalBufferContainer *)dstBuffer)->activeBuffer;

        if (@available(macOS 12.0, iOS 15.0, tvOS 16.0, *)) {
            id<MTLAccelerationStructureCommandEncoder> encoder =
                (id<MTLAccelerationStructureCommandEncoder>)metalCommandBuffer->asEncoder;
            if (encoder == nil) {
                return SDL_SetError("Failed to get Metal acceleration structure command encoder");
            }

            METAL_INTERNAL_TrackAccelerationStructure(metalCommandBuffer, srcAS);
            METAL_INTERNAL_TrackBuffer(metalCommandBuffer, dstMetalBuffer);

            [encoder writeCompactedAccelerationStructureSize:(id<MTLAccelerationStructure>)srcAS->handle
                                                    toBuffer:dstMetalBuffer->handle
                                                      offset:(NSUInteger)dstOffset
                                                sizeDataType:MTLDataTypeULong];
            return true;
        }
        return SDL_Unsupported();
    }
}

static void METAL_EndAccelerationStructurePass(
    SDL_GPUCommandBuffer *commandBuffer)
{
    @autoreleasepool {
        MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
        if (@available(macOS 12.0, iOS 15.0, tvOS 16.0, *)) {
            id<MTLAccelerationStructureCommandEncoder> encoder =
                (id<MTLAccelerationStructureCommandEncoder>)metalCommandBuffer->asEncoder;
            [encoder endEncoding];
            metalCommandBuffer->asEncoder = nil;
        }
    }
}

static void METAL_BindComputeAccelerationStructures(
    SDL_GPUCommandBuffer *commandBuffer,
    Uint32 firstSlot,
    SDL_GPUAccelerationStructure *const *accelerationStructures,
    Uint32 numBindings)
{
    MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
    for (Uint32 i = 0; i < numBindings; i += 1) {
        MetalAccelerationStructure *as = (MetalAccelerationStructure *)accelerationStructures[i];
        METAL_INTERNAL_TrackAccelerationStructure(metalCommandBuffer, as);
        metalCommandBuffer->computeAccelerationStructures[firstSlot + i] = as;
    }
    metalCommandBuffer->needComputeAccelerationStructureBind = true;
}

// Fences
static bool METAL_INTERNAL_IsFenceFinished(
        MetalFence *fence
) {
    MTLCommandBufferStatus status = fence->commandBuffer.status;
    return status == MTLCommandBufferStatusCompleted || status == MTLCommandBufferStatusError;
}

static bool METAL_WaitForFences(
    SDL_GPURenderer *driverData,
    bool waitAll,
    SDL_GPUFence *const *fences,
    Uint32 numFences)
{
    @autoreleasepool {
        MetalRenderer *renderer = (MetalRenderer *)driverData;

        if (waitAll) {
            for (Uint32 i = 0; i < numFences; i += 1) {
                MetalFence *fence = (MetalFence *)fences[i];
                [fence->commandBuffer waitUntilCompleted];
            }
        } else {
            bool waiting = true;
            while (waiting) {
                for (Uint32 i = 0; i < numFences; i += 1) {
                    MetalFence *fence = (MetalFence *)fences[i];
                    if (METAL_INTERNAL_IsFenceFinished(fence)) {
                        waiting = false;
                        break;
                    }
                }
            }
        }

        METAL_INTERNAL_PerformPendingDestroys(renderer);

        return true;
    }
}

static bool METAL_QueryFence(
    SDL_GPURenderer *driverData,
    SDL_GPUFence *fence)
{
    MetalFence *metalFence = (MetalFence *)fence;
    return METAL_INTERNAL_IsFenceFinished(metalFence);
}

static bool METAL_SetCommandBufferTimingEnabled(
    SDL_GPUCommandBuffer *commandBuffer,
    bool enabled)
{
    MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
    if (!enabled) {
        metalCommandBuffer->timingEnabled = false;
        return true;
    }
    if (@available(macOS 10.15, iOS 10.3, tvOS 10.3, *)) {
        metalCommandBuffer->timingEnabled = true;
        return true;
    }
    SDL_SetError("GPU command buffer timing requires macOS 10.15+, iOS 10.3+, tvOS 10.3+, or visionOS");
    return false;
}

static bool METAL_GetFenceCommandBufferTimeNS(
    SDL_GPURenderer *driverData,
    SDL_GPUFence *fence,
    Uint64 *startNS,
    Uint64 *endNS)
{
    (void)driverData;
    @autoreleasepool {
        MetalFence *metalFence = (MetalFence *)fence;
        if (!metalFence->timingEnabled) {
            return false;
        }
        if (@available(macOS 10.15, iOS 10.3, tvOS 10.3, *)) {
            id<MTLCommandBuffer> buffer = metalFence->commandBuffer;
            if (buffer == nil || buffer.status != MTLCommandBufferStatusCompleted) {
                return false;
            }
            const CFTimeInterval gpuStart = buffer.GPUStartTime;
            const CFTimeInterval gpuEnd = buffer.GPUEndTime;
            if (gpuStart <= 0.0 || gpuEnd < gpuStart) {
                return false;
            }
            CFTimeInterval prevEnd = metalFence->prevGpuEnd;
            id<MTLCommandBuffer> prevBuffer = metalFence->prevCommandBuffer;
            if (prevBuffer != nil && prevBuffer.status == MTLCommandBufferStatusCompleted) {
                const CFTimeInterval completedPrevEnd = prevBuffer.GPUEndTime;
                if (completedPrevEnd > 0.0) {
                    prevEnd = completedPrevEnd;
                }
            }
            CFTimeInterval effectiveStart = gpuStart;
            if (prevEnd > gpuStart && prevEnd < gpuEnd) {
                const Uint64 clampedDur = (Uint64)((gpuEnd - prevEnd) * 1.0e9);
                if (clampedDur > 0) {
                    effectiveStart = prevEnd;
                }
            }
            const Uint64 s = (Uint64)(effectiveStart * 1.0e9);
            const Uint64 dur = (Uint64)((gpuEnd - effectiveStart) * 1.0e9);
            if (startNS != NULL) {
                *startNS = s;
            }
            if (endNS != NULL) {
                *endNS = s + dur;
            }
            return true;
        }
        return false;
    }
}

static SDL_GPUTimestampQueryPool *METAL_CreateTimestampQueryPool(
    SDL_GPURenderer *driverData,
    Uint32 capacity)
{
    @autoreleasepool {
        MetalRenderer *renderer = (MetalRenderer *)driverData;
        if (!renderer->supportsTimestampQueries || renderer->timestampCounterSet == nil) {
            SDL_SetError("GPU timestamp query pools are not supported by this Metal device");
            return NULL;
        }
        if (@available(macOS 11.0, iOS 14.0, tvOS 14.0, *)) {
            MTLCounterSampleBufferDescriptor *desc = [MTLCounterSampleBufferDescriptor new];
            desc.counterSet = (id<MTLCounterSet>)renderer->timestampCounterSet;
            desc.storageMode = MTLStorageModeShared;

            // Allocate 4 hardware counter samples per user query so render passes
            // can sample start/end of both Vertex and Fragment stages independently
            // and exclude TBDR vertex-to-fragment idle gaps. Fall back to 1 sample
            // per query if a very large pool exceeds the device sample buffer limit.
            Uint32 samplesPerQuery = 1;
            NSError *error = nil;
            id<MTLCounterSampleBuffer> sampleBuffer = nil;
            if (capacity > 0 && capacity <= (SDL_MAX_UINT32 / 4u)) {
                desc.sampleCount = (NSUInteger)capacity * 4u;
                sampleBuffer = [renderer->device newCounterSampleBufferWithDescriptor:desc error:&error];
                if (sampleBuffer != nil) {
                    samplesPerQuery = 4;
                }
            }
            if (sampleBuffer == nil) {
                error = nil;
                desc.sampleCount = capacity;
                sampleBuffer = [renderer->device newCounterSampleBufferWithDescriptor:desc error:&error];
            }
            if (sampleBuffer == nil) {
                SDL_SetError("Failed to create Metal counter sample buffer: %s",
                    error ? error.localizedDescription.UTF8String : "unknown error");
                return NULL;
            }

            MetalTimestampQueryPool *pool = (MetalTimestampQueryPool *)SDL_calloc(1, sizeof(MetalTimestampQueryPool));
            if (pool == NULL) {
                return NULL;
            }
            if (samplesPerQuery == 4) {
                pool->slots = (MetalTimestampSlotMeta *)SDL_calloc(capacity, sizeof(MetalTimestampSlotMeta));
                if (pool->slots == NULL) {
                    SDL_free(pool);
                    return NULL;
                }
            }
            pool->header.capacity = capacity;
            pool->sampleBuffer = sampleBuffer;
            pool->samplesPerQuery = samplesPerQuery;
            return (SDL_GPUTimestampQueryPool *)pool;
        }
        SDL_SetError("GPU timestamp query pools require macOS 11.0+, iOS 14.0+, tvOS 14.0+, or visionOS");
        return NULL;
    }
}

static void METAL_ReleaseTimestampQueryPool(
    SDL_GPURenderer *driverData,
    SDL_GPUTimestampQueryPool *pool)
{
    (void)driverData;
    @autoreleasepool {
        MetalTimestampQueryPool *metalPool = (MetalTimestampQueryPool *)pool;
        metalPool->sampleBuffer = nil;
        SDL_free(metalPool->slots);
        SDL_free(metalPool);
    }
}

static void METAL_ResetTimestampQueryPool(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUTimestampQueryPool *pool,
    Uint32 firstQuery,
    Uint32 queryCount)
{
    // Metal counter sample buffers overwrite hardware slots directly, but we
    // clear per-slot stage-sampling metadata so cancelled or reused ranges start clean.
    (void)commandBuffer;
    MetalTimestampQueryPool *metalPool = (MetalTimestampQueryPool *)pool;
    if (metalPool != NULL && metalPool->slots != NULL && firstQuery < metalPool->header.capacity) {
        const Uint32 clampedCount = SDL_min(queryCount, metalPool->header.capacity - firstQuery);
        if (clampedCount > 0) {
            SDL_memset(&metalPool->slots[firstQuery], 0, (size_t)clampedCount * sizeof(MetalTimestampSlotMeta));
        }
    }
}

static void METAL_SetNextPassTimestamps(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUTimestampQueryPool *pool,
    Uint32 beginQueryIndex,
    Uint32 endQueryIndex)
{
    MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
    if (pool == NULL) {
        metalCommandBuffer->pendingTimestampPool = NULL;
        metalCommandBuffer->pendingTimestampBegin = SDL_GPU_TIMESTAMP_DONT_SAMPLE;
        metalCommandBuffer->pendingTimestampEnd = SDL_GPU_TIMESTAMP_DONT_SAMPLE;
        metalCommandBuffer->activeTimestampGroupPool = NULL;
        metalCommandBuffer->activeTimestampGroupBegin = SDL_GPU_TIMESTAMP_DONT_SAMPLE;
        metalCommandBuffer->activeTimestampGroupInteriorCount = 0;
        return;
    }
    metalCommandBuffer->pendingTimestampPool = (MetalTimestampQueryPool *)pool;
    metalCommandBuffer->pendingTimestampBegin = beginQueryIndex;
    metalCommandBuffer->pendingTimestampEnd = endQueryIndex;
}

static void METAL_WriteTimestamp(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUTimestampQueryPool *pool,
    Uint32 queryIndex)
{
    @autoreleasepool {
        MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
        MetalRenderer *renderer = metalCommandBuffer->renderer;
        MetalTimestampQueryPool *metalPool = (MetalTimestampQueryPool *)pool;

        if (!renderer->supportsBlitBoundaryTimestamps) {
            SDL_LogError(SDL_LOG_CATEGORY_GPU,
                "Standalone GPU timestamps are not supported on this Metal GPU; use SDL_SetGPUNextPassTimestamps()");
            return;
        }
        if (@available(macOS 11.0, iOS 14.0, tvOS 14.0, *)) {
            if (metalPool->slots != NULL && queryIndex < metalPool->header.capacity) {
                metalPool->slots[queryIndex].kind = METAL_TS_SLOT_POINT;
                metalPool->slots[queryIndex].partnerIndex = SDL_GPU_TIMESTAMP_DONT_SAMPLE;
                metalPool->slots[queryIndex].interiorCount = 0;
                metalPool->slots[queryIndex].passType = METAL_TS_PASS_ENCODER;
            }
            const NSUInteger sampleIndex = (NSUInteger)queryIndex * (NSUInteger)metalPool->samplesPerQuery;
            id<MTLBlitCommandEncoder> blit = [metalCommandBuffer->handle blitCommandEncoder];
            [blit sampleCountersInBuffer:(id<MTLCounterSampleBuffer>)metalPool->sampleBuffer
                           atSampleIndex:sampleIndex
                             withBarrier:YES];
            [blit endEncoding];
        }
    }
}

static bool METAL_GetTimestampQueryResultsNS(
    SDL_GPURenderer *driverData,
    SDL_GPUTimestampQueryPool *pool,
    Uint32 firstQuery,
    Uint32 queryCount,
    Uint64 *outTimestampsNS)
{
    @autoreleasepool {
        MetalRenderer *renderer = (MetalRenderer *)driverData;
        MetalTimestampQueryPool *metalPool = (MetalTimestampQueryPool *)pool;

        if (!renderer->supportsTimestampQueries || metalPool->sampleBuffer == nil) {
            return false;
        }
        if (queryCount == 0) {
            return true;
        }
        if (firstQuery >= metalPool->header.capacity || queryCount > metalPool->header.capacity - firstQuery) {
            return false;
        }

        if (@available(macOS 11.0, iOS 14.0, tvOS 14.0, *)) {
            id<MTLCounterSampleBuffer> sampleBuffer = (id<MTLCounterSampleBuffer>)metalPool->sampleBuffer;

            double scale = 1.0;
            if (!renderer->timestampIsNanoseconds) {
                MTLTimestamp cpu1 = 0;
                MTLTimestamp gpu1 = 0;
                [renderer->device sampleTimestamps:&cpu1 gpuTimestamp:&gpu1];
                if (cpu1 > renderer->timestampCalibCpu0 && gpu1 > renderer->timestampCalibGpu0) {
                    scale = (double)(cpu1 - renderer->timestampCalibCpu0) /
                            (double)(gpu1 - renderer->timestampCalibGpu0);
                }
            }

            if (metalPool->samplesPerQuery != 4 || metalPool->slots == NULL) {
                NSData *data = [sampleBuffer resolveCounterRange:NSMakeRange(firstQuery, queryCount)];
                if (data == nil || data.length < (NSUInteger)queryCount * sizeof(MTLCounterResultTimestamp)) {
                    return false;
                }
                const MTLCounterResultTimestamp *samples = (const MTLCounterResultTimestamp *)data.bytes;
                for (Uint32 i = 0; i < queryCount; i += 1) {
                    if (!METAL_INTERNAL_IsValidTimestamp(samples[i].timestamp)) {
                        return false;
                    }
                }
                for (Uint32 i = 0; i < queryCount; i += 1) {
                    outTimestampsNS[i] = METAL_INTERNAL_ScaleTimestamp(samples[i].timestamp, scale);
                }
                return true;
            }

            const NSUInteger hwFirst = (NSUInteger)firstQuery * 4u;
            const NSUInteger hwCount = (NSUInteger)queryCount * 4u;
            NSData *data = [sampleBuffer resolveCounterRange:NSMakeRange(hwFirst, hwCount)];
            if (data == nil || data.length < hwCount * sizeof(MTLCounterResultTimestamp)) {
                return false;
            }
            const MTLCounterResultTimestamp *samples = (const MTLCounterResultTimestamp *)data.bytes;

            for (Uint32 i = 0; i < queryCount; ) {
                const Uint32 q = firstQuery + i;
                const MetalTimestampSlotMeta *meta = &metalPool->slots[q];

                // Fast path: adjacent single-pass pair (q, q+1).
                if (meta->kind == METAL_TS_SLOT_SINGLE_BEGIN &&
                    i + 1 < queryCount &&
                    meta->partnerIndex == q + 1) {
                    MetalTimestampInterval intervals[2];
                    const Uint32 n = METAL_INTERNAL_ExtractPassIntervals(&samples[(size_t)i * 4u], meta->passType, intervals);
                    if (n == 0) {
                        return false;
                    }
                    Uint64 dur = 0;
                    Uint64 anchorEnd = 0;
                    METAL_INTERNAL_ComputeIntervalUnion(intervals, n, &dur, &anchorEnd);
                    const Uint64 endNS = METAL_INTERNAL_ScaleTimestamp(anchorEnd, scale);
                    const Uint64 durNS = METAL_INTERNAL_ScaleTimestamp(dur, scale);
                    outTimestampsNS[i] = (endNS >= durNS) ? (endNS - durNS) : 0;
                    outTimestampsNS[i + 1] = endNS;
                    i += 2;
                    continue;
                }

                // Fast path: adjacent multi-pass group pair (q, q+1).
                if (meta->kind == METAL_TS_SLOT_GROUP_BEGIN &&
                    i + 1 < queryCount &&
                    meta->partnerIndex == q + 1) {
                    const MetalTimestampSlotMeta *endMeta = &metalPool->slots[q + 1];
                    MetalTimestampInterval firstIntervals[2];
                    MetalTimestampInterval lastIntervals[2];
                    const Uint32 nFirst = METAL_INTERNAL_ExtractPassIntervals(
                        &samples[(size_t)i * 4u], meta->passType, firstIntervals);
                    const Uint32 nLast = METAL_INTERNAL_ExtractPassIntervals(
                        &samples[(size_t)(i + 1) * 4u], endMeta->passType, lastIntervals);
                    if (nFirst == 0 || nLast == 0) {
                        return false;
                    }

                    Uint64 dur = 0;
                    Uint64 anchorEnd = 0;
                    if (meta->interiorCount == 0) {
                        // 2-pass group (e.g. GTAO trace + bilateral): exact active interval union.
                        MetalTimestampInterval combined[4];
                        Uint32 total = 0;
                        for (Uint32 k = 0; k < nFirst; k += 1) {
                            combined[total++] = firstIntervals[k];
                        }
                        for (Uint32 k = 0; k < nLast; k += 1) {
                            combined[total++] = lastIntervals[k];
                        }
                        METAL_INTERNAL_ComputeIntervalUnion(combined, total, &dur, &anchorEnd);
                    } else {
                        // 3+ pass group (e.g. Bloom, SMAA, HiZ, RT denoise): slide Pass 1's early
                        // vertex gap to Fragment start while preserving coalesced interior passes.
                        const Uint64 startTs = METAL_INTERNAL_EffectiveGroupStart(firstIntervals, nFirst);
                        anchorEnd = METAL_INTERNAL_EffectiveGroupEnd(lastIntervals, nLast);
                        dur = (anchorEnd > startTs) ? (anchorEnd - startTs) : 0;
                    }

                    const Uint64 endNS = METAL_INTERNAL_ScaleTimestamp(anchorEnd, scale);
                    const Uint64 durNS = METAL_INTERNAL_ScaleTimestamp(dur, scale);
                    outTimestampsNS[i] = (endNS >= durNS) ? (endNS - durNS) : 0;
                    outTimestampsNS[i + 1] = endNS;
                    i += 2;
                    continue;
                }

                // General / non-adjacent or standalone query slot handling.
                if (meta->kind == METAL_TS_SLOT_SINGLE_BEGIN) {
                    MetalTimestampInterval intervals[2];
                    const Uint32 n = METAL_INTERNAL_ExtractPassIntervals(&samples[(size_t)i * 4u], meta->passType, intervals);
                    if (n == 0) {
                        return false;
                    }
                    Uint64 dur = 0;
                    Uint64 anchorEnd = 0;
                    METAL_INTERNAL_ComputeIntervalUnion(intervals, n, &dur, &anchorEnd);
                    const Uint64 endNS = METAL_INTERNAL_ScaleTimestamp(anchorEnd, scale);
                    const Uint64 durNS = METAL_INTERNAL_ScaleTimestamp(dur, scale);
                    outTimestampsNS[i] = (endNS >= durNS) ? (endNS - durNS) : 0;
                    i += 1;
                    continue;
                }

                if (meta->kind == METAL_TS_SLOT_SINGLE_END) {
                    const Uint32 partner = meta->partnerIndex;
                    const MTLCounterResultTimestamp *partnerSamples = NULL;
                    NSData *partnerData = nil;
                    if (partner >= firstQuery && partner < firstQuery + queryCount) {
                        partnerSamples = &samples[(size_t)(partner - firstQuery) * 4u];
                    } else if (partner < metalPool->header.capacity) {
                        partnerData = [sampleBuffer resolveCounterRange:NSMakeRange((NSUInteger)partner * 4u, 4u)];
                        if (partnerData != nil && partnerData.length >= 4u * sizeof(MTLCounterResultTimestamp)) {
                            partnerSamples = (const MTLCounterResultTimestamp *)partnerData.bytes;
                        }
                    }
                    if (partnerSamples == NULL) {
                        return false;
                    }
                    MetalTimestampInterval intervals[2];
                    const Uint32 n = METAL_INTERNAL_ExtractPassIntervals(partnerSamples, meta->passType, intervals);
                    if (n == 0) {
                        return false;
                    }
                    Uint64 dur = 0;
                    Uint64 anchorEnd = 0;
                    METAL_INTERNAL_ComputeIntervalUnion(intervals, n, &dur, &anchorEnd);
                    outTimestampsNS[i] = METAL_INTERNAL_ScaleTimestamp(anchorEnd, scale);
                    i += 1;
                    continue;
                }

                if (meta->kind == METAL_TS_SLOT_GROUP_BEGIN) {
                    MetalTimestampInterval firstIntervals[2];
                    const Uint32 nFirst = METAL_INTERNAL_ExtractPassIntervals(
                        &samples[(size_t)i * 4u], meta->passType, firstIntervals);
                    if (nFirst == 0) {
                        return false;
                    }
                    const Uint64 startTs = METAL_INTERNAL_EffectiveGroupStart(firstIntervals, nFirst);
                    outTimestampsNS[i] = METAL_INTERNAL_ScaleTimestamp(startTs, scale);
                    i += 1;
                    continue;
                }

                if (meta->kind == METAL_TS_SLOT_GROUP_END) {
                    MetalTimestampInterval lastIntervals[2];
                    const Uint32 nLast = METAL_INTERNAL_ExtractPassIntervals(
                        &samples[(size_t)i * 4u], meta->passType, lastIntervals);
                    if (nLast == 0) {
                        return false;
                    }
                    const Uint64 endTs = METAL_INTERNAL_EffectiveGroupEnd(lastIntervals, nLast);
                    outTimestampsNS[i] = METAL_INTERNAL_ScaleTimestamp(endTs, scale);
                    i += 1;
                    continue;
                }

                // Standalone point timestamp (METAL_WriteTimestamp) or raw slot.
                const Uint64 ts = samples[(size_t)i * 4u].timestamp;
                if (!METAL_INTERNAL_IsValidTimestamp(ts)) {
                    return false;
                }
                outTimestampsNS[i] = METAL_INTERNAL_ScaleTimestamp(ts, scale);
                i += 1;
            }
            return true;
        }
        return false;
    }
}

// Window and Swapchain Management

static MetalWindowData *METAL_INTERNAL_FetchWindowData(SDL_Window *window)
{
    SDL_PropertiesID properties = SDL_GetWindowProperties(window);
    return (MetalWindowData *)SDL_GetPointerProperty(properties, WINDOW_PROPERTY_DATA, NULL);
}

static bool METAL_SupportsSwapchainComposition(
    SDL_GPURenderer *driverData,
    SDL_Window *window,
    SDL_GPUSwapchainComposition swapchainComposition)
{
#ifndef SDL_PLATFORM_MACOS
    if (swapchainComposition == SDL_GPU_SWAPCHAINCOMPOSITION_HDR10_ST2084) {
        return false;
    }
#endif

    if (@available(macOS 11.0, *)) {
        return true;
    } else {
        return swapchainComposition != SDL_GPU_SWAPCHAINCOMPOSITION_HDR10_ST2084;
    }
}

// This function assumes that it's called from within an autorelease pool
static bool METAL_INTERNAL_CreateSwapchain(
    MetalRenderer *renderer,
    MetalWindowData *windowData,
    SDL_GPUSwapchainComposition swapchainComposition,
    SDL_GPUPresentMode presentMode)
{
    CGColorSpaceRef colorspace;
    CGSize drawableSize;

    windowData->view = SDL_Metal_CreateView(windowData->window);
    windowData->drawable = nil;
    windowData->presentMode = SDL_GPU_PRESENTMODE_VSYNC;
    windowData->frameCounter = 0;

    for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; i += 1) {
        windowData->inFlightFences[i] = NULL;
    }

    windowData->layer = (__bridge CAMetalLayer *)(SDL_Metal_GetLayer(windowData->view));
    windowData->layer.device = renderer->device;
#ifdef SDL_PLATFORM_MACOS
    if (@available(macOS 10.13, *)) {
        windowData->layer.displaySyncEnabled = (presentMode != SDL_GPU_PRESENTMODE_IMMEDIATE);
        windowData->presentMode = presentMode;
    }
#endif
    windowData->layer.pixelFormat = SDLToMetal_TextureFormat(SwapchainCompositionToFormat[swapchainComposition]);
#ifndef SDL_PLATFORM_TVOS
    if (@available(iOS 16.0, *)) {
        windowData->layer.wantsExtendedDynamicRangeContent = (swapchainComposition != SDL_GPU_SWAPCHAINCOMPOSITION_SDR);
    }
#endif

    colorspace = CGColorSpaceCreateWithName(SwapchainCompositionToColorSpace[swapchainComposition]);
    windowData->layer.colorspace = colorspace;
    CGColorSpaceRelease(colorspace);

    windowData->texture.handle = nil; // This will be set in AcquireSwapchainTexture.

    // Precache blit pipelines for the swapchain format
    for (Uint32 i = 0; i < 4; i += 1) {
        SDL_GPU_FetchBlitPipeline(
            renderer->sdlGPUDevice,
            (SDL_GPUTextureType)i,
            SwapchainCompositionToFormat[swapchainComposition],
            renderer->blitVertexShader,
            renderer->blitFrom2DShader,
            renderer->blitFrom2DArrayShader,
            renderer->blitFrom3DShader,
            renderer->blitFromCubeShader,
            renderer->blitFromCubeArrayShader,
            &renderer->blitPipelines,
            &renderer->blitPipelineCount,
            &renderer->blitPipelineCapacity);
    }

    // Set up the texture container
    SDL_zero(windowData->textureContainer);
    windowData->textureContainer.canBeCycled = 0;
    windowData->textureContainer.activeTexture = &windowData->texture;
    windowData->textureContainer.textureCapacity = 1;
    SDL_GPU_InitTextureBacking(&windowData->textureContainer.header, false);
    windowData->textureContainer.header.info.format = SwapchainCompositionToFormat[swapchainComposition];
    windowData->textureContainer.header.info.num_levels = 1;
    windowData->textureContainer.header.info.layer_count_or_depth = 1;
    windowData->textureContainer.header.info.type = SDL_GPU_TEXTURETYPE_2D;
    windowData->textureContainer.header.info.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;

    drawableSize = windowData->layer.drawableSize;
    windowData->textureContainer.header.info.width = (Uint32)drawableSize.width;
    windowData->textureContainer.header.info.height = (Uint32)drawableSize.height;

    return true;
}

static bool METAL_SupportsPresentMode(
    SDL_GPURenderer *driverData,
    SDL_Window *window,
    SDL_GPUPresentMode presentMode)
{
    switch (presentMode) {
#ifdef SDL_PLATFORM_MACOS
    case SDL_GPU_PRESENTMODE_IMMEDIATE:
#endif
    case SDL_GPU_PRESENTMODE_VSYNC:
        return true;
    default:
        return false;
    }
}

static bool METAL_ClaimWindow(
    SDL_GPURenderer *driverData,
    SDL_Window *window)
{
    @autoreleasepool {
        MetalRenderer *renderer = (MetalRenderer *)driverData;
        MetalWindowData *windowData = METAL_INTERNAL_FetchWindowData(window);

        if (windowData == NULL) {
            windowData = (MetalWindowData *)SDL_calloc(1, sizeof(MetalWindowData));
            windowData->window = window;
            windowData->renderer = renderer;
            windowData->refcount = 1;

            if (METAL_INTERNAL_CreateSwapchain(renderer, windowData, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, SDL_GPU_PRESENTMODE_VSYNC)) {
                SDL_SetPointerProperty(SDL_GetWindowProperties(window), WINDOW_PROPERTY_DATA, windowData);

                SDL_LockMutex(renderer->windowLock);

                if (renderer->claimedWindowCount >= renderer->claimedWindowCapacity) {
                    renderer->claimedWindowCapacity *= 2;
                    renderer->claimedWindows = SDL_realloc(
                        renderer->claimedWindows,
                        renderer->claimedWindowCapacity * sizeof(MetalWindowData *));
                }
                renderer->claimedWindows[renderer->claimedWindowCount] = windowData;
                renderer->claimedWindowCount += 1;

                SDL_UnlockMutex(renderer->windowLock);

                return true;
            } else {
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
}

static void METAL_ReleaseWindow(
    SDL_GPURenderer *driverData,
    SDL_Window *window)
{
    @autoreleasepool {
        MetalRenderer *renderer = (MetalRenderer *)driverData;
        MetalWindowData *windowData = METAL_INTERNAL_FetchWindowData(window);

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

        METAL_Wait(driverData);
        SDL_Metal_DestroyView(windowData->view);
        for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; i += 1) {
            if (windowData->inFlightFences[i] != NULL) {
                METAL_ReleaseFence(
                    (SDL_GPURenderer *)renderer,
                    windowData->inFlightFences[i]);
            }
        }

        SDL_LockMutex(renderer->windowLock);
        for (Uint32 i = 0; i < renderer->claimedWindowCount; i += 1) {
            if (renderer->claimedWindows[i]->window == window) {
                renderer->claimedWindows[i] = renderer->claimedWindows[renderer->claimedWindowCount - 1];
                renderer->claimedWindowCount -= 1;
                break;
            }
        }
        SDL_UnlockMutex(renderer->windowLock);

        windowData->layer = nil;
        windowData->drawable = nil;
        windowData->texture.handle = nil;

        SDL_free(windowData);

        SDL_ClearProperty(SDL_GetWindowProperties(window), WINDOW_PROPERTY_DATA);
    }
}

static bool METAL_WaitForSwapchain(
    SDL_GPURenderer *driverData,
    SDL_Window *window)
{
    @autoreleasepool {
        MetalRenderer *renderer = (MetalRenderer *)driverData;
        MetalWindowData *windowData = METAL_INTERNAL_FetchWindowData(window);

        if (windowData == NULL) {
            SET_STRING_ERROR_AND_RETURN("Cannot wait for a swapchain from an unclaimed window!", false);
        }

        if (windowData->inFlightFences[windowData->frameCounter] != NULL) {
            if (!METAL_WaitForFences(
                driverData,
                true,
                &windowData->inFlightFences[windowData->frameCounter],
                1)) {
                return false;
            }
        }

        return true;
    }
}

static bool METAL_INTERNAL_AcquireSwapchainTexture(
    bool block,
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_Window *window,
    SDL_GPUTexture **texture,
    Uint32 *swapchainTextureWidth,
    Uint32 *swapchainTextureHeight)
{
    @autoreleasepool {
        MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
        MetalRenderer *renderer = metalCommandBuffer->renderer;
        MetalWindowData *windowData;
        CGSize drawableSize;

        *texture = NULL;
        if (swapchainTextureWidth) {
            *swapchainTextureWidth = 0;
        }
        if (swapchainTextureHeight) {
            *swapchainTextureHeight = 0;
        }

        windowData = METAL_INTERNAL_FetchWindowData(window);
        if (windowData == NULL) {
            SET_STRING_ERROR_AND_RETURN("Window is not claimed by this SDL_GPUDevice", false);
        }

        // Update the window size
        drawableSize = windowData->layer.drawableSize;
        windowData->textureContainer.header.info.width = (Uint32)drawableSize.width;
        windowData->textureContainer.header.info.height = (Uint32)drawableSize.height;

        if (windowData->inFlightFences[windowData->frameCounter] != NULL) {
            if (block) {
                // If we are blocking, just wait for the fence!
                if (!METAL_WaitForFences(
                    (SDL_GPURenderer *)renderer,
                    true,
                    &windowData->inFlightFences[windowData->frameCounter],
                    1)) {
                    return false;
                }
            } else {
                // If we are not blocking and the least recent fence is not signaled,
                // return true to indicate that there is no error but rendering should be skipped.
                if (!METAL_QueryFence(
                        (SDL_GPURenderer *)metalCommandBuffer->renderer,
                        windowData->inFlightFences[windowData->frameCounter])) {
                    return true;
                }
            }

            METAL_ReleaseFence(
                (SDL_GPURenderer *)metalCommandBuffer->renderer,
                windowData->inFlightFences[windowData->frameCounter]);

            windowData->inFlightFences[windowData->frameCounter] = NULL;
        }

        // Get the drawable and its underlying texture
        windowData->drawable = [windowData->layer nextDrawable];
        if (windowData->drawable == nil) {
            // This can time out, e.g. when the window is hidden or occluded.
            // Return true to indicate that there is no error but rendering should be skipped.
            return true;
        }
        windowData->texture.handle = [windowData->drawable texture];

        // Set up presentation
        if (metalCommandBuffer->windowDataCount == metalCommandBuffer->windowDataCapacity) {
            metalCommandBuffer->windowDataCapacity += 1;
            metalCommandBuffer->windowDatas = SDL_realloc(
                metalCommandBuffer->windowDatas,
                metalCommandBuffer->windowDataCapacity * sizeof(MetalWindowData *));
        }
        metalCommandBuffer->windowDatas[metalCommandBuffer->windowDataCount] = windowData;
        metalCommandBuffer->windowDataCount += 1;

        // Return the swapchain texture
        *texture = (SDL_GPUTexture *)&windowData->textureContainer;
        if (swapchainTextureWidth) {
            *swapchainTextureWidth = (Uint32)drawableSize.width;
        }
        if (swapchainTextureHeight) {
            *swapchainTextureHeight = (Uint32)drawableSize.height;
        }
        return true;
    }
}

static bool METAL_AcquireSwapchainTexture(
    SDL_GPUCommandBuffer *command_buffer,
    SDL_Window *window,
    SDL_GPUTexture **swapchain_texture,
    Uint32 *swapchain_texture_width,
    Uint32 *swapchain_texture_height
) {
    return METAL_INTERNAL_AcquireSwapchainTexture(
        false,
        command_buffer,
        window,
        swapchain_texture,
        swapchain_texture_width,
        swapchain_texture_height);
}

static bool METAL_WaitAndAcquireSwapchainTexture(
    SDL_GPUCommandBuffer *command_buffer,
    SDL_Window *window,
    SDL_GPUTexture **swapchain_texture,
    Uint32 *swapchain_texture_width,
    Uint32 *swapchain_texture_height
) {
    return METAL_INTERNAL_AcquireSwapchainTexture(
        true,
        command_buffer,
        window,
        swapchain_texture,
        swapchain_texture_width,
        swapchain_texture_height);
}

static SDL_GPUTextureFormat METAL_GetSwapchainTextureFormat(
    SDL_GPURenderer *driverData,
    SDL_Window *window)
{
    MetalRenderer *renderer = (MetalRenderer *)driverData;
    MetalWindowData *windowData = METAL_INTERNAL_FetchWindowData(window);

    if (windowData == NULL) {
        SET_STRING_ERROR_AND_RETURN("Cannot get swapchain format, window has not been claimed", SDL_GPU_TEXTUREFORMAT_INVALID);
    }

    return windowData->textureContainer.header.info.format;
}

static SDL_GPUSwapchainTransform METAL_GetSwapchainTransform(
    SDL_GPURenderer *driverData,
    SDL_Window *window)
{
    MetalRenderer *renderer = (MetalRenderer *)driverData;
    MetalWindowData *windowData = METAL_INTERNAL_FetchWindowData(window);

    if (windowData == NULL) {
        SET_STRING_ERROR_AND_RETURN("Cannot get swapchain transform, window has not been claimed", SDL_GPU_SWAPCHAINTRANSFORM_IDENTITY);
    }

    return SDL_GPU_SWAPCHAINTRANSFORM_IDENTITY;
}

static bool METAL_SetSwapchainParameters(
    SDL_GPURenderer *driverData,
    SDL_Window *window,
    SDL_GPUSwapchainComposition swapchainComposition,
    SDL_GPUPresentMode presentMode)
{
    @autoreleasepool {
        MetalRenderer *renderer = (MetalRenderer *)driverData;
        MetalWindowData *windowData = METAL_INTERNAL_FetchWindowData(window);
        CGColorSpaceRef colorspace;

        if (windowData == NULL) {
            SET_STRING_ERROR_AND_RETURN("Cannot set swapchain parameters, window has not been claimed!", false);
        }

        if (!METAL_SupportsSwapchainComposition(driverData, window, swapchainComposition)) {
            SET_STRING_ERROR_AND_RETURN("Swapchain composition not supported", false);
        }

        if (!METAL_SupportsPresentMode(driverData, window, presentMode)) {
            SET_STRING_ERROR_AND_RETURN("Present mode not supported", false);
        }

        METAL_Wait(driverData);

        windowData->presentMode = SDL_GPU_PRESENTMODE_VSYNC;

#ifdef SDL_PLATFORM_MACOS
        if (@available(macOS 10.13, *)) {
            windowData->layer.displaySyncEnabled = (presentMode != SDL_GPU_PRESENTMODE_IMMEDIATE);
            windowData->presentMode = presentMode;
        }
#endif
        windowData->layer.pixelFormat = SDLToMetal_TextureFormat(SwapchainCompositionToFormat[swapchainComposition]);
#ifndef SDL_PLATFORM_TVOS
        if (@available(iOS 16.0, *)) {
            windowData->layer.wantsExtendedDynamicRangeContent = (swapchainComposition != SDL_GPU_SWAPCHAINCOMPOSITION_SDR);
        }
#endif

        colorspace = CGColorSpaceCreateWithName(SwapchainCompositionToColorSpace[swapchainComposition]);
        windowData->layer.colorspace = colorspace;
        CGColorSpaceRelease(colorspace);

        windowData->textureContainer.header.info.format = SwapchainCompositionToFormat[swapchainComposition];

        return true;
    }
}

static bool METAL_SetAllowedFramesInFlight(
    SDL_GPURenderer *driverData,
    Uint32 allowedFramesInFlight)
{
    @autoreleasepool {
        MetalRenderer *renderer = (MetalRenderer *)driverData;

        if (!METAL_Wait(driverData)) {
            return false;
        }

        renderer->allowedFramesInFlight = allowedFramesInFlight;
        return true;
    }
}

// Submission

static bool METAL_INTERNAL_Submit(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUFence **fence)
{
    @autoreleasepool {
        MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
        MetalRenderer *renderer = metalCommandBuffer->renderer;
        id<MTLCommandBuffer> handle = metalCommandBuffer->handle;
        NSMutableArray<id<CAMetalDrawable>> *transactionDrawables = nil;

        SDL_LockMutex(renderer->submitLock);

        if (!METAL_INTERNAL_AcquireFence(renderer, metalCommandBuffer)) {
            SDL_GPU_ClearPreSubmitCallbacks(commandBuffer);
            METAL_INTERNAL_ClearExternalPresents(metalCommandBuffer);
            SDL_UnlockMutex(renderer->submitLock);
            return false;
        }

        if (@available(macOS 10.15, iOS 10.3, tvOS 10.3, *)) {
            if (renderer->lastSubmittedCommandBuffer != nil &&
                renderer->lastSubmittedCommandBuffer.status == MTLCommandBufferStatusCompleted) {
                const CFTimeInterval prevEnd = renderer->lastSubmittedCommandBuffer.GPUEndTime;
                if (prevEnd > 0.0) {
                    renderer->lastSubmittedGpuEnd = prevEnd;
                }
                renderer->lastSubmittedCommandBuffer = nil;
            }
            if (metalCommandBuffer->timingEnabled) {
                metalCommandBuffer->fence->prevCommandBuffer = renderer->lastSubmittedCommandBuffer;
                metalCommandBuffer->fence->prevGpuEnd = renderer->lastSubmittedGpuEnd;
            }
            renderer->lastSubmittedCommandBuffer = handle;
            renderer->lastSubmittedGpuEnd = 0.0;
        }

        // Give the caller its own reference while submitLock is held, another
        // thread could recycle this command buffer as soon as the lock is released.
        if (fence) {
            (void)SDL_AtomicIncRef(&metalCommandBuffer->fence->referenceCount);
            *fence = (SDL_GPUFence *)metalCommandBuffer->fence;
        }

        // Enqueue present requests, if applicable
        for (Uint32 i = 0; i < metalCommandBuffer->windowDataCount; i += 1) {
            MetalWindowData *windowData = metalCommandBuffer->windowDatas[i];
            BOOL presentWithTransaction = NO;
            if (SDL_IsWindowLiveResizing(windowData->window) && SDL_IsMainThread()) {
                // During a live resize we render synchronously from the window
                // resize, so present with the Core Animation transaction to have
                // the new frame show up in the same update as the new window size.
                presentWithTransaction = YES;
            }
            if (windowData->layer.presentsWithTransaction != presentWithTransaction) {
                windowData->layer.presentsWithTransaction = presentWithTransaction;
            }
            if (presentWithTransaction) {
                // Presented after commit, below
                if (!transactionDrawables) {
                    transactionDrawables = [NSMutableArray array];
                }
                [transactionDrawables addObject:windowData->drawable];
            } else {
                [handle presentDrawable:windowData->drawable];
            }
            windowData->drawable = nil;

            windowData->inFlightFences[windowData->frameCounter] = (SDL_GPUFence *)metalCommandBuffer->fence;

            (void)SDL_AtomicIncRef(&metalCommandBuffer->fence->referenceCount);

            windowData->frameCounter = (windowData->frameCounter + 1) % renderer->allowedFramesInFlight;
        }

        // Run pre-submit callbacks immediately before presenting external drawables and committing
        SDL_GPU_RunPreSubmitCallbacks(commandBuffer);

        // Present externally queued Metal drawables
        for (Uint32 i = 0; i < metalCommandBuffer->externalDrawableCount; i += 1) {
            id<MTLDrawable> extDrawable = (__bridge_transfer id<MTLDrawable>)metalCommandBuffer->externalDrawables[i];
            metalCommandBuffer->externalDrawables[i] = NULL;
            if (extDrawable != nil) {
                [handle presentDrawable:extDrawable];
            }
        }
        metalCommandBuffer->externalDrawableCount = 0;

        // Run Metal-specific present hooks (e.g. visionOS CompositorServices cp_drawable_encode_present)
        Uint32 presentCallbackCount = metalCommandBuffer->metalPresentCallbackCount;
        metalCommandBuffer->metalPresentCallbackCount = 0;
        for (Uint32 i = 0; i < presentCallbackCount; i += 1) {
            metalCommandBuffer->metalPresentCallbacks[i].callback(
                commandBuffer,
                (__bridge void *)handle,
                metalCommandBuffer->metalPresentCallbacks[i].userdata);
        }

        // Submit the command buffer
        [handle commit];
        metalCommandBuffer->handle = nil;

        // Mark the command buffer as submitted
        if (renderer->submittedCommandBufferCount >= renderer->submittedCommandBufferCapacity) {
            renderer->submittedCommandBufferCapacity = renderer->submittedCommandBufferCount + 1;

            renderer->submittedCommandBuffers = SDL_realloc(
                renderer->submittedCommandBuffers,
                sizeof(MetalCommandBuffer *) * renderer->submittedCommandBufferCapacity);
        }
        renderer->submittedCommandBuffers[renderer->submittedCommandBufferCount] = metalCommandBuffer;
        renderer->submittedCommandBufferCount += 1;

        // Check if we can perform any cleanups
        for (Sint32 i = renderer->submittedCommandBufferCount - 1; i >= 0; i -= 1) {
            if (METAL_INTERNAL_IsFenceFinished(renderer->submittedCommandBuffers[i]->fence)) {
                METAL_INTERNAL_CleanCommandBuffer(
                    renderer,
                    renderer->submittedCommandBuffers[i],
                    false);
            }
        }

        METAL_INTERNAL_PerformPendingDestroys(renderer);

        SDL_UnlockMutex(renderer->submitLock);

        if (transactionDrawables) {
            // The drawable has to be presented after the work is scheduled,
            // so it's part of the current Core Animation transaction.
            [handle waitUntilScheduled];
            for (id<CAMetalDrawable> drawable in transactionDrawables) {
                [drawable present];
            }
        }

        return true;
    }
}

static bool METAL_Submit(
    SDL_GPUCommandBuffer *commandBuffer)
{
    return METAL_INTERNAL_Submit(commandBuffer, NULL);
}

static SDL_GPUFence *METAL_SubmitAndAcquireFence(
    SDL_GPUCommandBuffer *commandBuffer)
{
    SDL_GPUFence *fence = NULL;
    if (!METAL_INTERNAL_Submit(commandBuffer, &fence)) {
        return NULL;
    }
    return fence;
}

static bool METAL_Cancel(
    SDL_GPUCommandBuffer *commandBuffer)
{
    MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
    MetalRenderer *renderer = metalCommandBuffer->renderer;

    SDL_LockMutex(renderer->submitLock);
    METAL_INTERNAL_CleanCommandBuffer(renderer, metalCommandBuffer, true);
    SDL_UnlockMutex(renderer->submitLock);

    return true;
}

static void *METAL_GetMetalCommandBuffer(
    SDL_GPUCommandBuffer *commandBuffer)
{
    MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
    if (metalCommandBuffer->handle == nil) {
        SDL_SetError("Metal command buffer is no longer active");
        return NULL;
    }
    return (__bridge void *)metalCommandBuffer->handle;
}

static bool METAL_PresentMetalDrawable(
    SDL_GPUCommandBuffer *commandBuffer,
    void *mtlDrawable)
{
    @autoreleasepool {
        MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
        if (metalCommandBuffer->handle == nil) {
            SDL_SetError("Metal command buffer is no longer active");
            return false;
        }

        if (metalCommandBuffer->externalDrawableCount == metalCommandBuffer->externalDrawableCapacity) {
            Uint32 newCapacity = metalCommandBuffer->externalDrawableCapacity > 0
                ? metalCommandBuffer->externalDrawableCapacity * 2
                : 4;
            CFTypeRef *newDrawables = (CFTypeRef *)SDL_realloc(
                metalCommandBuffer->externalDrawables,
                newCapacity * sizeof(CFTypeRef));
            if (newDrawables == NULL) {
                return false;
            }
            metalCommandBuffer->externalDrawables = newDrawables;
            metalCommandBuffer->externalDrawableCapacity = newCapacity;
        }

        id<MTLDrawable> drawable = (__bridge id<MTLDrawable>)mtlDrawable;
        metalCommandBuffer->externalDrawables[metalCommandBuffer->externalDrawableCount] = CFBridgingRetain(drawable);
        metalCommandBuffer->externalDrawableCount += 1;
        return true;
    }
}

static bool METAL_AddMetalDrawablePresentCallback(
    SDL_GPUCommandBuffer *commandBuffer,
    SDL_GPUMetalPresentCallback callback,
    void *userdata)
{
    MetalCommandBuffer *metalCommandBuffer = (MetalCommandBuffer *)commandBuffer;
    if (metalCommandBuffer->handle == nil) {
        SDL_SetError("Metal command buffer is no longer active");
        return false;
    }

    if (metalCommandBuffer->metalPresentCallbackCount == metalCommandBuffer->metalPresentCallbackCapacity) {
        Uint32 newCapacity = metalCommandBuffer->metalPresentCallbackCapacity > 0
            ? metalCommandBuffer->metalPresentCallbackCapacity * 2
            : 4;
        MetalPresentCallbackEntry *newEntries = (MetalPresentCallbackEntry *)SDL_realloc(
            metalCommandBuffer->metalPresentCallbacks,
            newCapacity * sizeof(MetalPresentCallbackEntry));
        if (newEntries == NULL) {
            return false;
        }
        metalCommandBuffer->metalPresentCallbacks = newEntries;
        metalCommandBuffer->metalPresentCallbackCapacity = newCapacity;
    }

    metalCommandBuffer->metalPresentCallbacks[metalCommandBuffer->metalPresentCallbackCount].callback = callback;
    metalCommandBuffer->metalPresentCallbacks[metalCommandBuffer->metalPresentCallbackCount].userdata = userdata;
    metalCommandBuffer->metalPresentCallbackCount += 1;
    return true;
}

static bool METAL_Wait(
    SDL_GPURenderer *driverData)
{
    @autoreleasepool {
        MetalRenderer *renderer = (MetalRenderer *)driverData;
        MetalCommandBuffer *commandBuffer;

        /*
         * Wait for all submitted command buffers to complete.
         * Sort of equivalent to vkDeviceWaitIdle.
         */
        for (Uint32 i = 0; i < renderer->submittedCommandBufferCount; i += 1) {
            SDL_GPUFence *opaqueFence = (SDL_GPUFence *)renderer->submittedCommandBuffers[i]->fence;
            METAL_WaitForFences(driverData, true, &opaqueFence, 1);
        }

        SDL_LockMutex(renderer->submitLock);

        for (Sint32 i = renderer->submittedCommandBufferCount - 1; i >= 0; i -= 1) {
            commandBuffer = renderer->submittedCommandBuffers[i];
            METAL_INTERNAL_CleanCommandBuffer(renderer, commandBuffer, false);
        }

        METAL_INTERNAL_PerformPendingDestroys(renderer);

        SDL_UnlockMutex(renderer->submitLock);

        return true;
    }
}

static float METAL_GetTimestampFrequency(SDL_GPURenderer *driverData)
{
    return ((MetalRenderer *)driverData)->timestampPeriod;
}

// Format Info

// FIXME: Check simultaneous read-write support
static bool METAL_SupportsTextureFormat(
    SDL_GPURenderer *driverData,
    SDL_GPUTextureFormat format,
    SDL_GPUTextureType type,
    SDL_GPUTextureUsageFlags usage)
{
    @autoreleasepool {
        MetalRenderer *renderer = (MetalRenderer *)driverData;

        // Only depth textures can be used as... depth textures
        if ((usage & SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET)) {
            if (!IsDepthFormat(format)) {
                return false;
            }
        }

        // Cube arrays are not supported on older iOS devices
        if (type == SDL_GPU_TEXTURETYPE_CUBE_ARRAY) {
#ifdef SDL_PLATFORM_MACOS
            return true;
#else
            if (@available(iOS 13.0, tvOS 13.0, *)) {
                if (!([renderer->device supportsFamily:MTLGPUFamilyCommon2] ||
                      [renderer->device supportsFamily:MTLGPUFamilyApple4])) {
                    return false;
                }
            } else {
                return false;
            }
#endif
        }

        switch (format) {
        // Apple GPU exclusive
        case SDL_GPU_TEXTUREFORMAT_B5G6R5_UNORM:
        case SDL_GPU_TEXTUREFORMAT_B5G5R5A1_UNORM:
        case SDL_GPU_TEXTUREFORMAT_B4G4R4A4_UNORM:
            if (@available(macOS 10.15, iOS 13.0, tvOS 13.0, *)) {
                return [renderer->device supportsFamily:MTLGPUFamilyApple1];
            } else {
                return false;
            }

        // Requires BC compression support
        case SDL_GPU_TEXTUREFORMAT_BC1_RGBA_UNORM:
        case SDL_GPU_TEXTUREFORMAT_BC2_RGBA_UNORM:
        case SDL_GPU_TEXTUREFORMAT_BC3_RGBA_UNORM:
        case SDL_GPU_TEXTUREFORMAT_BC4_R_UNORM:
        case SDL_GPU_TEXTUREFORMAT_BC5_RG_UNORM:
        case SDL_GPU_TEXTUREFORMAT_BC7_RGBA_UNORM:
        case SDL_GPU_TEXTUREFORMAT_BC6H_RGB_FLOAT:
        case SDL_GPU_TEXTUREFORMAT_BC6H_RGB_UFLOAT:
        case SDL_GPU_TEXTUREFORMAT_BC1_RGBA_UNORM_SRGB:
        case SDL_GPU_TEXTUREFORMAT_BC2_RGBA_UNORM_SRGB:
        case SDL_GPU_TEXTUREFORMAT_BC3_RGBA_UNORM_SRGB:
        case SDL_GPU_TEXTUREFORMAT_BC7_RGBA_UNORM_SRGB:
            if (@available(iOS 16.4, tvOS 16.4, *)) {
                if (usage & SDL_GPU_TEXTUREUSAGE_COLOR_TARGET) {
                    return false;
                }
                if (@available(macOS 11.0, *)) {
                    return [renderer->device supportsBCTextureCompression];
                } else {
                    return true;
                }
            } else {
                return false;
            }

        // Requires D24S8 support
        case SDL_GPU_TEXTUREFORMAT_D24_UNORM:
        case SDL_GPU_TEXTUREFORMAT_D24_UNORM_S8_UINT:
#ifdef SDL_PLATFORM_MACOS
            return [renderer->device isDepth24Stencil8PixelFormatSupported];
#else
            return false;
#endif

        case SDL_GPU_TEXTUREFORMAT_D16_UNORM:
            if (@available(macOS 10.12, iOS 13.0, tvOS 13.0, *)) {
                return true;
            } else {
                return false;
            }

        case SDL_GPU_TEXTUREFORMAT_ASTC_4x4_UNORM:
        case SDL_GPU_TEXTUREFORMAT_ASTC_5x4_UNORM:
        case SDL_GPU_TEXTUREFORMAT_ASTC_5x5_UNORM:
        case SDL_GPU_TEXTUREFORMAT_ASTC_6x5_UNORM:
        case SDL_GPU_TEXTUREFORMAT_ASTC_6x6_UNORM:
        case SDL_GPU_TEXTUREFORMAT_ASTC_8x5_UNORM:
        case SDL_GPU_TEXTUREFORMAT_ASTC_8x6_UNORM:
        case SDL_GPU_TEXTUREFORMAT_ASTC_8x8_UNORM:
        case SDL_GPU_TEXTUREFORMAT_ASTC_10x5_UNORM:
        case SDL_GPU_TEXTUREFORMAT_ASTC_10x6_UNORM:
        case SDL_GPU_TEXTUREFORMAT_ASTC_10x8_UNORM:
        case SDL_GPU_TEXTUREFORMAT_ASTC_10x10_UNORM:
        case SDL_GPU_TEXTUREFORMAT_ASTC_12x10_UNORM:
        case SDL_GPU_TEXTUREFORMAT_ASTC_12x12_UNORM:
        case SDL_GPU_TEXTUREFORMAT_ASTC_4x4_UNORM_SRGB:
        case SDL_GPU_TEXTUREFORMAT_ASTC_5x4_UNORM_SRGB:
        case SDL_GPU_TEXTUREFORMAT_ASTC_5x5_UNORM_SRGB:
        case SDL_GPU_TEXTUREFORMAT_ASTC_6x5_UNORM_SRGB:
        case SDL_GPU_TEXTUREFORMAT_ASTC_6x6_UNORM_SRGB:
        case SDL_GPU_TEXTUREFORMAT_ASTC_8x5_UNORM_SRGB:
        case SDL_GPU_TEXTUREFORMAT_ASTC_8x6_UNORM_SRGB:
        case SDL_GPU_TEXTUREFORMAT_ASTC_8x8_UNORM_SRGB:
        case SDL_GPU_TEXTUREFORMAT_ASTC_10x5_UNORM_SRGB:
        case SDL_GPU_TEXTUREFORMAT_ASTC_10x6_UNORM_SRGB:
        case SDL_GPU_TEXTUREFORMAT_ASTC_10x8_UNORM_SRGB:
        case SDL_GPU_TEXTUREFORMAT_ASTC_10x10_UNORM_SRGB:
        case SDL_GPU_TEXTUREFORMAT_ASTC_12x10_UNORM_SRGB:
        case SDL_GPU_TEXTUREFORMAT_ASTC_12x12_UNORM_SRGB:
#ifdef SDL_PLATFORM_MACOS
            if (@available(macOS 11.0, *)) {
                return [renderer->device supportsFamily:MTLGPUFamilyApple7];
            } else {
                return false;
            }
#else
            return true;
#endif
        case SDL_GPU_TEXTUREFORMAT_ASTC_4x4_FLOAT:
        case SDL_GPU_TEXTUREFORMAT_ASTC_5x4_FLOAT:
        case SDL_GPU_TEXTUREFORMAT_ASTC_5x5_FLOAT:
        case SDL_GPU_TEXTUREFORMAT_ASTC_6x5_FLOAT:
        case SDL_GPU_TEXTUREFORMAT_ASTC_6x6_FLOAT:
        case SDL_GPU_TEXTUREFORMAT_ASTC_8x5_FLOAT:
        case SDL_GPU_TEXTUREFORMAT_ASTC_8x6_FLOAT:
        case SDL_GPU_TEXTUREFORMAT_ASTC_8x8_FLOAT:
        case SDL_GPU_TEXTUREFORMAT_ASTC_10x5_FLOAT:
        case SDL_GPU_TEXTUREFORMAT_ASTC_10x6_FLOAT:
        case SDL_GPU_TEXTUREFORMAT_ASTC_10x8_FLOAT:
        case SDL_GPU_TEXTUREFORMAT_ASTC_10x10_FLOAT:
        case SDL_GPU_TEXTUREFORMAT_ASTC_12x10_FLOAT:
        case SDL_GPU_TEXTUREFORMAT_ASTC_12x12_FLOAT:
#ifdef SDL_PLATFORM_MACOS
            if (@available(macOS 11.0, *)) {
                return [renderer->device supportsFamily:MTLGPUFamilyApple7];
            } else {
                return false;
            }
#else
            if (@available(iOS 13.0, tvOS 13.0, *)) {
                return [renderer->device supportsFamily:MTLGPUFamilyApple6];
            } else {
                return false;
            }
#endif
        default:
            return true;
        }
    }
}

// Device Creation

#ifdef HAVE_GPU_OPENXR
static bool METAL_INTERNAL_SearchForOpenXrGpuExtension(XrExtensionProperties *found_extension)
{
    Uint32 i, extension_count;
    XrResult result;
    XrExtensionProperties *extension_properties;

    if (xrEnumerateInstanceExtensionProperties == NULL) {
        return false;
    }

    result = xrEnumerateInstanceExtensionProperties(NULL, 0, &extension_count, NULL);
    if (result != XR_SUCCESS || extension_count == 0) {
        return false;
    }

    extension_properties = SDL_calloc(extension_count, sizeof(XrExtensionProperties));
    if (extension_properties == NULL) {
        return false;
    }
    for (i = 0; i < extension_count; i += 1) {
        extension_properties[i].type = XR_TYPE_EXTENSION_PROPERTIES;
    }

    result = xrEnumerateInstanceExtensionProperties(NULL, extension_count, &extension_count, extension_properties);
    if (result != XR_SUCCESS) {
        SDL_free(extension_properties);
        return false;
    }

    for (i = 0; i < extension_count; i += 1) {
        if (SDL_strcmp(extension_properties[i].extensionName, XR_KHR_METAL_ENABLE_EXTENSION_NAME) == 0) {
            *found_extension = extension_properties[i];
            SDL_free(extension_properties);
            return true;
        }
    }

    SDL_free(extension_properties);
    return false;
}

static XrResult METAL_INTERNAL_GetXrMetalDevice(
    XrInstance instance,
    XrSystemId systemId,
    id<MTLDevice> *outDevice)
{
    XrResult xrResult;
    PFN_xrGetMetalGraphicsRequirementsKHR xrGetMetalGraphicsRequirementsKHR = NULL;

    xrResult = xrGetInstanceProcAddr(
        instance,
        "xrGetMetalGraphicsRequirementsKHR",
        (PFN_xrVoidFunction *)&xrGetMetalGraphicsRequirementsKHR);
    if (xrResult != XR_SUCCESS || xrGetMetalGraphicsRequirementsKHR == NULL) {
        SDL_LogDebug(SDL_LOG_CATEGORY_GPU, "Failed to load xrGetMetalGraphicsRequirementsKHR");
        return (xrResult != XR_SUCCESS) ? xrResult : XR_ERROR_FUNCTION_UNSUPPORTED;
    }

    XrGraphicsRequirementsMetalKHR graphicsRequirements;
    SDL_zero(graphicsRequirements);
    graphicsRequirements.type = XR_TYPE_GRAPHICS_REQUIREMENTS_METAL_KHR;

    xrResult = xrGetMetalGraphicsRequirementsKHR(instance, systemId, &graphicsRequirements);
    if (xrResult != XR_SUCCESS) {
        SDL_LogDebug(SDL_LOG_CATEGORY_GPU, "xrGetMetalGraphicsRequirementsKHR failed (%d)", (int)xrResult);
        return xrResult;
    }

    if (graphicsRequirements.metalDevice == NULL) {
        SDL_SetError("OpenXR runtime returned a NULL Metal device");
        return XR_ERROR_RUNTIME_FAILURE;
    }

    *outDevice = (__bridge id<MTLDevice>)graphicsRequirements.metalDevice;
    return XR_SUCCESS;
}

static void METAL_INTERNAL_FreeXRTextures(MetalTextureContainer **textures)
{
    if (textures == NULL) {
        return;
    }
    @autoreleasepool {
        for (Uint32 i = 0; textures[i] != NULL; i += 1) {
            METAL_INTERNAL_DestroyTextureContainer(textures[i]);
        }
    }
    SDL_free(textures);
}
#endif // HAVE_GPU_OPENXR

static bool METAL_PrepareDriver(SDL_VideoDevice *this, SDL_PropertiesID props)
{
    bool xr = SDL_GetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_XR_ENABLE_BOOLEAN, false);

    if (!SDL_GetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_MSL_BOOLEAN, false) &&
        !SDL_GetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_METALLIB_BOOLEAN, false)) {
        return false;
    }

    if (xr) {
#ifdef HAVE_GPU_OPENXR
        if (!SDL_OpenXR_LoadLibrary()) {
            SDL_LogWarn(SDL_LOG_CATEGORY_GPU, "Metal: Failed to load OpenXR: %s", SDL_GetError());
            return false;
        }
        XrExtensionProperties gpuExtension;
        bool hasMetalXr = METAL_INTERNAL_SearchForOpenXrGpuExtension(&gpuExtension);
        SDL_OpenXR_UnloadLibrary();
        if (!hasMetalXr) {
            SDL_LogWarn(SDL_LOG_CATEGORY_GPU, "Metal: OpenXR runtime does not provide " XR_KHR_METAL_ENABLE_EXTENSION_NAME);
            return false;
        }
#else
        return false;
#endif
    }

    if (@available(macOS 10.14, iOS 13.0, tvOS 13.0, *)) {
        return (xr || this->Metal_CreateView != NULL);
    }
    return false;
}

static void METAL_INTERNAL_InitBlitResources(
    MetalRenderer *renderer)
{
    SDL_GPUShaderCreateInfo2 shaderModuleCreateInfo;
    SDL_GPUSamplerCreateInfo createinfo;

    // Allocate the dynamic blit pipeline list
    renderer->blitPipelineCapacity = 2;
    renderer->blitPipelineCount = 0;
    renderer->blitPipelines = SDL_calloc(
        renderer->blitPipelineCapacity, sizeof(BlitPipelineCacheEntry));

    // Fullscreen vertex shader
    SDL_zero(shaderModuleCreateInfo);
    shaderModuleCreateInfo.code = FullscreenVert_metallib;
    shaderModuleCreateInfo.code_size = FullscreenVert_metallib_len;
    shaderModuleCreateInfo.stage = SDL_GPU_SHADERSTAGE_VERTEX;
    shaderModuleCreateInfo.format = SDL_GPU_SHADERFORMAT_METALLIB;
    shaderModuleCreateInfo.entrypoint = "FullscreenVert";

    renderer->blitVertexShader = METAL_CreateShader(
        (SDL_GPURenderer *)renderer,
        &shaderModuleCreateInfo);

    if (renderer->blitVertexShader == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_GPU, "Failed to compile vertex shader for blit!");
    }

    // BlitFrom2D fragment shader
    shaderModuleCreateInfo.code = BlitFrom2D_metallib;
    shaderModuleCreateInfo.code_size = BlitFrom2D_metallib_len;
    shaderModuleCreateInfo.stage = SDL_GPU_SHADERSTAGE_FRAGMENT;
    shaderModuleCreateInfo.entrypoint = "BlitFrom2D";
    shaderModuleCreateInfo.num_samplers = 1;
    shaderModuleCreateInfo.num_uniform_buffers = 1;

    renderer->blitFrom2DShader = METAL_CreateShader(
        (SDL_GPURenderer *)renderer,
        &shaderModuleCreateInfo);

    if (renderer->blitFrom2DShader == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_GPU, "Failed to compile BlitFrom2D fragment shader!");
    }

    // BlitFrom2DArray fragment shader
    shaderModuleCreateInfo.code = BlitFrom2DArray_metallib;
    shaderModuleCreateInfo.code_size = BlitFrom2DArray_metallib_len;
    shaderModuleCreateInfo.entrypoint = "BlitFrom2DArray";

    renderer->blitFrom2DArrayShader = METAL_CreateShader(
        (SDL_GPURenderer *)renderer,
        &shaderModuleCreateInfo);

    if (renderer->blitFrom2DArrayShader == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_GPU, "Failed to compile BlitFrom2DArray fragment shader!");
    }

    // BlitFrom3D fragment shader
    shaderModuleCreateInfo.code = BlitFrom3D_metallib;
    shaderModuleCreateInfo.code_size = BlitFrom3D_metallib_len;
    shaderModuleCreateInfo.entrypoint = "BlitFrom3D";

    renderer->blitFrom3DShader = METAL_CreateShader(
        (SDL_GPURenderer *)renderer,
        &shaderModuleCreateInfo);

    if (renderer->blitFrom3DShader == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_GPU, "Failed to compile BlitFrom3D fragment shader!");
    }

    // BlitFromCube fragment shader
    shaderModuleCreateInfo.code = BlitFromCube_metallib;
    shaderModuleCreateInfo.code_size = BlitFromCube_metallib_len;
    shaderModuleCreateInfo.entrypoint = "BlitFromCube";

    renderer->blitFromCubeShader = METAL_CreateShader(
        (SDL_GPURenderer *)renderer,
        &shaderModuleCreateInfo);

    if (renderer->blitFromCubeShader == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_GPU, "Failed to compile BlitFromCube fragment shader!");
    }

    // BlitFromCubeArray fragment shader
    shaderModuleCreateInfo.code = BlitFromCubeArray_metallib;
    shaderModuleCreateInfo.code_size = BlitFromCubeArray_metallib_len;
    shaderModuleCreateInfo.entrypoint = "BlitFromCubeArray";

    renderer->blitFromCubeArrayShader = METAL_CreateShader(
        (SDL_GPURenderer *)renderer,
        &shaderModuleCreateInfo);

    if (renderer->blitFromCubeArrayShader == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_GPU, "Failed to compile BlitFromCubeArray fragment shader!");
    }

    // Create samplers
    SDL_zero(createinfo);
    createinfo.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    createinfo.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    createinfo.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    createinfo.mag_filter = SDL_GPU_FILTER_NEAREST;
    createinfo.min_filter = SDL_GPU_FILTER_NEAREST;
    createinfo.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
    createinfo.mip_lod_bias = 0.0f;
    createinfo.min_lod = 0;
    createinfo.max_lod = 1000;
    createinfo.max_anisotropy = 1.0f;
    createinfo.compare_op = SDL_GPU_COMPAREOP_ALWAYS;

    renderer->blitNearestSampler = METAL_CreateSampler(
        (SDL_GPURenderer *)renderer,
        &createinfo);

    if (renderer->blitNearestSampler == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_GPU, "Failed to create blit nearest sampler!");
    }

    createinfo.mag_filter = SDL_GPU_FILTER_LINEAR;
    createinfo.min_filter = SDL_GPU_FILTER_LINEAR;
    createinfo.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_LINEAR;

    renderer->blitLinearSampler = METAL_CreateSampler(
        (SDL_GPURenderer *)renderer,
        &createinfo);

    if (renderer->blitLinearSampler == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_GPU, "Failed to create blit linear sampler!");
    }
}

static void METAL_INTERNAL_DestroyBlitResources(
    SDL_GPURenderer *driverData)
{
    MetalRenderer *renderer = (MetalRenderer *)driverData;
    METAL_ReleaseSampler(driverData, renderer->blitLinearSampler);
    METAL_ReleaseSampler(driverData, renderer->blitNearestSampler);
    METAL_ReleaseShader(driverData, renderer->blitVertexShader);
    METAL_ReleaseShader(driverData, renderer->blitFrom2DShader);
    METAL_ReleaseShader(driverData, renderer->blitFrom2DArrayShader);
    METAL_ReleaseShader(driverData, renderer->blitFrom3DShader);
    METAL_ReleaseShader(driverData, renderer->blitFromCubeShader);
    METAL_ReleaseShader(driverData, renderer->blitFromCubeArrayShader);

    for (Uint32 i = 0; i < renderer->blitPipelineCount; i += 1) {
        METAL_ReleaseGraphicsPipeline(driverData, renderer->blitPipelines[i].pipeline);
    }
    SDL_free(renderer->blitPipelines);
}

static XrResult METAL_DestroyXRSwapchain(
    SDL_GPURenderer *driverData,
    XrSwapchain swapchain,
    SDL_GPUTexture **swapchainImages)
{
#ifdef HAVE_GPU_OPENXR
    MetalRenderer *renderer = (MetalRenderer *)driverData;
    if (renderer->xr == NULL) {
        SDL_SetError("GPU device was not created with OpenXR enabled");
        return XR_ERROR_HANDLE_INVALID;
    }
    METAL_Wait(driverData);
    METAL_INTERNAL_FreeXRTextures((MetalTextureContainer **)swapchainImages);
    return renderer->xr->xrDestroySwapchain(swapchain);
#else
    (void)driverData;
    (void)swapchain;
    (void)swapchainImages;
    SDL_SetError("SDL not built with OpenXR support");
    return XR_ERROR_FUNCTION_UNSUPPORTED;
#endif
}

static SDL_GPUTextureFormat* METAL_GetXRSwapchainFormats(
    SDL_GPURenderer *driverData,
    XrSession session,
    int *num_formats)
{
#ifdef HAVE_GPU_OPENXR
    MetalRenderer *renderer = (MetalRenderer *)driverData;
    XrResult result;
    Uint32 i, j, num_supported_formats = 0;

    if (renderer->xr == NULL) {
        SDL_SetError("GPU device was not created with OpenXR enabled");
        return NULL;
    }

    result = renderer->xr->xrEnumerateSwapchainFormats(session, 0, &num_supported_formats, NULL);
    if (result != XR_SUCCESS) {
        SDL_SetError("xrEnumerateSwapchainFormats failed (%d)", (int)result);
        return NULL;
    }
    if (num_supported_formats == 0) {
        SDL_SetError("OpenXR runtime reported zero swapchain formats");
        return NULL;
    }

    int64_t *supported_formats = SDL_stack_alloc(int64_t, num_supported_formats);
    if (supported_formats == NULL) {
        return NULL;
    }
    result = renderer->xr->xrEnumerateSwapchainFormats(session, num_supported_formats, &num_supported_formats, supported_formats);
    if (result != XR_SUCCESS) {
        SDL_stack_free(supported_formats);
        SDL_SetError("xrEnumerateSwapchainFormats failed (%d)", (int)result);
        return NULL;
    }

    SDL_GPUTextureFormat *sdl_formats = SDL_stack_alloc(SDL_GPUTextureFormat, num_supported_formats);
    if (sdl_formats == NULL) {
        SDL_stack_free(supported_formats);
        return NULL;
    }
    Uint32 num_found_formats = 0;

    for (i = 0; i < num_supported_formats; i += 1) {
        MTLPixelFormat xrFormat = (MTLPixelFormat)supported_formats[i];
        if (xrFormat == MTLPixelFormatInvalid) {
            continue;
        }
#ifdef SDL_PLATFORM_MACOS
        if (xrFormat == MTLPixelFormatDepth24Unorm_Stencil8) {
            sdl_formats[num_found_formats++] = SDL_GPU_TEXTUREFORMAT_D24_UNORM_S8_UINT;
            continue;
        }
#endif
        for (j = 1; j < SDL_GPU_TEXTUREFORMAT_MAX_ENUM_VALUE; j += 1) {
            if (SDLToMetal_TextureFormat((SDL_GPUTextureFormat)j) == xrFormat) {
                sdl_formats[num_found_formats++] = (SDL_GPUTextureFormat)j;
                break;
            }
        }
    }

    SDL_stack_free(supported_formats);

    if (num_found_formats == 0) {
        SDL_SetError("Failed to find a swapchain format supported by both OpenXR and SDL Metal");
        SDL_stack_free(sdl_formats);
        return NULL;
    }

    SDL_GPUTextureFormat *retval = (SDL_GPUTextureFormat *)SDL_calloc((size_t)num_found_formats + 1, sizeof(SDL_GPUTextureFormat));
    if (retval == NULL) {
        SDL_stack_free(sdl_formats);
        return NULL;
    }
    SDL_memcpy(retval, sdl_formats, sizeof(SDL_GPUTextureFormat) * num_found_formats);
    retval[num_found_formats] = SDL_GPU_TEXTUREFORMAT_INVALID;
    *num_formats = (int)num_found_formats;

    SDL_stack_free(sdl_formats);
    return retval;
#else
    (void)driverData;
    (void)session;
    (void)num_formats;
    SDL_SetError("SDL not built with OpenXR support");
    return NULL;
#endif
}

static XrResult METAL_CreateXRSwapchain(
    SDL_GPURenderer *driverData,
    XrSession session,
    const XrSwapchainCreateInfo *oldCreateInfo,
    SDL_GPUTextureFormat format,
    XrSwapchain *swapchain,
    SDL_GPUTexture ***textures)
{
#ifdef HAVE_GPU_OPENXR
    @autoreleasepool {
        MetalRenderer *renderer = (MetalRenderer *)driverData;
        XrResult result;
        Uint32 i;
        XrSwapchainImageMetalKHR *swapchainImages = NULL;
        MetalTextureContainer **textureContainers = NULL;

        *swapchain = XR_NULL_HANDLE;
        *textures = NULL;

        if (renderer->xr == NULL) {
            SDL_SetError("GPU device was not created with OpenXR enabled");
            return XR_ERROR_HANDLE_INVALID;
        }

        XrSwapchainCreateInfo createInfo = *oldCreateInfo;
        const bool isDepth = IsDepthFormat(format);
        const XrSwapchainUsageFlags attachment = isDepth
            ? XR_SWAPCHAIN_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
            : XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;

        if (!(createInfo.usageFlags & attachment) ||
            createInfo.faceCount != 1 ||
            createInfo.arraySize == 0 ||
            createInfo.mipCount == 0) {
            SDL_SetError("SDL Metal XR swapchains require 2D or 2D-array attachment targets");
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

        MTLPixelFormat metalFormat = SDLToMetal_TextureFormat(format);
        if (metalFormat == MTLPixelFormatInvalid) {
            SDL_SetError("Unsupported SDL_GPUTextureFormat (%d) for Metal OpenXR swapchain", (int)format);
            return XR_ERROR_SWAPCHAIN_FORMAT_UNSUPPORTED;
        }

        createInfo.format = (int64_t)metalFormat;

        result = renderer->xr->xrCreateSwapchain(session, &createInfo, swapchain);
        if (result != XR_SUCCESS) {
            return result;
        }

        Uint32 numImages = 0;
        result = renderer->xr->xrEnumerateSwapchainImages(*swapchain, 0, &numImages, NULL);
        if (result != XR_SUCCESS || numImages == 0) {
            if (result == XR_SUCCESS) {
                result = XR_ERROR_RUNTIME_FAILURE;
            }
            goto fail;
        }

        swapchainImages = (XrSwapchainImageMetalKHR *)SDL_calloc(numImages, sizeof(XrSwapchainImageMetalKHR));
        textureContainers = (MetalTextureContainer **)SDL_calloc((size_t)numImages + 1, sizeof(MetalTextureContainer *));
        if (swapchainImages == NULL || textureContainers == NULL) {
            result = XR_ERROR_OUT_OF_MEMORY;
            goto fail;
        }

        for (i = 0; i < numImages; i += 1) {
            swapchainImages[i].type = XR_TYPE_SWAPCHAIN_IMAGE_METAL_KHR;
        }

        result = renderer->xr->xrEnumerateSwapchainImages(
            *swapchain,
            numImages,
            &numImages,
            (XrSwapchainImageBaseHeader *)swapchainImages);
        if (result != XR_SUCCESS) {
            goto fail;
        }

        SDL_GPUTextureUsageFlags sdlUsage = isDepth
            ? SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET
            : SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
        if (createInfo.usageFlags & XR_SWAPCHAIN_USAGE_SAMPLED_BIT) {
            sdlUsage |= SDL_GPU_TEXTUREUSAGE_SAMPLER;
        }
        if (createInfo.usageFlags & XR_SWAPCHAIN_USAGE_UNORDERED_ACCESS_BIT) {
            sdlUsage |= SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_READ | SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE;
        }

        for (i = 0; i < numImages; i += 1) {
            id<MTLTexture> mtlTex = (__bridge id<MTLTexture>)swapchainImages[i].texture;
            if (mtlTex == nil) {
                SDL_SetError("OpenXR runtime returned a NULL MTLTexture for swapchain image %u", i);
                result = XR_ERROR_RUNTIME_FAILURE;
                goto fail;
            }

            bool isArrayTex = (createInfo.arraySize > 1) || (mtlTex.textureType == MTLTextureType2DArray);
            if (@available(macOS 10.14, iOS 14.0, tvOS 16.0, *)) {
                if (mtlTex.textureType == MTLTextureType2DMultisampleArray) {
                    isArrayTex = true;
                }
            }

            SDL_GPUTextureCreateInfo texCreateInfo;
            SDL_zero(texCreateInfo);
            texCreateInfo.type = isArrayTex ? SDL_GPU_TEXTURETYPE_2D_ARRAY : SDL_GPU_TEXTURETYPE_2D;
            texCreateInfo.format = format;
            texCreateInfo.usage = sdlUsage;
            texCreateInfo.width = createInfo.width;
            texCreateInfo.height = createInfo.height;
            texCreateInfo.layer_count_or_depth = createInfo.arraySize;
            texCreateInfo.num_levels = createInfo.mipCount;
            texCreateInfo.sample_count = sampleCount;

            textureContainers[i] = METAL_INTERNAL_CreateExternalTextureContainer(
                renderer,
                mtlTex,
                &texCreateInfo);
            if (textureContainers[i] == NULL) {
                result = XR_ERROR_RUNTIME_FAILURE;
                goto fail;
            }
        }

        *textures = (SDL_GPUTexture **)textureContainers;
        SDL_free(swapchainImages);
        return XR_SUCCESS;

    fail:
        METAL_INTERNAL_FreeXRTextures(textureContainers);
        SDL_free(swapchainImages);
        if (*swapchain != XR_NULL_HANDLE) {
            renderer->xr->xrDestroySwapchain(*swapchain);
            *swapchain = XR_NULL_HANDLE;
        }
        *textures = NULL;
        return result;
    }
#else
    (void)driverData;
    (void)session;
    (void)oldCreateInfo;
    (void)format;
    (void)swapchain;
    (void)textures;
    SDL_SetError("SDL not built with OpenXR support");
    return XR_ERROR_FUNCTION_UNSUPPORTED;
#endif
}

static SDL_GPUTexture *METAL_GetXRSwapchainFoveationTexture(
    SDL_GPURenderer *driverData,
    SDL_GPUTexture *swapchainTexture)
{
    (void)driverData;
    (void)swapchainTexture;
    return NULL;
}

static XrResult METAL_CreateXRSession(
    SDL_GPURenderer *driverData,
    const XrSessionCreateInfo *createinfo,
    XrSession *session)
{
#ifdef HAVE_GPU_OPENXR
    MetalRenderer *renderer = (MetalRenderer *)driverData;
    if (renderer->xr == NULL) {
        SDL_SetError("GPU device was not created with OpenXR enabled");
        return XR_ERROR_HANDLE_INVALID;
    }

    const void *XR_MAY_ALIAS currentNextPtr = createinfo->next;

    XrGraphicsBindingMetalKHR graphicsBinding;
    SDL_zero(graphicsBinding);
    graphicsBinding.type = XR_TYPE_GRAPHICS_BINDING_METAL_KHR;
    graphicsBinding.next = currentNextPtr;
    graphicsBinding.commandQueue = (__bridge void *)renderer->queue;

    XrSessionCreateInfo sessionCreateInfo = *createinfo;
    sessionCreateInfo.systemId = renderer->xrSystemId;
    sessionCreateInfo.next = &graphicsBinding;

    return renderer->xr->xrCreateSession(renderer->xrInstance, &sessionCreateInfo, session);
#else
    (void)driverData;
    (void)createinfo;
    (void)session;
    SDL_SetError("SDL not built with OpenXR support");
    return XR_ERROR_FUNCTION_UNSUPPORTED;
#endif
}

#include "af_frame_timing.h"

static SDL_GPUDevice *METAL_CreateDevice(bool debugMode, bool preferLowPower, SDL_PropertiesID props)
{
    @autoreleasepool {
        MetalRenderer *renderer;
        id<MTLDevice> device = NULL;
        bool hasHardwareSupport = false;

        bool verboseLogs = SDL_GetBooleanProperty(
            props,
            SDL_PROP_GPU_DEVICE_CREATE_VERBOSE_BOOLEAN,
            true);

        if (debugMode) {
            /* Due to a Metal driver quirk, once a MTLDevice has been created
             * with this environment variable set, the Metal validation layers
             * will remain enabled for the rest of the application's lifespan,
             * even if the device is destroyed and recreated.
             */
            SDL_setenv_unsafe("MTL_DEBUG_LAYER", "1", 0);
        }

        // Create or adopt the Metal device and command queue
#ifdef HAVE_GPU_OPENXR
        bool xr = SDL_GetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_XR_ENABLE_BOOLEAN, false);
        XrInstance *xrInstanceOut = SDL_GetPointerProperty(props, SDL_PROP_GPU_DEVICE_CREATE_XR_INSTANCE_POINTER, NULL);
        XrSystemId *xrSystemIdOut = SDL_GetPointerProperty(props, SDL_PROP_GPU_DEVICE_CREATE_XR_SYSTEM_ID_POINTER, NULL);
        XrInstancePfns *xrPfns = NULL;
        XrInstance xrInstanceHandle = XR_NULL_HANDLE;
        XrSystemId xrSystemIdHandle = XR_NULL_SYSTEM_ID;

        if (xr) {
            XrExtensionProperties gpuExtension;

            if (xrInstanceOut == NULL) {
                SDL_SetError("You must specify an out pointer for the OpenXR instance");
                return NULL;
            }
            if (xrSystemIdOut == NULL) {
                SDL_SetError("You must specify an out pointer for the OpenXR system ID");
                return NULL;
            }
            if (!SDL_OpenXR_LoadLibrary()) {
                return NULL;
            }
            if (!METAL_INTERNAL_SearchForOpenXrGpuExtension(&gpuExtension)) {
                SDL_SetError("The OpenXR runtime does not provide " XR_KHR_METAL_ENABLE_EXTENSION_NAME);
                SDL_OpenXR_UnloadLibrary();
                return NULL;
            }
            if (!SDL_OPENXR_INTERNAL_GPUInitOpenXR(debugMode, gpuExtension, props, xrInstanceOut, xrSystemIdOut, &xrPfns)) {
                SDL_OpenXR_UnloadLibrary();
                return NULL;
            }

            xrInstanceHandle = *xrInstanceOut;
            xrSystemIdHandle = *xrSystemIdOut;

            if (METAL_INTERNAL_GetXrMetalDevice(xrInstanceHandle, xrSystemIdHandle, &device) != XR_SUCCESS) {
                xrPfns->xrDestroyInstance(xrInstanceHandle);
                SDL_free(xrPfns);
                SDL_OpenXR_UnloadLibrary();
                *xrInstanceOut = XR_NULL_HANDLE;
                *xrSystemIdOut = XR_NULL_SYSTEM_ID;
                return NULL;
            }
        }
#endif // HAVE_GPU_OPENXR

        if (device == NULL) {
            void *externalDevicePtr = SDL_GetPointerProperty(
                props,
                SDL_PROP_GPU_DEVICE_CREATE_METAL_DEVICE_POINTER,
                NULL);
            if (externalDevicePtr != NULL) {
                device = (__bridge id<MTLDevice>)externalDevicePtr;
            }
        }
#ifdef SDL_PLATFORM_MACOS
        if (device == NULL && preferLowPower) {
            NSArray<id<MTLDevice>> *devices = MTLCopyAllDevices();
            for (id<MTLDevice> candidate in devices) {
                if (candidate.isLowPower) {
                    device = candidate;
                    break;
                }
            }
        }
#endif
        if (device == NULL) {
            device = MTLCreateSystemDefaultDevice();
            if (device == NULL) {
#ifdef HAVE_GPU_OPENXR
                if (xrPfns != NULL) {
                    xrPfns->xrDestroyInstance(xrInstanceHandle);
                    SDL_free(xrPfns);
                    SDL_OpenXR_UnloadLibrary();
                    *xrInstanceOut = XR_NULL_HANDLE;
                    *xrSystemIdOut = XR_NULL_SYSTEM_ID;
                }
#endif
                SDL_SetError("Failed to create Metal device");
                return NULL;
            }
        }

#ifdef SDL_PLATFORM_MACOS
        hasHardwareSupport = true;
        bool allowMacFamily1 = SDL_GetBooleanProperty(
            props,
            SDL_PROP_GPU_DEVICE_CREATE_METAL_ALLOW_MACFAMILY1_BOOLEAN,
            false);
        if (@available(macOS 10.15, *)) {
            hasHardwareSupport = allowMacFamily1 ?
                [device supportsFamily:MTLGPUFamilyMac1] :
                [device supportsFamily:MTLGPUFamilyMac2];
        } else if (@available(macOS 10.14, *)) {
            hasHardwareSupport = allowMacFamily1 ?
                [device supportsFeatureSet:MTLFeatureSet_macOS_GPUFamily1_v4] :
                [device supportsFeatureSet:MTLFeatureSet_macOS_GPUFamily2_v1];
        }
#elif defined(SDL_PLATFORM_VISIONOS)
        hasHardwareSupport = true;
#else
        if (@available(iOS 13.0, tvOS 13.0, *)) {
            hasHardwareSupport = [device supportsFamily:MTLGPUFamilyApple3];
        }
#endif

        if (!hasHardwareSupport) {
#ifdef HAVE_GPU_OPENXR
            if (xrPfns != NULL) {
                xrPfns->xrDestroyInstance(xrInstanceHandle);
                SDL_free(xrPfns);
                SDL_OpenXR_UnloadLibrary();
                *xrInstanceOut = XR_NULL_HANDLE;
                *xrSystemIdOut = XR_NULL_SYSTEM_ID;
            }
#endif
            SDL_SetError("Device does not meet the hardware requirements for SDL_GPU Metal");
            return NULL;
        }

        // Allocate and zero out the renderer
        renderer = (MetalRenderer *)SDL_calloc(1, sizeof(MetalRenderer));

        renderer->device = device;
        renderer->queue = [device newCommandQueue];
#ifdef HAVE_GPU_OPENXR
        renderer->xr = xrPfns;
        renderer->xrInstance = xrInstanceHandle;
        renderer->xrSystemId = xrSystemIdHandle;
#endif

        renderer->props = SDL_CreateProperties();
        SDL_SetBooleanProperty(
            renderer->props,
            SDL_PROP_GPU_DEVICE_CAP_TRANSIENT_TEXTURES_BOOLEAN,
            METAL_INTERNAL_SupportsMemorylessTextures(renderer->device));
        SDL_SetBooleanProperty(
            renderer->props,
            SDL_PROP_GPU_DEVICE_CAP_PIPELINE_CACHE_BOOLEAN,
            false);
        SDL_SetBooleanProperty(
            renderer->props,
            SDL_PROP_GPU_DEVICE_CAP_MULTI_DRAW_INDIRECT_BOOLEAN,
            false);
        SDL_SetBooleanProperty(
            renderer->props,
            SDL_PROP_GPU_DEVICE_CAP_DRAW_INDIRECT_COUNT_BOOLEAN,
            false);
        {
            bool supportsTiming = false;
            if (@available(macOS 10.15, iOS 10.3, tvOS 10.3, *)) {
                supportsTiming = true;
            }
            SDL_SetBooleanProperty(
                renderer->props,
                SDL_PROP_GPU_DEVICE_CAP_COMMAND_BUFFER_TIMING_BOOLEAN,
                supportsTiming);
        }
        renderer->maxViewports = METAL_INTERNAL_MaxViewports(renderer->device);
        renderer->maxMultiviewViews = METAL_INTERNAL_MaxMultiviewViews(renderer->device);
        renderer->supportsMultiviewMSAA =
            (renderer->maxMultiviewViews > 0) && METAL_INTERNAL_SupportsMultisampleArray(renderer->device);
        SDL_zero(renderer->foveationCaps);
        if (SDL_GetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_FOVEATION_BOOLEAN, true)) {
            if (@available(macOS 10.15.4, iOS 13.0, tvOS 16.0, *)) {
                Uint32 maxRrmLayers = 0;
                const Uint32 maxProbeLayers = SDL_max(renderer->maxMultiviewViews, 1u);
                for (Uint32 lc = 1; lc <= maxProbeLayers && lc <= 32u; lc += 1) {
                    if ([renderer->device supportsRasterizationRateMapWithLayerCount:lc]) {
                        maxRrmLayers = lc;
                    } else {
                        break;
                    }
                }
                if (maxRrmLayers > 0) {
                    float unitRate = 1.0f;
                    MTLRasterizationRateLayerDescriptor *probeLayer =
                        [[MTLRasterizationRateLayerDescriptor alloc]
                            initWithSampleCount:MTLSizeMake(1, 1, 0)
                                     horizontal:&unitRate
                                       vertical:&unitRate];
                    MTLRasterizationRateMapDescriptor *probeDesc =
                        [MTLRasterizationRateMapDescriptor
                            rasterizationRateMapDescriptorWithScreenSize:MTLSizeMake(64, 64, 0)];
                    if (probeLayer != nil && probeDesc != nil) {
                        [probeDesc setLayer:probeLayer atIndex:0];
                        id<MTLRasterizationRateMap> probeMap =
                            [renderer->device newRasterizationRateMapWithDescriptor:probeDesc];
                        if (probeMap != nil) {
                            MTLSize gran = probeMap.physicalGranularity;
                            renderer->foveationCaps.method = SDL_GPU_FOVEATIONMETHOD_RASTERIZATION_RATE_MAP;
                            renderer->foveationCaps.map_format = SDL_GPU_TEXTUREFORMAT_INVALID;
                            renderer->foveationCaps.tile_width = (Uint32)gran.width;
                            renderer->foveationCaps.tile_height = (Uint32)gran.height;
                            renderer->foveationCaps.max_layers = (Uint8)maxRrmLayers;
                            renderer->foveationCaps.supports_layered_map = (maxRrmLayers >= 2);
                            renderer->foveationCaps.supports_dynamic_update = true;
                            renderer->foveationCaps.supports_compute_write = false;
                            renderer->foveationCaps.supports_offset = false;
                            renderer->foveationCaps.supports_subsampled_attachments = false;
                        }
                    }
                }
            }
        }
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
        if (SDL_GetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_BINDLESS_BOOLEAN, true)) {
            if (@available(macOS 13.0, iOS 16.0, tvOS 16.0, *)) {
                if (renderer->device.argumentBuffersSupport == MTLArgumentBuffersTier2) {
                    renderer->supportsBindless = true;
                }
            }
        }
        SDL_SetBooleanProperty(
            renderer->props,
            SDL_PROP_GPU_DEVICE_CAP_BINDLESS_RESOURCES_BOOLEAN,
            renderer->supportsBindless);
        SDL_SetNumberProperty(
            renderer->props,
            SDL_PROP_GPU_DEVICE_CAP_BINDLESS_MAX_TEXTURES_NUMBER,
            renderer->supportsBindless ? (Sint64)METAL_BINDLESS_MAX_TEXTURES : 0);
        SDL_SetNumberProperty(
            renderer->props,
            SDL_PROP_GPU_DEVICE_CAP_BINDLESS_MAX_SAMPLERS_NUMBER,
            renderer->supportsBindless ? (Sint64)METAL_BINDLESS_MAX_SAMPLERS : 0);
        SDL_SetNumberProperty(
            renderer->props,
            SDL_PROP_GPU_DEVICE_CAP_BINDLESS_MAX_BUFFERS_NUMBER,
            renderer->supportsBindless ? (Sint64)METAL_BINDLESS_MAX_BUFFERS : 0);
        if (SDL_GetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_RAYTRACING_BOOLEAN, true)) {
            if (@available(macOS 12.0, iOS 15.0, tvOS 16.0, *)) {
                if (renderer->device.supportsRaytracing) {
                    renderer->supportsRayTracing = true;
                    renderer->rtScratchAlignment = 256;
                }
            }
        }
        SDL_SetBooleanProperty(
            renderer->props,
            SDL_PROP_GPU_DEVICE_CAP_RAYTRACING_INLINE_BOOLEAN,
            renderer->supportsRayTracing);
        SDL_SetBooleanProperty(
            renderer->props,
            SDL_PROP_GPU_DEVICE_CAP_RAYTRACING_COMPACTION_BOOLEAN,
            renderer->supportsRayTracing);
        SDL_SetNumberProperty(
            renderer->props,
            SDL_PROP_GPU_DEVICE_CAP_RAYTRACING_SCRATCH_ALIGNMENT_NUMBER,
            renderer->supportsRayTracing ? (Sint64)renderer->rtScratchAlignment : 0);
        SDL_SetPointerProperty(
            renderer->props,
            SDL_PROP_GPU_DEVICE_METAL_DEVICE_POINTER,
            (__bridge void *)renderer->device);
        SDL_SetPointerProperty(
            renderer->props,
            SDL_PROP_GPU_DEVICE_METAL_COMMAND_QUEUE_POINTER,
            (__bridge void *)renderer->queue);
        AF_MetalRegisterFrameTiming(renderer);
        if (verboseLogs) {
            SDL_LogInfo(SDL_LOG_CATEGORY_GPU, "SDL_GPU Driver: Metal");
        }

        // Record device name
        const char *deviceName = [device.name UTF8String];
        SDL_SetStringProperty(
            renderer->props,
            SDL_PROP_GPU_DEVICE_NAME_STRING,
            deviceName);
        if (verboseLogs) {
            SDL_LogInfo(SDL_LOG_CATEGORY_GPU, "Metal Device: %s", deviceName);
        }

        // Remember debug mode
        renderer->debugMode = debugMode;
        renderer->allowedFramesInFlight = 2;

        // Set up colorspace array
        SwapchainCompositionToColorSpace[0] = kCGColorSpaceSRGB;
        SwapchainCompositionToColorSpace[1] = kCGColorSpaceSRGB;
        SwapchainCompositionToColorSpace[2] = kCGColorSpaceExtendedLinearSRGB;
        if (@available(macOS 11.0, iOS 14.0, tvOS 14.0, *)) {
            SwapchainCompositionToColorSpace[3] = kCGColorSpaceITUR_2100_PQ;
        } else {
            SwapchainCompositionToColorSpace[3] = NULL;
        }

        // Create mutexes
        renderer->submitLock = SDL_CreateMutex();
        renderer->acquireCommandBufferLock = SDL_CreateMutex();
        renderer->acquireUniformBufferLock = SDL_CreateMutex();
        renderer->rtStagingBufferPoolLock = SDL_CreateMutex();
        renderer->acquireCounterSampleIndexLock = SDL_CreateMutex();
        renderer->disposeLock = SDL_CreateMutex();
        renderer->fenceLock = SDL_CreateMutex();
        renderer->windowLock = SDL_CreateMutex();
        renderer->layeredViewLock = SDL_CreateMutex();

        // Create fence pool
        renderer->availableFenceCapacity = 2;
        renderer->availableFences = SDL_calloc(
            renderer->availableFenceCapacity, sizeof(MetalFence *));

        // Create uniform buffer pool
        renderer->uniformBufferPoolCapacity = 32;
        renderer->uniformBufferPoolCount = 32;
        renderer->uniformBufferPool = SDL_calloc(
            renderer->uniformBufferPoolCapacity, sizeof(MetalUniformBuffer *));

        for (Uint32 i = 0; i < renderer->uniformBufferPoolCount; i += 1) {
            renderer->uniformBufferPool[i] = METAL_INTERNAL_CreateUniformBuffer(
                renderer,
                UNIFORM_BUFFER_SIZE);
        }

        // Create deferred destroy arrays
        renderer->bufferContainersToDestroyCapacity = 2;
        renderer->bufferContainersToDestroyCount = 0;
        renderer->bufferContainersToDestroy = SDL_calloc(
            renderer->bufferContainersToDestroyCapacity, sizeof(MetalBufferContainer *));

        renderer->textureContainersToDestroyCapacity = 2;
        renderer->textureContainersToDestroyCount = 0;
        renderer->textureContainersToDestroy = SDL_calloc(
            renderer->textureContainersToDestroyCapacity, sizeof(MetalTextureContainer *));

        // Create claimed window list
        renderer->claimedWindowCapacity = 1;
        renderer->claimedWindows = SDL_calloc(
            renderer->claimedWindowCapacity, sizeof(MetalWindowData *));

        // Initialize blit resources
        METAL_INTERNAL_InitBlitResources(renderer);

        // Query pools and per-pass timestamps use the same hardware counter set.
        if (@available(macOS 11.0, iOS 14.0, tvOS 14.0, *)) {
            if ([device supportsCounterSampling:MTLCounterSamplingPointAtStageBoundary]) {
                id<MTLCounterSet> timestampCounterSet = METAL_INTERNAL_GetCounterSets(device, MTLCommonCounterSetTimestamp);
                if (CounterSetContainsCounter(timestampCounterSet, MTLCommonCounterTimestamp)) {
                    renderer->timestampCounterSet = timestampCounterSet;
                    renderer->supportsTimestampQueries = true;
                    renderer->supportsBlitBoundaryTimestamps = [device supportsCounterSampling:MTLCounterSamplingPointAtBlitBoundary];
                    renderer->timestampIsNanoseconds = [device supportsFamily:MTLGPUFamilyApple1];
                    MTLTimestamp cpuStart = 0;
                    MTLTimestamp gpuStart = 0;
                    [device sampleTimestamps:&cpuStart gpuTimestamp:&gpuStart];
                    renderer->timestampCalibCpu0 = cpuStart;
                    renderer->timestampCalibGpu0 = gpuStart;

                    MTLCounterSampleBufferDescriptor *descriptor = [MTLCounterSampleBufferDescriptor new];
                    descriptor.counterSet = timestampCounterSet;
                    descriptor.storageMode = MTLStorageModePrivate;
                    descriptor.sampleCount = MAX_TIMESTAMP_QUERIES * 2;

                    NSError *error = nil;
                    renderer->timestampCounterSampleBuffer = [device newCounterSampleBufferWithDescriptor:descriptor error:&error];
                    if (renderer->timestampCounterSampleBuffer != nil) {
                        renderer->resolveTimestampHackSharedEvent = [device newSharedEvent];
                    }
                    if (renderer->resolveTimestampHackSharedEvent == nil) {
                        renderer->timestampCounterSampleBuffer = nil;
                        SDL_LogWarn(SDL_LOG_CATEGORY_GPU, "Failed to initialize Metal pass timestamp resources");
                    } else {
                        // Each pass samples a pair of indices.
                        for (Uint32 i = 0; i < MAX_TIMESTAMP_QUERIES; i += 1) {
                            renderer->availableCounterSampleIndices[i] = i * 2;
                        }
                        renderer->availableCounterSampleIndicesCount = MAX_TIMESTAMP_QUERIES;

                        id<MTLCommandBuffer> timestampCommandBuffer = [renderer->queue commandBuffer];
                        [timestampCommandBuffer addCompletedHandler:^(id<MTLCommandBuffer> _Nonnull commandBuffer) {
                            MTLTimestamp cpuEnd = 0;
                            MTLTimestamp gpuEnd = 0;
                            [device sampleTimestamps:&cpuEnd gpuTimestamp:&gpuEnd];
                            if (cpuEnd > cpuStart && gpuEnd > gpuStart) {
                                renderer->timestampPeriod = (float)((double)(cpuEnd - cpuStart) / (gpuEnd - gpuStart));
                            }
                        }];
                        [timestampCommandBuffer commit];
                        [timestampCommandBuffer waitUntilCompleted];
                    }
                }
            }
        }
        SDL_SetBooleanProperty(
            renderer->props,
            SDL_PROP_GPU_DEVICE_CAP_TIMESTAMP_QUERIES_BOOLEAN,
            renderer->supportsTimestampQueries);
        SDL_SetBooleanProperty(
            renderer->props,
            SDL_PROP_GPU_DEVICE_CAP_STANDALONE_TIMESTAMPS_BOOLEAN,
            renderer->supportsTimestampQueries && renderer->supportsBlitBoundaryTimestamps);

        // Create command buffer pool
        METAL_INTERNAL_AllocateCommandBuffers(renderer, 2);

        SDL_GPUDevice *result = SDL_calloc(1, sizeof(SDL_GPUDevice));
        ASSIGN_DRIVER(METAL)
        result->GetMetalCommandBuffer = METAL_GetMetalCommandBuffer;
        result->PresentMetalDrawable = METAL_PresentMetalDrawable;
        result->AddMetalDrawablePresentCallback = METAL_AddMetalDrawablePresentCallback;
        result->driverData = (SDL_GPURenderer *)renderer;
        result->shader_formats = SDL_GPU_SHADERFORMAT_MSL | SDL_GPU_SHADERFORMAT_METALLIB;

        // Metal encodes visibility results directly at the requested byte offset.
        // Apple family 7 expanded the addressable range from 64 KiB to 256 KiB.
        result->max_occlusion_query_offset = 64 * 1024 - sizeof(Uint64);
        if (@available(macOS 11.0, iOS 14.0, tvOS 14.0, *)) {
            if ([device supportsFamily:MTLGPUFamilyApple7]) {
                result->max_occlusion_query_offset = 256 * 1024 - sizeof(Uint64);
            }
        }
        renderer->sdlGPUDevice = result;

        return result;
    }
}

SDL_GPUBootstrap MetalDriver = {
    "metal",
    METAL_PrepareDriver,
    METAL_CreateDevice
};

#endif // SDL_GPU_METAL
