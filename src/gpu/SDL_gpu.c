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
#include "SDL_sysgpu.h"
#include "af_sdl_multiview.h"

/* Normally this macro would use something like SDL_IsObjectValid, but in GPU's
 * case we can prioritize performance and be more trusting of application
 * behavior than, say, SDL_Render, so trust that applications will be careful
 * about disposing the device and its resources.
 * -flibit
 */
#define CHECK_DEVICE_MAGIC(device, retval)  \
    CHECK_PARAM(device == NULL) {           \
        SDL_SetError("Invalid GPU device"); \
        return retval;                      \
    }

#define CHECK_COMMAND_BUFFER                                        \
    if (((CommandBufferCommonHeader *)command_buffer)->submitted) { \
        SDL_assert_release(!"Command buffer already submitted!");   \
        return;                                                     \
    }

#define CHECK_COMMAND_BUFFER_RETURN_FALSE                           \
    if (((CommandBufferCommonHeader *)command_buffer)->submitted) { \
        SDL_assert_release(!"Command buffer already submitted!");   \
        return false;                                               \
    }

#define CHECK_COMMAND_BUFFER_RETURN_NULL                            \
    if (((CommandBufferCommonHeader *)command_buffer)->submitted) { \
        SDL_assert_release(!"Command buffer already submitted!");   \
        return NULL;                                                \
    }

#define CHECK_ANY_PASS_IN_PROGRESS(msg, retval)                                 \
    if (                                                                        \
        ((CommandBufferCommonHeader *)command_buffer)->render_pass.in_progress ||  \
        ((CommandBufferCommonHeader *)command_buffer)->compute_pass.in_progress || \
        ((CommandBufferCommonHeader *)command_buffer)->copy_pass.in_progress ||    \
        ((CommandBufferCommonHeader *)command_buffer)->acceleration_structure_pass.in_progress) { \
        SDL_assert_release(!msg);                                               \
        return retval;                                                          \
    }

#define CHECK_RENDERPASS                                     \
    if (!((RenderPass *)render_pass)->in_progress) {                 \
        SDL_assert_release(!"Render pass not in progress!"); \
        return;                                              \
    }

#if 0
// The below validation is too aggressive, since there are advanced situations
// where this is legal. This is being temporarily disabled for further review.
// See: https://github.com/libsdl-org/SDL/issues/13871
#define CHECK_SAMPLER_TEXTURES                                                                                                          \
    RenderPass *rp = (RenderPass *)render_pass;                                                                                         \
    for (Uint32 color_target_index = 0; color_target_index < rp->num_color_targets; color_target_index += 1) {                          \
        for (Uint32 texture_sampler_index = 0; texture_sampler_index < num_bindings; texture_sampler_index += 1) {                      \
            if (rp->color_targets[color_target_index] == texture_sampler_bindings[texture_sampler_index].texture) {                     \
                SDL_assert_release(!"Texture cannot be simultaneously bound as a color target and a sampler!");                         \
            }                                                                                                                           \
        }                                                                                                                               \
    }                                                                                                                                   \
                                                                                                                                        \
    for (Uint32 texture_sampler_index = 0; texture_sampler_index < num_bindings; texture_sampler_index += 1) {                          \
        if (rp->depth_stencil_target != NULL && rp->depth_stencil_target == texture_sampler_bindings[texture_sampler_index].texture) {  \
            SDL_assert_release(!"Texture cannot be simultaneously bound as a depth stencil target and a sampler!");                     \
        }                                                                                                                               \
    }

#define CHECK_STORAGE_TEXTURES                                                                                              \
    RenderPass *rp = (RenderPass *)render_pass;                                                                             \
    for (Uint32 color_target_index = 0; color_target_index < rp->num_color_targets; color_target_index += 1) {              \
        for (Uint32 texture_sampler_index = 0; texture_sampler_index < num_bindings; texture_sampler_index += 1) {          \
            if (rp->color_targets[color_target_index] == storage_textures[texture_sampler_index]) {                         \
                SDL_assert_release(!"Texture cannot be simultaneously bound as a color target and a storage texture!");     \
            }                                                                                                               \
        }                                                                                                                   \
    }                                                                                                                       \
                                                                                                                            \
    for (Uint32 texture_sampler_index = 0; texture_sampler_index < num_bindings; texture_sampler_index += 1) {              \
        if (rp->depth_stencil_target != NULL && rp->depth_stencil_target == storage_textures[texture_sampler_index]) {      \
            SDL_assert_release(!"Texture cannot be simultaneously bound as a depth stencil target and a storage texture!"); \
        }                                                                                                                   \
    }
#else
#define CHECK_SAMPLER_TEXTURES
#define CHECK_STORAGE_TEXTURES
#endif

#define CHECK_GRAPHICS_PIPELINE_BOUND                                                   \
    if (!((RenderPass *)render_pass)->graphics_pipeline) { \
        SDL_assert_release(!"Graphics pipeline not bound!");                            \
        return;                                                                         \
    }

#define CHECK_COMPUTEPASS                                     \
    if (!((Pass *)compute_pass)->in_progress) {                 \
        SDL_assert_release(!"Compute pass not in progress!"); \
        return;                                               \
    }

#define CHECK_COMPUTE_PIPELINE_BOUND                                                        \
    if (!((ComputePass *)compute_pass)->compute_pipeline) { \
        SDL_assert_release(!"Compute pipeline not bound!");                                 \
        return;                                                                             \
    }

#define CHECK_COPYPASS                                     \
    if (!((Pass *)copy_pass)->in_progress) {                 \
        SDL_assert_release(!"Copy pass not in progress!"); \
        return;                                            \
    }

#define CHECK_ACCELERATIONSTRUCTUREPASS                                      \
    if (!((Pass *)as_pass)->in_progress) {                                   \
        SDL_assert_release(!"Acceleration structure pass not in progress!"); \
        return;                                                              \
    }

#define CHECK_TEXTUREFORMAT_ENUM_INVALID(enumval, retval)     \
    if (enumval <= SDL_GPU_TEXTUREFORMAT_INVALID || enumval >= SDL_GPU_TEXTUREFORMAT_MAX_ENUM_VALUE) {               \
        SDL_assert_release(!"Invalid texture format enum!"); \
        return retval;                                       \
    }

#define CHECK_VERTEXELEMENTFORMAT_ENUM_INVALID(enumval, retval)       \
    if (enumval <= SDL_GPU_VERTEXELEMENTFORMAT_INVALID || enumval >= SDL_GPU_VERTEXELEMENTFORMAT_MAX_ENUM_VALUE) {  \
        SDL_assert_release(!"Invalid vertex format enum!");          \
        return retval;                                               \
    }

#define CHECK_COMPAREOP_ENUM_INVALID(enumval, retval)                              \
    if (enumval <= SDL_GPU_COMPAREOP_INVALID || enumval >= SDL_GPU_COMPAREOP_MAX_ENUM_VALUE) { \
        SDL_assert_release(!"Invalid compare op enum!");                          \
        return retval;                                                            \
    }

#define CHECK_STENCILOP_ENUM_INVALID(enumval, retval)                                \
    if (enumval <= SDL_GPU_STENCILOP_INVALID || enumval >= SDL_GPU_STENCILOP_MAX_ENUM_VALUE) { \
        SDL_assert_release(!"Invalid stencil op enum!");                            \
        return retval;                                                              \
    }

#define CHECK_BLENDOP_ENUM_INVALID(enumval, retval)                              \
    if (enumval <= SDL_GPU_BLENDOP_INVALID || enumval >= SDL_GPU_BLENDOP_MAX_ENUM_VALUE) { \
        SDL_assert_release(!"Invalid blend op enum!");                          \
        return retval;                                                          \
    }

#define CHECK_BLENDFACTOR_ENUM_INVALID(enumval, retval)                                  \
    if (enumval <= SDL_GPU_BLENDFACTOR_INVALID || enumval >= SDL_GPU_BLENDFACTOR_MAX_ENUM_VALUE) { \
        SDL_assert_release(!"Invalid blend factor enum!");                              \
        return retval;                                                                  \
    }

#define CHECK_SWAPCHAINCOMPOSITION_ENUM_INVALID(enumval, retval)    \
    if (enumval < 0 || enumval >= SDL_GPU_SWAPCHAINCOMPOSITION_MAX_ENUM_VALUE) {              \
        SDL_assert_release(!"Invalid swapchain composition enum!"); \
        return retval;                                              \
    }

#define CHECK_PRESENTMODE_ENUM_INVALID(enumval, retval)    \
    if (enumval < 0 || enumval >= SDL_GPU_PRESENTMODE_MAX_ENUM_VALUE) {              \
        SDL_assert_release(!"Invalid present mode enum!"); \
        return retval;                                     \
    }

#define COMMAND_BUFFER_DEVICE \
    ((CommandBufferCommonHeader *)command_buffer)->device

#define RENDERPASS_COMMAND_BUFFER \
    ((RenderPass *)render_pass)->command_buffer

#define RENDERPASS_DEVICE \
    ((CommandBufferCommonHeader *)RENDERPASS_COMMAND_BUFFER)->device

#define RENDERPASS_BOUND_PIPELINE \
    ((RenderPass *)render_pass)->graphics_pipeline

#define COMPUTEPASS_COMMAND_BUFFER \
    ((Pass *)compute_pass)->command_buffer

#define COMPUTEPASS_DEVICE \
    ((CommandBufferCommonHeader *)COMPUTEPASS_COMMAND_BUFFER)->device

#define COMPUTEPASS_BOUND_PIPELINE \
    ((ComputePass *)compute_pass)->compute_pipeline

#define COPYPASS_COMMAND_BUFFER \
    ((Pass *)copy_pass)->command_buffer

#define COPYPASS_DEVICE \
    ((CommandBufferCommonHeader *)COPYPASS_COMMAND_BUFFER)->device

#define ACCELERATIONSTRUCTUREPASS_COMMAND_BUFFER \
    ((Pass *)as_pass)->command_buffer

#define ACCELERATIONSTRUCTUREPASS_DEVICE \
    ((CommandBufferCommonHeader *)ACCELERATIONSTRUCTUREPASS_COMMAND_BUFFER)->device

static bool TextureFormatIsStorageWritable[] = {
    false, // INVALID
    false, // A8_UNORM
    true,  // R8_UNORM
    true,  // R8G8_UNORM
    true,  // R8G8B8A8_UNORM
    true,  // R16_UNORM
    true,  // R16G16_UNORM
    true,  // R16G16B16A16_UNORM
    true,  // R10G10B10A2_UNORM
    false, // B5G6R5_UNORM
    false, // B5G5R5A1_UNORM
    false, // B4G4R4A4_UNORM
    false, // B8G8R8A8_UNORM
    false, // BC1_UNORM
    false, // BC2_UNORM
    false, // BC3_UNORM
    false, // BC4_UNORM
    false, // BC5_UNORM
    false, // BC7_UNORM
    false, // BC6H_FLOAT
    false, // BC6H_UFLOAT
    true,  // R8_SNORM
    true,  // R8G8_SNORM
    true,  // R8G8B8A8_SNORM
    true,  // R16_SNORM
    true,  // R16G16_SNORM
    true,  // R16G16B16A16_SNORM
    true,  // R16_FLOAT
    true,  // R16G16_FLOAT
    true,  // R16G16B16A16_FLOAT
    true,  // R32_FLOAT
    true,  // R32G32_FLOAT
    true,  // R32G32B32A32_FLOAT
    true,  // R11G11B10_UFLOAT
    true,  // R8_UINT
    true,  // R8G8_UINT
    true,  // R8G8B8A8_UINT
    true,  // R16_UINT
    true,  // R16G16_UINT
    true,  // R16G16B16A16_UINT
    true,  // R32_UINT
    true,  // R32G32_UINT
    true,  // R32G32B32A32_UINT
    true,  // R8_INT
    true,  // R8G8_INT
    true,  // R8G8B8A8_INT
    true,  // R16_INT
    true,  // R16G16_INT
    true,  // R16G16B16A16_INT
    true,  // R32_INT
    true,  // R32G32_INT
    true,  // R32G32B32A32_INT
    false, // R8G8B8A8_UNORM_SRGB
    false, // B8G8R8A8_UNORM_SRGB
    false, // BC1_UNORM_SRGB
    false, // BC3_UNORM_SRGB
    false, // BC3_UNORM_SRGB
    false, // BC7_UNORM_SRGB
    false, // D16_UNORM
    false, // D24_UNORM
    false, // D32_FLOAT
    false, // D24_UNORM_S8_UINT
    false, // D32_FLOAT_S8_UINT
    false, // ASTC_4x4_UNORM
    false, // ASTC_5x4_UNORM
    false, // ASTC_5x5_UNORM
    false, // ASTC_6x5_UNORM
    false, // ASTC_6x6_UNORM
    false, // ASTC_8x5_UNORM
    false, // ASTC_8x6_UNORM
    false, // ASTC_8x8_UNORM
    false, // ASTC_10x5_UNORM
    false, // ASTC_10x6_UNORM
    false, // ASTC_10x8_UNORM
    false, // ASTC_10x10_UNORM
    false, // ASTC_12x10_UNORM
    false, // ASTC_12x12_UNORM
    false, // ASTC_4x4_UNORM_SRGB
    false, // ASTC_5x4_UNORM_SRGB
    false, // ASTC_5x5_UNORM_SRGB
    false, // ASTC_6x5_UNORM_SRGB
    false, // ASTC_6x6_UNORM_SRGB
    false, // ASTC_8x5_UNORM_SRGB
    false, // ASTC_8x6_UNORM_SRGB
    false, // ASTC_8x8_UNORM_SRGB
    false, // ASTC_10x5_UNORM_SRGB
    false, // ASTC_10x6_UNORM_SRGB
    false, // ASTC_10x8_UNORM_SRGB
    false, // ASTC_10x10_UNORM_SRGB
    false, // ASTC_12x10_UNORM_SRGB
    false, // ASTC_12x12_UNORM_SRGB
    false, // ASTC_4x4_FLOAT
    false, // ASTC_5x4_FLOAT
    false, // ASTC_5x5_FLOAT
    false, // ASTC_6x5_FLOAT
    false, // ASTC_6x6_FLOAT
    false, // ASTC_8x5_FLOAT
    false, // ASTC_8x6_FLOAT
    false, // ASTC_8x8_FLOAT
    false, // ASTC_10x5_FLOAT
    false, // ASTC_10x6_FLOAT
    false, // ASTC_10x8_FLOAT
    false, // ASTC_10x10_FLOAT
    false, // ASTC_12x10_FLOAT
    false  // ASTC_12x12_FLOAT
};

// Drivers

#ifndef SDL_GPU_DISABLED
static const SDL_GPUBootstrap *backends[] = {
#ifdef SDL_GPU_PRIVATE
    &PrivateGPUDriver,
#endif
#ifdef SDL_GPU_METAL
    &MetalDriver,
#endif
#ifdef SDL_GPU_D3D12
    &D3D12Driver,
#endif
#ifdef SDL_GPU_VULKAN
    &VulkanDriver,
#endif
#ifdef SDL_GPU_WEBGPU
    &WebGPUDriver,
#endif
    NULL
};
#endif // !SDL_GPU_DISABLED

// Internal Utility Functions

SDL_GPUGraphicsPipeline *SDL_GPU_FetchBlitPipeline(
    SDL_GPUDevice *device,
    SDL_GPUTextureType source_texture_type,
    SDL_GPUTextureFormat destination_format,
    SDL_GPUShader *blit_vertex_shader,
    SDL_GPUShader *blit_from_2d_shader,
    SDL_GPUShader *blit_from_2d_array_shader,
    SDL_GPUShader *blit_from_3d_shader,
    SDL_GPUShader *blit_from_cube_shader,
    SDL_GPUShader *blit_from_cube_array_shader,
    BlitPipelineCacheEntry **blit_pipelines,
    Uint32 *blit_pipeline_count,
    Uint32 *blit_pipeline_capacity)
{
    SDL_GPUGraphicsPipelineCreateInfo blit_pipeline_create_info;
    SDL_GPUColorTargetDescription color_target_desc;
    SDL_GPUGraphicsPipeline *pipeline;

    if (blit_pipeline_count == NULL) {
        // use pre-created, format-agnostic pipelines
        return (*blit_pipelines)[source_texture_type].pipeline;
    }

    for (Uint32 i = 0; i < *blit_pipeline_count; i += 1) {
        if ((*blit_pipelines)[i].type == source_texture_type && (*blit_pipelines)[i].format == destination_format) {
            return (*blit_pipelines)[i].pipeline;
        }
    }

    // No pipeline found, we'll need to make one!
    SDL_zero(blit_pipeline_create_info);

    SDL_zero(color_target_desc);
    color_target_desc.blend_state.color_write_mask = 0xF;
    color_target_desc.format = destination_format;

    blit_pipeline_create_info.target_info.color_target_descriptions = &color_target_desc;
    blit_pipeline_create_info.target_info.num_color_targets = 1;
    blit_pipeline_create_info.target_info.depth_stencil_format = SDL_GPU_TEXTUREFORMAT_D16_UNORM; // arbitrary
    blit_pipeline_create_info.target_info.has_depth_stencil_target = false;

    blit_pipeline_create_info.vertex_shader = blit_vertex_shader;
    if (source_texture_type == SDL_GPU_TEXTURETYPE_CUBE) {
        blit_pipeline_create_info.fragment_shader = blit_from_cube_shader;
    } else if (source_texture_type == SDL_GPU_TEXTURETYPE_CUBE_ARRAY) {
        blit_pipeline_create_info.fragment_shader = blit_from_cube_array_shader;
    }  else if (source_texture_type == SDL_GPU_TEXTURETYPE_2D_ARRAY) {
        blit_pipeline_create_info.fragment_shader = blit_from_2d_array_shader;
    } else if (source_texture_type == SDL_GPU_TEXTURETYPE_3D) {
        blit_pipeline_create_info.fragment_shader = blit_from_3d_shader;
    } else {
        blit_pipeline_create_info.fragment_shader = blit_from_2d_shader;
    }
    blit_pipeline_create_info.rasterizer_state.enable_depth_clip = device->default_enable_depth_clip;

    blit_pipeline_create_info.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
    blit_pipeline_create_info.multisample_state.enable_mask = false;

    blit_pipeline_create_info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;

    pipeline = SDL_CreateGPUGraphicsPipeline(
        device,
        &blit_pipeline_create_info);

    if (pipeline == NULL) {
        SDL_SetError("Failed to create GPU pipeline for blit");
        return NULL;
    }

    // Cache the new pipeline
    EXPAND_ARRAY_IF_NEEDED(
        (*blit_pipelines),
        BlitPipelineCacheEntry,
        *blit_pipeline_count + 1,
        *blit_pipeline_capacity,
        *blit_pipeline_capacity * 2);

    (*blit_pipelines)[*blit_pipeline_count].pipeline = pipeline;
    (*blit_pipelines)[*blit_pipeline_count].type = source_texture_type;
    (*blit_pipelines)[*blit_pipeline_count].format = destination_format;
    *blit_pipeline_count += 1;

    return pipeline;
}

void SDL_GPU_BlitCommon(
    SDL_GPUCommandBuffer *command_buffer,
    const SDL_GPUBlitInfo *info,
    SDL_GPUSampler *blit_linear_sampler,
    SDL_GPUSampler *blit_nearest_sampler,
    SDL_GPUShader *blit_vertex_shader,
    SDL_GPUShader *blit_from_2d_shader,
    SDL_GPUShader *blit_from_2d_array_shader,
    SDL_GPUShader *blit_from_3d_shader,
    SDL_GPUShader *blit_from_cube_shader,
    SDL_GPUShader *blit_from_cube_array_shader,
    BlitPipelineCacheEntry **blit_pipelines,
    Uint32 *blit_pipeline_count,
    Uint32 *blit_pipeline_capacity)
{
    CommandBufferCommonHeader *cmdbufHeader = (CommandBufferCommonHeader *)command_buffer;
    SDL_GPURenderPass *render_pass;
    TextureCommonHeader *src_header = (TextureCommonHeader *)info->source.texture;
    TextureCommonHeader *dst_header = (TextureCommonHeader *)info->destination.texture;
    SDL_GPUGraphicsPipeline *blit_pipeline;
    SDL_GPUColorTargetInfo color_target_info;
    SDL_GPUViewport viewport;
    SDL_GPUTextureSamplerBinding texture_sampler_binding;
    BlitFragmentUniforms blit_fragment_uniforms;
    Uint32 src_width, src_height;
    Uint32 layer_divisor;

    blit_pipeline = SDL_GPU_FetchBlitPipeline(
        cmdbufHeader->device,
        src_header->info.type,
        dst_header->info.format,
        blit_vertex_shader,
        blit_from_2d_shader,
        blit_from_2d_array_shader,
        blit_from_3d_shader,
        blit_from_cube_shader,
        blit_from_cube_array_shader,
        blit_pipelines,
        blit_pipeline_count,
        blit_pipeline_capacity);

    SDL_assert(blit_pipeline != NULL);

    color_target_info.load_op = info->load_op;
    color_target_info.clear_color = info->clear_color;
    color_target_info.store_op = SDL_GPU_STOREOP_STORE;

    color_target_info.texture = info->destination.texture;
    color_target_info.mip_level = info->destination.mip_level;
    color_target_info.layer_or_depth_plane = info->destination.layer_or_depth_plane;
    color_target_info.cycle = info->cycle;

    render_pass = SDL_BeginGPURenderPass(
        command_buffer,
        &color_target_info,
        1,
        NULL);

    viewport.x = (float)info->destination.x;
    viewport.y = (float)info->destination.y;
    viewport.w = (float)info->destination.w;
    viewport.h = (float)info->destination.h;
    viewport.min_depth = 0;
    viewport.max_depth = 1;

    SDL_SetGPUViewport(
        render_pass,
        &viewport);

    SDL_BindGPUGraphicsPipeline(
        render_pass,
        blit_pipeline);

    texture_sampler_binding.texture = info->source.texture;
    texture_sampler_binding.sampler =
        info->filter == SDL_GPU_FILTER_NEAREST ? blit_nearest_sampler : blit_linear_sampler;

    SDL_BindGPUFragmentSamplers(
        render_pass,
        0,
        &texture_sampler_binding,
        1);

    src_width = SDL_max(1u, src_header->info.width >> info->source.mip_level);
    src_height = SDL_max(1u, src_header->info.height >> info->source.mip_level);
    blit_fragment_uniforms.left = (float)info->source.x / src_width;
    blit_fragment_uniforms.top = (float)info->source.y / src_height;
    blit_fragment_uniforms.width = (float)info->source.w / src_width;
    blit_fragment_uniforms.height = (float)info->source.h / src_height;
    blit_fragment_uniforms.mip_level = info->source.mip_level;

    layer_divisor = (src_header->info.type == SDL_GPU_TEXTURETYPE_3D) ? src_header->info.layer_count_or_depth : 1;
    blit_fragment_uniforms.layer_or_depth = (float)info->source.layer_or_depth_plane / layer_divisor;

    if (info->flip_mode & SDL_FLIP_HORIZONTAL) {
        blit_fragment_uniforms.left += blit_fragment_uniforms.width;
        blit_fragment_uniforms.width *= -1;
    }

    if (info->flip_mode & SDL_FLIP_VERTICAL) {
        blit_fragment_uniforms.top += blit_fragment_uniforms.height;
        blit_fragment_uniforms.height *= -1;
    }

    SDL_PushGPUFragmentUniformData(
        command_buffer,
        0,
        &blit_fragment_uniforms,
        sizeof(blit_fragment_uniforms));

    SDL_DrawGPUPrimitives(render_pass, 3, 1, 0, 0);
    SDL_EndGPURenderPass(render_pass);
}

static bool SDL_GPU_CheckStorageTextures(
    SDL_GPUTexture *const *storage_textures,
    Uint32 num_bindings)
{
    for (Uint32 i = 0; i < num_bindings; i += 1) {
        if (storage_textures[i] == NULL) {
            SDL_assert_release(!"Storage texture cannot be NULL!");
            return false;
        }
    }
    return true;
}

static bool SDL_GPU_CheckStorageBuffers(
    SDL_GPUBuffer *const *storage_buffers,
    Uint32 num_bindings)
{
    for (Uint32 i = 0; i < num_bindings; i += 1) {
        if (storage_buffers[i] == NULL) {
            SDL_assert_release(!"Storage buffer cannot be NULL!");
            return false;
        }
    }
    return true;
}

static bool SDL_GPU_CheckSamplerBindings(
    const SDL_GPUTextureSamplerBinding *texture_sampler_bindings,
    Uint32 num_bindings)
{
    for (Uint32 i = 0; i < num_bindings; i += 1) {
        TextureCommonHeader *texture_header = (TextureCommonHeader *)texture_sampler_bindings[i].texture;
        if (texture_header == NULL) {
            SDL_assert_release(!"Sampler binding texture cannot be NULL!");
            return false;
        }
        if (texture_header->info.sample_count > SDL_GPU_SAMPLECOUNT_1) {
            SDL_assert_release(!"Multisample textures cannot be bound as samplers!");
            return false;
        }
    }
    return true;
}

static bool SDL_GPU_CheckGraphicsBindings(SDL_GPURenderPass *render_pass)
{
    RenderPass *rp = (RenderPass *)render_pass;
    GraphicsPipelineCommonHeader *pipeline = (GraphicsPipelineCommonHeader *)RENDERPASS_BOUND_PIPELINE;
    for (Uint32 i = 0; i < pipeline->num_vertex_samplers; i += 1) {
        if (!rp->vertex_sampler_bound[i]) {
            SDL_assert_release(!"Missing vertex sampler binding!");
            return false;
        }
    }
    for (Uint32 i = 0; i < pipeline->num_vertex_readonly_storage_textures; i += 1) {
        if (!rp->vertex_storage_texture_bound[i]) {
            SDL_assert_release(!"Missing vertex storage texture binding!");
            return false;
        }
    }
    for (Uint32 i = 0; i < pipeline->num_vertex_readonly_storage_buffers; i += 1) {
        if (!rp->vertex_storage_buffer_bound[i]) {
            SDL_assert_release(!"Missing vertex storage buffer binding!");
            return false;
        }
    }
    for (Uint32 i = 0; i < pipeline->num_fragment_samplers; i += 1) {
        if (!rp->fragment_sampler_bound[i]) {
            SDL_assert_release(!"Missing fragment sampler binding!");
            return false;
        }
    }
    for (Uint32 i = 0; i < pipeline->num_fragment_readonly_storage_textures; i += 1) {
        if (!rp->fragment_storage_texture_bound[i]) {
            SDL_assert_release(!"Missing fragment storage texture binding!");
            return false;
        }
    }
    for (Uint32 i = 0; i < pipeline->num_fragment_readonly_storage_buffers; i += 1) {
        if (!rp->fragment_storage_buffer_bound[i]) {
            SDL_assert_release(!"Missing fragment storage buffer binding!");
            return false;
        }
    }
    return true;
}

static bool SDL_GPU_CheckComputeBindings(SDL_GPUComputePass *compute_pass)
{
    ComputePass *cp = (ComputePass *)compute_pass;
    ComputePipelineCommonHeader *pipeline = (ComputePipelineCommonHeader *)COMPUTEPASS_BOUND_PIPELINE;
    for (Uint32 i = 0; i < pipeline->numSamplers; i += 1) {
        if (!cp->sampler_bound[i]) {
            SDL_assert_release(!"Missing compute sampler binding!");
            return false;
        }
    }
    for (Uint32 i = 0; i < pipeline->numReadonlyStorageTextures; i += 1) {
        if (!cp->read_only_storage_texture_bound[i]) {
            SDL_assert_release(!"Missing compute readonly storage texture binding!");
            return false;
        }
    }
    for (Uint32 i = 0; i < pipeline->numReadonlyStorageBuffers; i += 1) {
        if (!cp->read_only_storage_buffer_bound[i]) {
            SDL_assert_release(!"Missing compute readonly storage buffer binding!");
            return false;
        }
    }
    for (Uint32 i = 0; i < pipeline->numReadWriteStorageTextures; i += 1) {
        if (!cp->read_write_storage_texture_bound[i]) {
            SDL_assert_release(!"Missing compute read-write storage texture binding!");
            return false;
        }
    }
    for (Uint32 i = 0; i < pipeline->numReadWriteStorageBuffers; i += 1) {
        if (!cp->read_write_storage_buffer_bound[i]) {
            SDL_assert_release(!"Missing compute read-write storage buffer binding!");
            return false;
        }
    }
    for (Uint32 i = 0; i < pipeline->numAccelerationStructures; i += 1) {
        if (!cp->acceleration_structure_bound[i]) {
            SDL_assert_release(!"Missing compute acceleration structure binding!");
            return false;
        }
    }
    return true;
}

// Driver Functions

#ifndef SDL_GPU_DISABLED
static const SDL_GPUBootstrap * SDL_GPUSelectBackend(SDL_PropertiesID props)
{
    Uint32 i;
    const char *gpudriver;
    SDL_VideoDevice *_this = SDL_GetVideoDevice();

    if (_this == NULL) {
        SDL_SetError("Video subsystem not initialized");
        return NULL;
    }

#ifndef HAVE_GPU_OPENXR
    if (SDL_GetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_XR_ENABLE_BOOLEAN, false)) {
        SDL_SetError("OpenXR is not enabled in this build of SDL");
        return NULL;
    }
#endif

    gpudriver = SDL_GetHint(SDL_HINT_GPU_DRIVER);
    if (gpudriver == NULL) {
        gpudriver = SDL_GetStringProperty(props, SDL_PROP_GPU_DEVICE_CREATE_NAME_STRING, NULL);
    }

    // Environment/Properties override...
    if (gpudriver != NULL) {
        for (i = 0; backends[i]; i += 1) {
            if (SDL_strcasecmp(gpudriver, backends[i]->name) == 0) {
                if (backends[i]->PrepareDriver(_this, props)) {
                    return backends[i];
                }
            }
        }

        SDL_SetError("SDL_HINT_GPU_DRIVER %s unsupported!", gpudriver);
        return NULL;
    }

    for (i = 0; backends[i]; i += 1) {
        if (backends[i]->PrepareDriver(_this, props)) {
            return backends[i];
        }
    }

    SDL_SetError("No supported SDL_GPU backend found!");
    return NULL;
}

static void SDL_GPU_FillProperties(
    SDL_PropertiesID props,
    SDL_GPUShaderFormat format_flags,
    bool debug_mode,
    const char *name)
{
    if (format_flags & SDL_GPU_SHADERFORMAT_PRIVATE) {
        SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_PRIVATE_BOOLEAN, true);
    }
    if (format_flags & SDL_GPU_SHADERFORMAT_SPIRV) {
        SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_SPIRV_BOOLEAN, true);
    }
    if (format_flags & SDL_GPU_SHADERFORMAT_DXBC) {
        SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_DXBC_BOOLEAN, true);
    }
    if (format_flags & SDL_GPU_SHADERFORMAT_DXIL) {
        SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_DXIL_BOOLEAN, true);
    }
    if (format_flags & SDL_GPU_SHADERFORMAT_MSL) {
        SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_MSL_BOOLEAN, true);
    }
    if (format_flags & SDL_GPU_SHADERFORMAT_METALLIB) {
        SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_METALLIB_BOOLEAN, true);
    }
    if (format_flags & SDL_GPU_SHADERFORMAT_WGSL) {
        SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_WGSL_BOOLEAN, true);
    }
    SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_DEBUGMODE_BOOLEAN, debug_mode);
    SDL_SetStringProperty(props, SDL_PROP_GPU_DEVICE_CREATE_NAME_STRING, name);
}
#endif // SDL_GPU_DISABLED

bool SDL_GPUSupportsShaderFormats(
    SDL_GPUShaderFormat format_flags,
    const char *name)
{
#ifndef SDL_GPU_DISABLED
    bool result;
    SDL_PropertiesID props = SDL_CreateProperties();
    SDL_GPU_FillProperties(props, format_flags, false, name);
    result = SDL_GPUSupportsProperties(props);
    SDL_DestroyProperties(props);
    return result;
#else
    SDL_SetError("SDL not built with GPU support");
    return false;
#endif
}

bool SDL_GPUSupportsProperties(SDL_PropertiesID props)
{
#ifndef SDL_GPU_DISABLED
    return (SDL_GPUSelectBackend(props) != NULL);
#else
    SDL_SetError("SDL not built with GPU support");
    return false;
#endif
}

SDL_GPUDevice *SDL_CreateGPUDevice(
    SDL_GPUShaderFormat format_flags,
    bool debug_mode,
    const char *name)
{
#ifndef SDL_GPU_DISABLED
    SDL_GPUDevice *result;
    SDL_PropertiesID props = SDL_CreateProperties();
    SDL_GPU_FillProperties(props, format_flags, debug_mode, name);
    result = SDL_CreateGPUDeviceWithProperties(props);
    SDL_DestroyProperties(props);
    return result;
#else
    SDL_SetError("SDL not built with GPU support");
    return NULL;
#endif // SDL_GPU_DISABLED
}

SDL_GPUDevice *SDL_CreateGPUDeviceWithProperties(SDL_PropertiesID props)
{
#ifndef SDL_GPU_DISABLED
    bool debug_mode;
    bool preferLowPower;
    SDL_GPUDevice *result = NULL;
    const SDL_GPUBootstrap *selectedBackend;

    selectedBackend = SDL_GPUSelectBackend(props);
    if (selectedBackend != NULL) {
        SDL_DebugLogBackend("gpu", selectedBackend->name);
        debug_mode = SDL_GetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_DEBUGMODE_BOOLEAN, true);
        preferLowPower = SDL_GetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_PREFERLOWPOWER_BOOLEAN, false);

        result = selectedBackend->CreateDevice(debug_mode, preferLowPower, props);
        if (result != NULL) {
            result->backend = selectedBackend->name;
            result->debug_mode = debug_mode;
            if (SDL_GetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_DEPTH_CLAMPING_BOOLEAN, true)) {
                result->default_enable_depth_clip = false;
            } else {
                result->default_enable_depth_clip = true;
                result->validate_feature_depth_clamp_disabled = true;
            }
            if (!SDL_GetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_ANISOTROPY_BOOLEAN, true)) {
                result->validate_feature_anisotropy_disabled = true;
            }
            if (!SDL_GetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_VERTEX_STAGE_STORAGE_WRITE_BOOLEAN, true)) {
                result->validate_feature_vertex_storage_write_disabled = true;
            }
            SDL_PropertiesID deviceProps = result->GetDeviceProperties(result);
            result->supports_draw_indirect_count = SDL_GetBooleanProperty(
                deviceProps,
                SDL_PROP_GPU_DEVICE_CAP_DRAW_INDIRECT_COUNT_BOOLEAN,
                false);
            result->supports_timestamp_queries = SDL_GetBooleanProperty(
                deviceProps,
                SDL_PROP_GPU_DEVICE_CAP_TIMESTAMP_QUERIES_BOOLEAN,
                false);
            result->supports_standalone_timestamps = SDL_GetBooleanProperty(
                deviceProps,
                SDL_PROP_GPU_DEVICE_CAP_STANDALONE_TIMESTAMPS_BOOLEAN,
                false);
            result->supports_persistent_mapped_buffers = SDL_GetBooleanProperty(
                deviceProps,
                SDL_PROP_GPU_DEVICE_CAP_PERSISTENT_MAPPED_BUFFERS_BOOLEAN,
                false);
            result->supports_bindless = SDL_GetBooleanProperty(
                deviceProps,
                SDL_PROP_GPU_DEVICE_CAP_BINDLESS_RESOURCES_BOOLEAN,
                false);
            if (result->supports_bindless) {
                Sint64 maxTex = SDL_GetNumberProperty(deviceProps, SDL_PROP_GPU_DEVICE_CAP_BINDLESS_MAX_TEXTURES_NUMBER, 0);
                Sint64 maxSmp = SDL_GetNumberProperty(deviceProps, SDL_PROP_GPU_DEVICE_CAP_BINDLESS_MAX_SAMPLERS_NUMBER, 0);
                Sint64 maxBuf = SDL_GetNumberProperty(deviceProps, SDL_PROP_GPU_DEVICE_CAP_BINDLESS_MAX_BUFFERS_NUMBER, 0);
                result->bindless_max_textures = (maxTex > 0) ? (Uint32)maxTex : 0;
                result->bindless_max_samplers = (maxSmp > 0) ? (Uint32)maxSmp : 0;
                result->bindless_max_buffers = (maxBuf > 0) ? (Uint32)maxBuf : 0;
            }
            result->supports_raytracing_inline = SDL_GetBooleanProperty(
                deviceProps,
                SDL_PROP_GPU_DEVICE_CAP_RAYTRACING_INLINE_BOOLEAN,
                false);
            result->supports_raytracing_compaction = SDL_GetBooleanProperty(
                deviceProps,
                SDL_PROP_GPU_DEVICE_CAP_RAYTRACING_COMPACTION_BOOLEAN,
                false);
            if (result->supports_raytracing_inline) {
                Sint64 scratchAlign = SDL_GetNumberProperty(
                    deviceProps,
                    SDL_PROP_GPU_DEVICE_CAP_RAYTRACING_SCRATCH_ALIGNMENT_NUMBER,
                    0);
                result->raytracing_scratch_alignment = (scratchAlign > 0) ? (Uint32)scratchAlign : 1u;
            }
            {
                Sint64 maxMultiviewViews = SDL_GetNumberProperty(
                    deviceProps,
                    SDL_PROP_GPU_DEVICE_CAP_MULTIVIEW_MAX_VIEWS_NUMBER,
                    0);
                result->max_multiview_views = (maxMultiviewViews > 0) ? (Uint32)SDL_min(maxMultiviewViews, (Sint64)32) : 0;
                result->supports_multiview_msaa = SDL_GetBooleanProperty(
                    deviceProps,
                    SDL_PROP_GPU_DEVICE_CAP_MULTIVIEW_MSAA_BOOLEAN,
                    false);
                Sint64 maxViewports = SDL_GetNumberProperty(
                    deviceProps,
                    SDL_PROP_GPU_DEVICE_CAP_MAX_VIEWPORTS_NUMBER,
                    1);
                result->max_viewports = (maxViewports > 0) ? (Uint32)SDL_min(maxViewports, (Sint64)MAX_VIEWPORT_COUNT) : 1;
            }
            SDL_zero(result->foveation_caps);
            if (result->GetFoveationCapabilities) {
                result->GetFoveationCapabilities(result->driverData, &result->foveation_caps);
            }
            if (deviceProps != 0) {
                SDL_SetNumberProperty(
                    deviceProps,
                    SDL_PROP_GPU_DEVICE_CAP_FOVEATION_METHOD_NUMBER,
                    (Sint64)result->foveation_caps.method);
                SDL_SetNumberProperty(
                    deviceProps,
                    SDL_PROP_GPU_DEVICE_CAP_FOVEATION_TILE_WIDTH_NUMBER,
                    (Sint64)result->foveation_caps.tile_width);
                SDL_SetNumberProperty(
                    deviceProps,
                    SDL_PROP_GPU_DEVICE_CAP_FOVEATION_TILE_HEIGHT_NUMBER,
                    (Sint64)result->foveation_caps.tile_height);
                SDL_SetNumberProperty(
                    deviceProps,
                    SDL_PROP_GPU_DEVICE_CAP_FOVEATION_MAX_LAYERS_NUMBER,
                    (Sint64)result->foveation_caps.max_layers);
                SDL_SetBooleanProperty(
                    deviceProps,
                    SDL_PROP_GPU_DEVICE_CAP_FOVEATION_DYNAMIC_BOOLEAN,
                    result->foveation_caps.supports_dynamic_update);
                SDL_SetBooleanProperty(
                    deviceProps,
                    SDL_PROP_GPU_DEVICE_CAP_FOVEATION_OFFSET_BOOLEAN,
                    result->foveation_caps.supports_offset);
                SDL_SetBooleanProperty(
                    deviceProps,
                    SDL_PROP_GPU_DEVICE_CAP_FOVEATION_COMPUTE_WRITE_BOOLEAN,
                    result->foveation_caps.supports_compute_write);
                SDL_SetBooleanProperty(
                    deviceProps,
                    SDL_PROP_GPU_DEVICE_CAP_FOVEATION_SUBSAMPLED_BOOLEAN,
                    result->foveation_caps.supports_subsampled_attachments);
            }
        }
    }
    return result;
#else
    SDL_SetError("SDL not built with GPU support");
    return NULL;
#endif // SDL_GPU_DISABLED
}

void SDL_DestroyGPUDevice(SDL_GPUDevice *device)
{
    CHECK_DEVICE_MAGIC(device, );
    device->DestroyDevice(device);
}

XrResult SDL_DestroyGPUXRSwapchain(SDL_GPUDevice *device, XrSwapchain swapchain, SDL_GPUTexture **swapchainImages)
{
    CHECK_DEVICE_MAGIC(device, XR_ERROR_HANDLE_INVALID);

    return device->DestroyXRSwapchain(device->driverData, swapchain, swapchainImages);
}

int SDL_GetNumGPUDrivers(void)
{
#ifndef SDL_GPU_DISABLED
    return SDL_arraysize(backends) - 1;
#else
    return 0;
#endif
}

const char * SDL_GetGPUDriver(int index)
{
    CHECK_PARAM(index < 0 || index >= SDL_GetNumGPUDrivers()) {
        SDL_InvalidParamError("index");
        return NULL;
    }
#ifndef SDL_GPU_DISABLED
    return backends[index]->name;
#else
    return NULL;
#endif
}

const char * SDL_GetGPUDeviceDriver(SDL_GPUDevice *device)
{
    CHECK_DEVICE_MAGIC(device, NULL);
    return device->backend;
}

SDL_GPUShaderFormat SDL_GetGPUShaderFormats(SDL_GPUDevice *device)
{
    CHECK_DEVICE_MAGIC(device, SDL_GPU_SHADERFORMAT_INVALID);
    return device->shader_formats;
}

SDL_PropertiesID SDL_GetGPUDeviceProperties(SDL_GPUDevice *device)
{
    CHECK_DEVICE_MAGIC(device, 0);
    return device->GetDeviceProperties(device);
}

bool SDL_GetGPUFoveationCapabilities(
    SDL_GPUDevice *device,
    SDL_GPUFoveationCapabilities *capabilities)
{
    CHECK_DEVICE_MAGIC(device, false);

    CHECK_PARAM(capabilities == NULL) {
        SDL_InvalidParamError("capabilities");
        return false;
    }

    *capabilities = device->foveation_caps;
    return true;
}

SDL_GPURasterizationRateMap *SDL_CreateGPURasterizationRateMap(
    SDL_GPUDevice *device,
    const SDL_GPURasterizationRateMapCreateInfo *createinfo)
{
    CHECK_DEVICE_MAGIC(device, NULL);

    CHECK_PARAM(createinfo == NULL) {
        SDL_InvalidParamError("createinfo");
        return NULL;
    }

    if (device->foveation_caps.method != SDL_GPU_FOVEATIONMETHOD_RASTERIZATION_RATE_MAP ||
        device->CreateRasterizationRateMap == NULL) {
        SDL_SetError("Parametric rasterization rate maps are not supported on this GPU device");
        return NULL;
    }

    if (createinfo->props != 0 &&
        SDL_GetPointerProperty(createinfo->props, SDL_PROP_GPU_RASTERIZATIONRATEMAP_CREATE_METAL_MAP_POINTER, NULL) != NULL) {
        if (SDL_strcmp(device->backend, "metal") != 0) {
            SDL_SetError("SDL_PROP_GPU_RASTERIZATIONRATEMAP_CREATE_METAL_MAP_POINTER is only supported on the Metal backend");
            return NULL;
        }
        return device->CreateRasterizationRateMap(device->driverData, createinfo);
    }

    if (createinfo->screen_width == 0 || createinfo->screen_height == 0) {
        SDL_SetError("Rasterization rate map screen_width and screen_height must be >= 1");
        return NULL;
    }

    if (createinfo->layers == NULL || createinfo->num_layers == 0) {
        SDL_SetError("Rasterization rate map requires at least one layer descriptor");
        return NULL;
    }

    if (createinfo->num_layers > device->foveation_caps.max_layers) {
        SDL_SetError("Rasterization rate map num_layers (%u) exceeds device limit (%u)",
                     createinfo->num_layers, (Uint32)device->foveation_caps.max_layers);
        return NULL;
    }

    for (Uint32 i = 0; i < createinfo->num_layers; i += 1) {
        const SDL_GPURasterizationRateLayerInfo *layer = &createinfo->layers[i];
        if (layer->horizontal_rates == NULL || layer->num_horizontal_rates == 0 ||
            layer->vertical_rates == NULL || layer->num_vertical_rates == 0) {
            SDL_SetError("Rasterization rate map layer %u requires non-empty horizontal and vertical rate arrays", i);
            return NULL;
        }
        for (Uint32 j = 0; j < layer->num_horizontal_rates; j += 1) {
            const float r = layer->horizontal_rates[j];
            if (SDL_isnan(r) || SDL_isinf(r) || r < 0.0f || r > 1.0f) {
                SDL_SetError("Rasterization rate map layer %u horizontal rate %u is out of range [0.0, 1.0]", i, j);
                return NULL;
            }
        }
        for (Uint32 j = 0; j < layer->num_vertical_rates; j += 1) {
            const float r = layer->vertical_rates[j];
            if (SDL_isnan(r) || SDL_isinf(r) || r < 0.0f || r > 1.0f) {
                SDL_SetError("Rasterization rate map layer %u vertical rate %u is out of range [0.0, 1.0]", i, j);
                return NULL;
            }
        }
    }

    return device->CreateRasterizationRateMap(device->driverData, createinfo);
}

void SDL_ReleaseGPURasterizationRateMap(
    SDL_GPUDevice *device,
    SDL_GPURasterizationRateMap *map)
{
    CHECK_DEVICE_MAGIC(device, );

    if (map == NULL) {
        return;
    }

    if (device->ReleaseRasterizationRateMap != NULL) {
        device->ReleaseRasterizationRateMap(device->driverData, map);
    }
}

bool SDL_GetGPURasterizationRateMapPhysicalSize(
    SDL_GPUDevice *device,
    SDL_GPURasterizationRateMap *map,
    Uint32 layer,
    Uint32 *width,
    Uint32 *height)
{
    CHECK_DEVICE_MAGIC(device, false);

    CHECK_PARAM(map == NULL) {
        SDL_InvalidParamError("map");
        return false;
    }

    const RasterizationRateMapCommonHeader *header = (const RasterizationRateMapCommonHeader *)map;
    if (layer >= header->num_layers) {
        SDL_SetError("Rasterization rate map layer %u out of range (num_layers=%u)", layer, header->num_layers);
        return false;
    }

    if (device->GetRasterizationRateMapPhysicalSize == NULL) {
        SDL_SetError("Parametric rasterization rate maps are not supported on this GPU device");
        return false;
    }

    return device->GetRasterizationRateMapPhysicalSize(device->driverData, map, layer, width, height);
}

bool SDL_GetGPURasterizationRateMapParameterData(
    SDL_GPUDevice *device,
    SDL_GPURasterizationRateMap *map,
    void *data,
    size_t *size,
    size_t *alignment)
{
    CHECK_DEVICE_MAGIC(device, false);

    CHECK_PARAM(map == NULL) {
        SDL_InvalidParamError("map");
        return false;
    }

    CHECK_PARAM(size == NULL) {
        SDL_InvalidParamError("size");
        return false;
    }

    if (device->GetRasterizationRateMapParameterData == NULL) {
        SDL_SetError("Parametric rasterization rate maps are not supported on this GPU device");
        return false;
    }

    return device->GetRasterizationRateMapParameterData(device->driverData, map, data, size, alignment);
}

bool SDL_MapGPURasterizationRateCoordinates(
    SDL_GPUDevice *device,
    SDL_GPURasterizationRateMap *map,
    Uint32 layer,
    bool screen_to_physical,
    float x,
    float y,
    float *out_x,
    float *out_y)
{
    CHECK_DEVICE_MAGIC(device, false);

    CHECK_PARAM(map == NULL) {
        SDL_InvalidParamError("map");
        return false;
    }

    CHECK_PARAM(out_x == NULL) {
        SDL_InvalidParamError("out_x");
        return false;
    }

    CHECK_PARAM(out_y == NULL) {
        SDL_InvalidParamError("out_y");
        return false;
    }

    const RasterizationRateMapCommonHeader *header = (const RasterizationRateMapCommonHeader *)map;
    if (layer >= header->num_layers) {
        SDL_SetError("Rasterization rate map layer %u out of range (num_layers=%u)", layer, header->num_layers);
        return false;
    }

    if (device->MapRasterizationRateCoordinates == NULL) {
        SDL_SetError("Parametric rasterization rate maps are not supported on this GPU device");
        return false;
    }

    return device->MapRasterizationRateCoordinates(
        device->driverData,
        map,
        layer,
        screen_to_physical,
        x,
        y,
        out_x,
        out_y);
}

void *SDL_GetGPUPipelineCacheData(SDL_GPUDevice *device, size_t *size)
{
    CHECK_PARAM(size == NULL) {
        SDL_InvalidParamError("size");
        return NULL;
    }
    *size = 0;

    CHECK_DEVICE_MAGIC(device, NULL);

    if (device->GetPipelineCacheData == NULL) {
        SDL_SetError("Pipeline cache export is not supported by this GPU backend");
        return NULL;
    }

    return device->GetPipelineCacheData(device->driverData, size);
}

Uint32 SDL_GPUTextureFormatTexelBlockSize(
    SDL_GPUTextureFormat format)
{
    switch (format) {
    case SDL_GPU_TEXTUREFORMAT_BC1_RGBA_UNORM:
    case SDL_GPU_TEXTUREFORMAT_BC1_RGBA_UNORM_SRGB:
    case SDL_GPU_TEXTUREFORMAT_BC4_R_UNORM:
        return 8;
    case SDL_GPU_TEXTUREFORMAT_BC2_RGBA_UNORM:
    case SDL_GPU_TEXTUREFORMAT_BC3_RGBA_UNORM:
    case SDL_GPU_TEXTUREFORMAT_BC5_RG_UNORM:
    case SDL_GPU_TEXTUREFORMAT_BC7_RGBA_UNORM:
    case SDL_GPU_TEXTUREFORMAT_BC6H_RGB_FLOAT:
    case SDL_GPU_TEXTUREFORMAT_BC6H_RGB_UFLOAT:
    case SDL_GPU_TEXTUREFORMAT_BC2_RGBA_UNORM_SRGB:
    case SDL_GPU_TEXTUREFORMAT_BC3_RGBA_UNORM_SRGB:
    case SDL_GPU_TEXTUREFORMAT_BC7_RGBA_UNORM_SRGB:
        return 16;
    case SDL_GPU_TEXTUREFORMAT_R8_UNORM:
    case SDL_GPU_TEXTUREFORMAT_R8_SNORM:
    case SDL_GPU_TEXTUREFORMAT_A8_UNORM:
    case SDL_GPU_TEXTUREFORMAT_R8_UINT:
    case SDL_GPU_TEXTUREFORMAT_R8_INT:
        return 1;
    case SDL_GPU_TEXTUREFORMAT_B5G6R5_UNORM:
    case SDL_GPU_TEXTUREFORMAT_B4G4R4A4_UNORM:
    case SDL_GPU_TEXTUREFORMAT_B5G5R5A1_UNORM:
    case SDL_GPU_TEXTUREFORMAT_R16_FLOAT:
    case SDL_GPU_TEXTUREFORMAT_R8G8_SNORM:
    case SDL_GPU_TEXTUREFORMAT_R8G8_UNORM:
    case SDL_GPU_TEXTUREFORMAT_R8G8_UINT:
    case SDL_GPU_TEXTUREFORMAT_R8G8_INT:
    case SDL_GPU_TEXTUREFORMAT_R16_UNORM:
    case SDL_GPU_TEXTUREFORMAT_R16_SNORM:
    case SDL_GPU_TEXTUREFORMAT_R16_UINT:
    case SDL_GPU_TEXTUREFORMAT_R16_INT:
    case SDL_GPU_TEXTUREFORMAT_D16_UNORM:
        return 2;
    case SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM:
    case SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM:
    case SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM_SRGB:
    case SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM_SRGB:
    case SDL_GPU_TEXTUREFORMAT_R32_FLOAT:
    case SDL_GPU_TEXTUREFORMAT_R16G16_FLOAT:
    case SDL_GPU_TEXTUREFORMAT_R11G11B10_UFLOAT:
    case SDL_GPU_TEXTUREFORMAT_R8G8B8A8_SNORM:
    case SDL_GPU_TEXTUREFORMAT_R10G10B10A2_UNORM:
    case SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UINT:
    case SDL_GPU_TEXTUREFORMAT_R8G8B8A8_INT:
    case SDL_GPU_TEXTUREFORMAT_R16G16_UINT:
    case SDL_GPU_TEXTUREFORMAT_R16G16_INT:
    case SDL_GPU_TEXTUREFORMAT_R16G16_UNORM:
    case SDL_GPU_TEXTUREFORMAT_R16G16_SNORM:
    case SDL_GPU_TEXTUREFORMAT_D24_UNORM:
    case SDL_GPU_TEXTUREFORMAT_D32_FLOAT:
    case SDL_GPU_TEXTUREFORMAT_R32_UINT:
    case SDL_GPU_TEXTUREFORMAT_R32_INT:
    case SDL_GPU_TEXTUREFORMAT_D24_UNORM_S8_UINT:
        return 4;
    case SDL_GPU_TEXTUREFORMAT_D32_FLOAT_S8_UINT:
        return 5;
    case SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT:
    case SDL_GPU_TEXTUREFORMAT_R16G16B16A16_UNORM:
    case SDL_GPU_TEXTUREFORMAT_R16G16B16A16_SNORM:
    case SDL_GPU_TEXTUREFORMAT_R16G16B16A16_UINT:
    case SDL_GPU_TEXTUREFORMAT_R16G16B16A16_INT:
    case SDL_GPU_TEXTUREFORMAT_R32G32_FLOAT:
    case SDL_GPU_TEXTUREFORMAT_R32G32_UINT:
    case SDL_GPU_TEXTUREFORMAT_R32G32_INT:
        return 8;
    case SDL_GPU_TEXTUREFORMAT_R32G32B32A32_FLOAT:
    case SDL_GPU_TEXTUREFORMAT_R32G32B32A32_INT:
    case SDL_GPU_TEXTUREFORMAT_R32G32B32A32_UINT:
        return 16;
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
        return 16;
    default:
        SDL_assert_release(!"Unrecognized TextureFormat!");
        return 0;
    }
}

bool SDL_GPUTextureSupportsFormat(
    SDL_GPUDevice *device,
    SDL_GPUTextureFormat format,
    SDL_GPUTextureType type,
    SDL_GPUTextureUsageFlags usage)
{
    CHECK_DEVICE_MAGIC(device, false);

    if (device->debug_mode) {
        CHECK_TEXTUREFORMAT_ENUM_INVALID(format, false);
    }

    if ((usage & SDL_GPU_TEXTUREUSAGE_GRAPHICS_STORAGE_WRITE) ||
        (usage & SDL_GPU_TEXTUREUSAGE_GRAPHICS_STORAGE_SIMULTANEOUS_READ_WRITE) ||
        (usage & SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE) ||
        (usage & SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_SIMULTANEOUS_READ_WRITE)) {
        if (!TextureFormatIsStorageWritable[format]) {
            return false;
        }
    }

    if (usage & SDL_GPU_TEXTUREUSAGE_TRANSIENT) {
        const SDL_GPUTextureUsageFlags allowedAttachmentUsage =
            SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
        if ((usage & allowedAttachmentUsage) == 0 ||
            (usage & ~(allowedAttachmentUsage | SDL_GPU_TEXTUREUSAGE_TRANSIENT | SDL_GPU_TEXTUREUSAGE_SUBSAMPLED)) != 0) {
            return false;
        }
    }

    if (usage & SDL_GPU_TEXTUREUSAGE_SUBSAMPLED) {
        const SDL_GPUTextureUsageFlags allowedAttachmentUsage =
            SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
        const SDL_GPUTextureUsageFlags allowedUsage =
            allowedAttachmentUsage |
            SDL_GPU_TEXTUREUSAGE_SUBSAMPLED |
            SDL_GPU_TEXTUREUSAGE_TRANSIENT |
            SDL_GPU_TEXTUREUSAGE_SAMPLER;
        if (!device->foveation_caps.supports_subsampled_attachments ||
            (type != SDL_GPU_TEXTURETYPE_2D && type != SDL_GPU_TEXTURETYPE_2D_ARRAY) ||
            (usage & allowedAttachmentUsage) == 0 ||
            (usage & ~allowedUsage) != 0) {
            return false;
        }
    }

    if (usage & SDL_GPU_TEXTUREUSAGE_FOVEATION_MAP) {
        const SDL_GPUFoveationCapabilities *caps = &device->foveation_caps;
        const SDL_GPUTextureUsageFlags allowedUsage =
            SDL_GPU_TEXTUREUSAGE_FOVEATION_MAP |
            (caps->supports_compute_write ? SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE : 0);
        if ((caps->method != SDL_GPU_FOVEATIONMETHOD_FRAGMENT_DENSITY_MAP &&
             caps->method != SDL_GPU_FOVEATIONMETHOD_SHADING_RATE_IMAGE) ||
            format != caps->map_format ||
            (usage & ~allowedUsage) != 0) {
            return false;
        }
        if (type != SDL_GPU_TEXTURETYPE_2D &&
            !(type == SDL_GPU_TEXTURETYPE_2D_ARRAY && caps->supports_layered_map)) {
            return false;
        }
    }

    return device->SupportsTextureFormat(
        device->driverData,
        format,
        type,
        usage);
}

bool SDL_GPUTextureSupportsSampleCount(
    SDL_GPUDevice *device,
    SDL_GPUTextureFormat format,
    SDL_GPUSampleCount sample_count)
{
    CHECK_DEVICE_MAGIC(device, 0);

    if (device->debug_mode) {
        CHECK_TEXTUREFORMAT_ENUM_INVALID(format, 0);
    }

    return device->SupportsSampleCount(
        device->driverData,
        format,
        sample_count);
}

// State Creation

SDL_GPUComputePipeline *SDL_CreateGPUComputePipeline(
    SDL_GPUDevice *device,
    const SDL_GPUComputePipelineCreateInfo *createinfo)
{
    CHECK_DEVICE_MAGIC(device, NULL);

    CHECK_PARAM(createinfo == NULL) {
        SDL_InvalidParamError("createinfo");
        return NULL;
    }

    if (device->debug_mode) {
        if (createinfo->format == SDL_GPU_SHADERFORMAT_INVALID) {
            SDL_assert_release(!"Shader format cannot be INVALID!");
            return NULL;
        }
        if (!(createinfo->format & device->shader_formats)) {
            SDL_assert_release(!"Incompatible shader format for GPU backend");
            return NULL;
        }
        if (createinfo->num_readwrite_storage_textures > MAX_STORAGE_WRITE_TEXTURES) {
            SDL_COMPILE_TIME_ASSERT(compute_write_textures, MAX_STORAGE_WRITE_TEXTURES == 8);
            SDL_assert_release(!"Compute pipeline write-only texture count cannot be higher than 8!");
            return NULL;
        }
        if (createinfo->num_readwrite_storage_buffers > MAX_STORAGE_WRITE_BUFFERS) {
            SDL_COMPILE_TIME_ASSERT(compute_write_buffers, MAX_STORAGE_WRITE_BUFFERS == 8);
            SDL_assert_release(!"Compute pipeline write-only buffer count cannot be higher than 8!");
            return NULL;
        }
        if (createinfo->num_samplers > MAX_TEXTURE_SAMPLERS_PER_STAGE) {
            SDL_COMPILE_TIME_ASSERT(compute_texture_samplers, MAX_TEXTURE_SAMPLERS_PER_STAGE == 16);
            SDL_assert_release(!"Compute pipeline sampler count cannot be higher than 16!");
            return NULL;
        }
        if (createinfo->num_readonly_storage_textures > MAX_STORAGE_TEXTURES_PER_STAGE) {
            SDL_COMPILE_TIME_ASSERT(compute_storage_textures, MAX_STORAGE_TEXTURES_PER_STAGE == 8);
            SDL_assert_release(!"Compute pipeline readonly storage texture count cannot be higher than 8!");
            return NULL;
        }
        if (createinfo->num_readonly_storage_buffers > MAX_STORAGE_BUFFERS_PER_STAGE) {
            SDL_COMPILE_TIME_ASSERT(compute_storage_buffers, MAX_STORAGE_BUFFERS_PER_STAGE == 8);
            SDL_assert_release(!"Compute pipeline readonly storage buffer count cannot be higher than 8!");
            return NULL;
        }
        if (createinfo->num_uniform_buffers > MAX_UNIFORM_BUFFERS_PER_STAGE) {
            SDL_COMPILE_TIME_ASSERT(compute_uniform_buffers, MAX_UNIFORM_BUFFERS_PER_STAGE == 4);
            SDL_assert_release(!"Compute pipeline uniform buffer count cannot be higher than 4!");
            return NULL;
        }
        if (createinfo->threadcount_x == 0 ||
            createinfo->threadcount_y == 0 ||
            createinfo->threadcount_z == 0) {
            SDL_assert_release(!"Compute pipeline threadCount dimensions must be at least 1!");
            return NULL;
        }
    }

    if (SDL_GetBooleanProperty(createinfo->props, SDL_PROP_GPU_COMPUTEPIPELINE_CREATE_USE_RESOURCE_TABLE_BOOLEAN, false) &&
        !device->supports_bindless) {
        SDL_SetError("Bindless resource tables are not supported by this device");
        return NULL;
    }

    {
        Sint64 numAS = SDL_GetNumberProperty(
            createinfo->props,
            SDL_PROP_GPU_COMPUTEPIPELINE_CREATE_NUM_ACCELERATION_STRUCTURES_NUMBER,
            0);
        if (numAS < 0 || numAS > MAX_COMPUTE_ACCELERATION_STRUCTURES) {
            SDL_SetError("Compute pipeline acceleration structure count out of range (max %d)", MAX_COMPUTE_ACCELERATION_STRUCTURES);
            return NULL;
        }
        if (numAS > 0 && !device->supports_raytracing_inline) {
            SDL_SetError("Inline ray tracing is not supported by this device");
            return NULL;
        }
    }

    return device->CreateComputePipeline(
        device->driverData,
        createinfo);
}

SDL_GPUGraphicsPipeline *SDL_CreateGPUGraphicsPipeline(
    SDL_GPUDevice *device,
    const SDL_GPUGraphicsPipelineCreateInfo *graphicsPipelineCreateInfo)
{
    CHECK_DEVICE_MAGIC(device, NULL);

    CHECK_PARAM(graphicsPipelineCreateInfo == NULL) {
        SDL_InvalidParamError("graphicsPipelineCreateInfo");
        return NULL;
    }

    if (device->debug_mode) {
        if (graphicsPipelineCreateInfo->vertex_shader == NULL) {
            SDL_assert_release(!"Vertex shader cannot be NULL!");
            return NULL;
        }
        if (graphicsPipelineCreateInfo->fragment_shader == NULL) {
            SDL_assert_release(!"Fragment shader cannot be NULL!");
            return NULL;
        }
        if (graphicsPipelineCreateInfo->target_info.num_color_targets > 0 && graphicsPipelineCreateInfo->target_info.color_target_descriptions == NULL) {
            SDL_assert_release(!"Color target descriptions array pointer cannot be NULL if num_color_targets is greater than zero!");
            return NULL;
        }
        for (Uint32 i = 0; i < graphicsPipelineCreateInfo->target_info.num_color_targets; i += 1) {
            CHECK_TEXTUREFORMAT_ENUM_INVALID(graphicsPipelineCreateInfo->target_info.color_target_descriptions[i].format, NULL);
            if (IsDepthFormat(graphicsPipelineCreateInfo->target_info.color_target_descriptions[i].format)) {
                SDL_assert_release(!"Color target formats cannot be a depth format!");
                return NULL;
            }
            if (!SDL_GPUTextureSupportsFormat(device, graphicsPipelineCreateInfo->target_info.color_target_descriptions[i].format, SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET)) {
                SDL_assert_release(!"Format is not supported for color targets on this device!");
                return NULL;
            }
            if (graphicsPipelineCreateInfo->target_info.color_target_descriptions[i].blend_state.enable_blend) {
                const SDL_GPUColorTargetBlendState *blend_state = &graphicsPipelineCreateInfo->target_info.color_target_descriptions[i].blend_state;
                CHECK_BLENDFACTOR_ENUM_INVALID(blend_state->src_color_blendfactor, NULL);
                CHECK_BLENDFACTOR_ENUM_INVALID(blend_state->dst_color_blendfactor, NULL);
                CHECK_BLENDOP_ENUM_INVALID(blend_state->color_blend_op, NULL);
                CHECK_BLENDFACTOR_ENUM_INVALID(blend_state->src_alpha_blendfactor, NULL);
                CHECK_BLENDFACTOR_ENUM_INVALID(blend_state->dst_alpha_blendfactor, NULL);
                CHECK_BLENDOP_ENUM_INVALID(blend_state->alpha_blend_op, NULL);

                // TODO: validate that format support blending?
            }
        }
        if (graphicsPipelineCreateInfo->target_info.has_depth_stencil_target) {
            CHECK_TEXTUREFORMAT_ENUM_INVALID(graphicsPipelineCreateInfo->target_info.depth_stencil_format, NULL);
            if (!IsDepthFormat(graphicsPipelineCreateInfo->target_info.depth_stencil_format)) {
                SDL_assert_release(!"Depth-stencil target format must be a depth format!");
                return NULL;
            }
            if (!SDL_GPUTextureSupportsFormat(device, graphicsPipelineCreateInfo->target_info.depth_stencil_format, SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET)) {
                SDL_assert_release(!"Format is not supported for depth targets on this device!");
                return NULL;
            }
        }
        if (graphicsPipelineCreateInfo->multisample_state.enable_alpha_to_coverage) {
            if (graphicsPipelineCreateInfo->target_info.num_color_targets < 1) {
                SDL_assert_release(!"Alpha-to-coverage enabled but no color targets present!");
                return NULL;
            }
            if (!FormatHasAlpha(graphicsPipelineCreateInfo->target_info.color_target_descriptions[0].format)) {
                SDL_assert_release(!"Format is not compatible with alpha-to-coverage!");
                return NULL;
            }

            // TODO: validate that format supports belnding? This is only required on Metal.
        }
        if (graphicsPipelineCreateInfo->vertex_input_state.num_vertex_buffers > 0 && graphicsPipelineCreateInfo->vertex_input_state.vertex_buffer_descriptions == NULL) {
            SDL_assert_release(!"Vertex buffer descriptions array pointer cannot be NULL!");
            return NULL;
        }
        if (graphicsPipelineCreateInfo->vertex_input_state.num_vertex_buffers > MAX_VERTEX_BUFFERS) {
            SDL_COMPILE_TIME_ASSERT(vertex_buffers, MAX_VERTEX_BUFFERS == 16);
            SDL_assert_release(!"The number of vertex buffer descriptions in a vertex input state must not exceed 16!");
            return NULL;
        }
        if (graphicsPipelineCreateInfo->vertex_input_state.num_vertex_attributes > 0 && graphicsPipelineCreateInfo->vertex_input_state.vertex_attributes == NULL) {
            SDL_assert_release(!"Vertex attributes array pointer cannot be NULL!");
            return NULL;
        }
        if (graphicsPipelineCreateInfo->vertex_input_state.num_vertex_attributes > MAX_VERTEX_ATTRIBUTES) {
            SDL_COMPILE_TIME_ASSERT(vertex_attributes, MAX_VERTEX_ATTRIBUTES == 16);
            SDL_assert_release(!"The number of vertex attributes in a vertex input state must not exceed 16!");
            return NULL;
        }
        for (Uint32 i = 0; i < graphicsPipelineCreateInfo->vertex_input_state.num_vertex_buffers; i += 1) {
            if (graphicsPipelineCreateInfo->vertex_input_state.vertex_buffer_descriptions[i].instance_step_rate != 0) {
                SDL_assert_release(!"For all vertex buffer descriptions, instance_step_rate must be 0!");
                return NULL;
            }
        }
        Uint32 locations[MAX_VERTEX_ATTRIBUTES];
        for (Uint32 i = 0; i < graphicsPipelineCreateInfo->vertex_input_state.num_vertex_attributes; i += 1) {
            CHECK_VERTEXELEMENTFORMAT_ENUM_INVALID(graphicsPipelineCreateInfo->vertex_input_state.vertex_attributes[i].format, NULL);

            locations[i] = graphicsPipelineCreateInfo->vertex_input_state.vertex_attributes[i].location;
            for (Uint32 j = 0; j < i; j += 1) {
                if (locations[j] == locations[i]) {
                    SDL_assert_release(!"Each vertex attribute location in a vertex input state must be unique!");
                    return NULL;
                }
            }
        }
        if (graphicsPipelineCreateInfo->multisample_state.enable_mask) {
            SDL_assert_release(!"For multisample states, enable_mask must be false!");
            return NULL;
        }
        if (graphicsPipelineCreateInfo->multisample_state.sample_mask != 0) {
            SDL_assert_release(!"For multisample states, sample_mask must be 0!");
            return NULL;
        }
        if (graphicsPipelineCreateInfo->depth_stencil_state.enable_depth_test) {
            CHECK_COMPAREOP_ENUM_INVALID(graphicsPipelineCreateInfo->depth_stencil_state.compare_op, NULL);
        }
        if (graphicsPipelineCreateInfo->depth_stencil_state.enable_stencil_test) {
            const SDL_GPUStencilOpState *stencil_state = &graphicsPipelineCreateInfo->depth_stencil_state.back_stencil_state;
            CHECK_COMPAREOP_ENUM_INVALID(stencil_state->compare_op, NULL);
            CHECK_STENCILOP_ENUM_INVALID(stencil_state->fail_op, NULL);
            CHECK_STENCILOP_ENUM_INVALID(stencil_state->pass_op, NULL);
            CHECK_STENCILOP_ENUM_INVALID(stencil_state->depth_fail_op, NULL);
        }

        if (device->validate_feature_depth_clamp_disabled &&
            !graphicsPipelineCreateInfo->rasterizer_state.enable_depth_clip) {
            SDL_assert_release(!"Rasterizer state enable_depth_clip must be set to true (FEATURE_DEPTH_CLAMPING disabled)");
            return NULL;
        }
    }

    if (graphicsPipelineCreateInfo->target_info.view_mask != 0) {
        const Uint32 requiredLayers = SDL_GPU_ViewMaskRequiredLayers(graphicsPipelineCreateInfo->target_info.view_mask);
        if (device->max_multiview_views == 0) {
            SDL_SetError("Single-pass multiview is not supported by this GPU device");
            return NULL;
        }
        if (requiredLayers > device->max_multiview_views) {
            SDL_SetError("Graphics pipeline view_mask requires %u views, but device supports at most %u",
                         requiredLayers, device->max_multiview_views);
            return NULL;
        }
        if (graphicsPipelineCreateInfo->multisample_state.sample_count > SDL_GPU_SAMPLECOUNT_1 &&
            !device->supports_multiview_msaa) {
            SDL_SetError("Multisampled single-pass multiview is not supported by this GPU device");
            return NULL;
        }
    }

    if (graphicsPipelineCreateInfo->target_info.enable_foveation) {
        const SDL_GPUFoveationCapabilities *caps = &device->foveation_caps;
        if (caps->method == SDL_GPU_FOVEATIONMETHOD_NONE) {
            SDL_SetError("Foveated rendering is not supported or not enabled on this GPU device");
            return NULL;
        }
        if ((caps->method == SDL_GPU_FOVEATIONMETHOD_FRAGMENT_DENSITY_MAP ||
             caps->method == SDL_GPU_FOVEATIONMETHOD_SHADING_RATE_IMAGE) &&
            !SDL_GPU_FoveationSupportsSamples(caps, graphicsPipelineCreateInfo->multisample_state.sample_count)) {
            SDL_SetError("Foveated rendering does not support the requested sample count on this GPU device");
            return NULL;
        }
    }

    return device->CreateGraphicsPipeline(
        device->driverData,
        graphicsPipelineCreateInfo);
}

SDL_GPUSampler *SDL_CreateGPUSampler(
    SDL_GPUDevice *device,
    const SDL_GPUSamplerCreateInfo *createinfo)
{
    CHECK_DEVICE_MAGIC(device, NULL);

    CHECK_PARAM(createinfo == NULL) {
        SDL_InvalidParamError("createinfo");
        return NULL;
    }

    if (device->debug_mode) {
        if (device->validate_feature_anisotropy_disabled &&
            createinfo->enable_anisotropy) {
            SDL_assert_release(!"enable_anisotropy must be set to false (FEATURE_ANISOTROPY disabled)");
            return NULL;
        }
    }

    const bool subsampled = SDL_GetBooleanProperty(
        createinfo->props,
        SDL_PROP_GPU_SAMPLER_CREATE_SUBSAMPLED_BOOLEAN,
        false);
    const bool subsampledCoarse = SDL_GetBooleanProperty(
        createinfo->props,
        SDL_PROP_GPU_SAMPLER_CREATE_SUBSAMPLED_COARSE_RECONSTRUCTION_BOOLEAN,
        false);
    if (subsampledCoarse && !subsampled) {
        SDL_SetError("SDL_PROP_GPU_SAMPLER_CREATE_SUBSAMPLED_COARSE_RECONSTRUCTION_BOOLEAN requires SDL_PROP_GPU_SAMPLER_CREATE_SUBSAMPLED_BOOLEAN");
        return NULL;
    }
    if (subsampled) {
        if (!device->foveation_caps.supports_subsampled_attachments) {
            SDL_SetError("Subsampled samplers are not supported on this GPU device");
            return NULL;
        }
        if (createinfo->min_filter != createinfo->mag_filter ||
            createinfo->mipmap_mode != SDL_GPU_SAMPLERMIPMAPMODE_NEAREST ||
            createinfo->min_lod != 0.0f ||
            createinfo->max_lod != 0.0f ||
            createinfo->address_mode_u != SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE ||
            createinfo->address_mode_v != SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE ||
            createinfo->enable_anisotropy ||
            createinfo->enable_compare) {
            SDL_SetError("Subsampled samplers require matching min/mag filters, NEAREST mipmap mode, zero LOD range, CLAMP_TO_EDGE U/V, and no anisotropy or compare");
            return NULL;
        }
    }

    return device->CreateSampler(
        device->driverData,
        createinfo);
}

SDL_GPUShader *SDL_CreateGPUShader(
    SDL_GPUDevice *device,
    const SDL_GPUShaderCreateInfo *createinfo)
{
    CHECK_PARAM(createinfo == NULL) {
        SDL_InvalidParamError("createinfo");
        return NULL;
    }

    return SDL_CreateGPUShader2(
        device,
        &(SDL_GPUShaderCreateInfo2){
            .code_size = createinfo->code_size,
            .code = createinfo->code,
            .entrypoint = createinfo->entrypoint,
            .format = createinfo->format,
            .stage = createinfo->stage,
            .num_samplers = createinfo->num_samplers,
            .num_readonly_storage_textures = createinfo->num_storage_textures,
            .num_readonly_storage_buffers = createinfo->num_storage_buffers,
            .num_readwrite_storage_textures = 0,
            .num_readwrite_storage_buffers = 0,
            .num_uniform_buffers = createinfo->num_uniform_buffers,
            .debug_name = SDL_GetStringProperty(createinfo->props, SDL_PROP_GPU_SHADER_CREATE_NAME_STRING, NULL),
            .props = createinfo->props
        });
}

SDL_GPUShader *SDL_CreateGPUShader2(
    SDL_GPUDevice *device,
    const SDL_GPUShaderCreateInfo2 *createinfo)
{
    CHECK_DEVICE_MAGIC(device, NULL);

    CHECK_PARAM(createinfo == NULL) {
        SDL_InvalidParamError("createinfo");
        return NULL;
    }

    if (device->debug_mode) {
        if (createinfo->format == SDL_GPU_SHADERFORMAT_INVALID) {
            SDL_assert_release(!"Shader format cannot be INVALID!");
            return NULL;
        }
        if (!(createinfo->format & device->shader_formats)) {
            SDL_assert_release(!"Incompatible shader format for GPU backend");
            return NULL;
        }
        if (createinfo->num_samplers > MAX_TEXTURE_SAMPLERS_PER_STAGE) {
            SDL_COMPILE_TIME_ASSERT(shader_texture_samplers, MAX_TEXTURE_SAMPLERS_PER_STAGE == 16);
            SDL_assert_release(!"Shader sampler count cannot be higher than 16!");
            return NULL;
        }
        if (createinfo->num_readonly_storage_textures > MAX_STORAGE_TEXTURES_PER_STAGE) {
            SDL_COMPILE_TIME_ASSERT(shader_readonly_storage_textures, MAX_STORAGE_TEXTURES_PER_STAGE == 8);
            SDL_assert_release(!"Shader readonly storage texture count cannot be higher than 8!");
            return NULL;
        }
        if (createinfo->num_readonly_storage_buffers > MAX_STORAGE_BUFFERS_PER_STAGE) {
            SDL_COMPILE_TIME_ASSERT(shader_readonly_storage_buffers, MAX_STORAGE_BUFFERS_PER_STAGE == 8);
            SDL_assert_release(!"Shader readonly storage buffer count cannot be higher than 8!");
            return NULL;
        }
        if (createinfo->num_readwrite_storage_textures > MAX_STORAGE_WRITE_TEXTURES) {
            SDL_COMPILE_TIME_ASSERT(shader_readwrite_storage_textures, MAX_STORAGE_WRITE_TEXTURES == 8);
            SDL_assert_release(!"Shader read-write storage texture count cannot be higher than 8!")   ;
            return NULL;
        }
        if (createinfo->num_readwrite_storage_buffers > MAX_STORAGE_WRITE_BUFFERS) {
            SDL_COMPILE_TIME_ASSERT(shader_readwrite_storage_buffers, MAX_STORAGE_WRITE_BUFFERS == 8);
            SDL_assert_release(!"Shader read-write storage buffer count cannot be higher than 8!");
            return NULL;
        }
        if (createinfo->num_uniform_buffers > MAX_UNIFORM_BUFFERS_PER_STAGE) {
            SDL_COMPILE_TIME_ASSERT(shader_uniform_buffers, MAX_UNIFORM_BUFFERS_PER_STAGE == 4);
            SDL_assert_release(!"Shader uniform buffer count cannot be higher than 4!");
            return NULL;
        }
    }

    if (SDL_GetBooleanProperty(createinfo->props, SDL_PROP_GPU_SHADER_CREATE_USE_RESOURCE_TABLE_BOOLEAN, false) &&
        !device->supports_bindless) {
        SDL_SetError("Bindless resource tables are not supported by this device");
        return NULL;
    }

    return device->CreateShader(
        device->driverData,
        createinfo);
}

SDL_GPUTexture *SDL_CreateGPUTexture(
    SDL_GPUDevice *device,
    const SDL_GPUTextureCreateInfo *createinfo)
{
    CHECK_DEVICE_MAGIC(device, NULL);

    CHECK_PARAM(createinfo == NULL) {
        SDL_InvalidParamError("createinfo");
        return NULL;
    }

    if (createinfo->usage & SDL_GPU_TEXTUREUSAGE_FOVEATION_MAP) {
        const SDL_GPUFoveationCapabilities *caps = &device->foveation_caps;
        const SDL_GPUTextureUsageFlags allowedUsage =
            SDL_GPU_TEXTUREUSAGE_FOVEATION_MAP |
            (caps->supports_compute_write ? SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE : 0);
        if (caps->method != SDL_GPU_FOVEATIONMETHOD_FRAGMENT_DENSITY_MAP &&
            caps->method != SDL_GPU_FOVEATIONMETHOD_SHADING_RATE_IMAGE) {
            SDL_SetError("Texture-backed foveation maps are not supported on this GPU device");
            return NULL;
        }
        if (createinfo->width == 0 || createinfo->height == 0 || createinfo->layer_count_or_depth == 0) {
            SDL_SetError("Foveation map texture dimensions and layer count must be >= 1");
            return NULL;
        }
        if (createinfo->num_levels != 1 || createinfo->sample_count != SDL_GPU_SAMPLECOUNT_1) {
            SDL_SetError("Foveation map textures must have num_levels == 1 and sample_count == SDL_GPU_SAMPLECOUNT_1");
            return NULL;
        }
        if (createinfo->format != caps->map_format) {
            SDL_SetError("Foveation map texture format does not match device foveation map_format");
            return NULL;
        }
        if ((createinfo->usage & ~allowedUsage) != 0) {
            SDL_SetError("Invalid texture usage flags combined with SDL_GPU_TEXTUREUSAGE_FOVEATION_MAP");
            return NULL;
        }
        if (!((createinfo->type == SDL_GPU_TEXTURETYPE_2D && createinfo->layer_count_or_depth == 1) ||
              (createinfo->type == SDL_GPU_TEXTURETYPE_2D_ARRAY && caps->supports_layered_map))) {
            SDL_SetError("Invalid texture type or layer count for SDL_GPU_TEXTUREUSAGE_FOVEATION_MAP");
            return NULL;
        }
    }

    if (device->debug_mode) {
        bool failed = false;

        const Uint32 MAX_2D_DIMENSION = 16384;
        const Uint32 MAX_3D_DIMENSION = 2048;

        // Common checks for all texture types
        CHECK_TEXTUREFORMAT_ENUM_INVALID(createinfo->format, NULL);

        if (createinfo->width <= 0 || createinfo->height <= 0 || createinfo->layer_count_or_depth <= 0) {
            SDL_assert_release(!"For any texture: width, height, and layer_count_or_depth must be >= 1");
            failed = true;
        }
        if (createinfo->num_levels <= 0) {
            SDL_assert_release(!"For any texture: num_levels must be >= 1");
            failed = true;
        }
        if (createinfo->type == SDL_GPU_TEXTURETYPE_2D && createinfo->layer_count_or_depth != 1)
        {
            SDL_assert_release(!"2D textures must have a layer count of 1");
            failed = true;
        }
        if ((createinfo->usage & SDL_GPU_TEXTUREUSAGE_GRAPHICS_STORAGE_READ) && (createinfo->usage & SDL_GPU_TEXTUREUSAGE_SAMPLER)) {
            SDL_assert_release(!"For any texture: usage cannot contain both GRAPHICS_STORAGE_READ and SAMPLER");
            failed = true;
        }
        if (createinfo->sample_count > SDL_GPU_SAMPLECOUNT_1 &&
            ((createinfo->usage & SDL_GPU_TEXTUREUSAGE_GRAPHICS_STORAGE_WRITE) ||
             (createinfo->usage & SDL_GPU_TEXTUREUSAGE_GRAPHICS_STORAGE_SIMULTANEOUS_READ_WRITE) ||
             (createinfo->usage & SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE) ||
             (createinfo->usage & SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_SIMULTANEOUS_READ_WRITE))) {
            SDL_assert_release(!"For multisample textures: usage cannot contain any write flag");
            failed = true;
        }
        if (IsDepthFormat(createinfo->format) && (createinfo->usage & ~(SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_TRANSIENT | SDL_GPU_TEXTUREUSAGE_SUBSAMPLED))) {
            SDL_assert_release(!"For depth textures: usage cannot contain any flags except for DEPTH_STENCIL_TARGET, SAMPLER, TRANSIENT, and SUBSAMPLED");
            failed = true;
        }
        if (createinfo->usage & SDL_GPU_TEXTUREUSAGE_TRANSIENT) {
            const SDL_GPUTextureUsageFlags allowedAttachmentUsage =
                SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
            if ((createinfo->usage & allowedAttachmentUsage) == 0) {
                SDL_assert_release(!"For transient textures: usage must include COLOR_TARGET or DEPTH_STENCIL_TARGET");
                failed = true;
            }
            if ((createinfo->usage & ~(allowedAttachmentUsage | SDL_GPU_TEXTUREUSAGE_TRANSIENT | SDL_GPU_TEXTUREUSAGE_SUBSAMPLED)) != 0) {
                SDL_assert_release(!"For transient textures: usage cannot contain sampler or storage flags");
                failed = true;
            }
            if (createinfo->num_levels != 1) {
                SDL_assert_release(!"For transient textures: num_levels must be 1");
                failed = true;
            }
        }
        if (createinfo->usage & SDL_GPU_TEXTUREUSAGE_SUBSAMPLED) {
            if (createinfo->num_levels != 1) {
                SDL_assert_release(!"For subsampled textures: num_levels must be 1");
                failed = true;
            }
            if (createinfo->type != SDL_GPU_TEXTURETYPE_2D && createinfo->type != SDL_GPU_TEXTURETYPE_2D_ARRAY) {
                SDL_assert_release(!"For subsampled textures: type must be TEXTURETYPE_2D or TEXTURETYPE_2D_ARRAY");
                failed = true;
            }
        }
        if (IsIntegerFormat(createinfo->format) && (createinfo->usage & SDL_GPU_TEXTUREUSAGE_SAMPLER)) {
            SDL_assert_release(!"For any texture: usage cannot contain SAMPLER for textures with an integer format");
            failed = true;
        }

        if (createinfo->type == SDL_GPU_TEXTURETYPE_CUBE) {
            // Cubemap validation
            if (createinfo->width != createinfo->height) {
                SDL_assert_release(!"For cube textures: width and height must be identical");
                failed = true;
            }
            if (createinfo->width > MAX_2D_DIMENSION || createinfo->height > MAX_2D_DIMENSION) {
                SDL_assert_release(!"For cube textures: width and height must be <= 16384");
                failed = true;
            }
            if (createinfo->layer_count_or_depth != 6) {
                SDL_assert_release(!"For cube textures: layer_count_or_depth must be 6");
                failed = true;
            }
            if (createinfo->sample_count > SDL_GPU_SAMPLECOUNT_1) {
                SDL_assert_release(!"For cube textures: sample_count must be SDL_GPU_SAMPLECOUNT_1");
                failed = true;
            }
            if (!SDL_GPUTextureSupportsFormat(device, createinfo->format, SDL_GPU_TEXTURETYPE_CUBE, createinfo->usage)) {
                SDL_assert_release(!"For cube textures: the format is unsupported for the given usage");
                failed = true;
            }
        } else if (createinfo->type == SDL_GPU_TEXTURETYPE_CUBE_ARRAY) {
            // Cubemap array validation
            if (createinfo->width != createinfo->height) {
                SDL_assert_release(!"For cube array textures: width and height must be identical");
                failed = true;
            }
            if (createinfo->width > MAX_2D_DIMENSION || createinfo->height > MAX_2D_DIMENSION) {
                SDL_assert_release(!"For cube array textures: width and height must be <= 16384");
                failed = true;
            }
            if (createinfo->layer_count_or_depth % 6 != 0) {
                SDL_assert_release(!"For cube array textures: layer_count_or_depth must be a multiple of 6");
                failed = true;
            }
            if (createinfo->sample_count > SDL_GPU_SAMPLECOUNT_1) {
                SDL_assert_release(!"For cube array textures: sample_count must be SDL_GPU_SAMPLECOUNT_1");
                failed = true;
            }
            if (!SDL_GPUTextureSupportsFormat(device, createinfo->format, SDL_GPU_TEXTURETYPE_CUBE_ARRAY, createinfo->usage)) {
                SDL_assert_release(!"For cube array textures: the format is unsupported for the given usage");
                failed = true;
            }
        } else if (createinfo->type == SDL_GPU_TEXTURETYPE_3D) {
            // 3D Texture Validation
            if (createinfo->width > MAX_3D_DIMENSION || createinfo->height > MAX_3D_DIMENSION || createinfo->layer_count_or_depth > MAX_3D_DIMENSION) {
                SDL_assert_release(!"For 3D textures: width, height, and layer_count_or_depth must be <= 2048");
                failed = true;
            }
            if (createinfo->usage & SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET) {
                SDL_assert_release(!"For 3D textures: usage must not contain DEPTH_STENCIL_TARGET");
                failed = true;
            }
            if (createinfo->sample_count > SDL_GPU_SAMPLECOUNT_1) {
                SDL_assert_release(!"For 3D textures: sample_count must be SDL_GPU_SAMPLECOUNT_1");
                failed = true;
            }
            if (!SDL_GPUTextureSupportsFormat(device, createinfo->format, SDL_GPU_TEXTURETYPE_3D, createinfo->usage)) {
                SDL_assert_release(!"For 3D textures: the format is unsupported for the given usage");
                failed = true;
            }
        } else {
            if (createinfo->type == SDL_GPU_TEXTURETYPE_2D_ARRAY) {
                // Array Texture Validation
                if (createinfo->sample_count > SDL_GPU_SAMPLECOUNT_1 &&
                    !device->supports_multiview_msaa && !AF_SupportsMultiviewMSAA(device)) {
                    SDL_assert_release(!"Multisampled 2D array textures require multiview MSAA support");
                    failed = true;
                }
            }
            if (createinfo->sample_count > SDL_GPU_SAMPLECOUNT_1 && createinfo->num_levels > 1) {
                SDL_assert_release(!"For 2D multisample textures: num_levels must be 1");
                failed = true;
            }
            if (!SDL_GPUTextureSupportsFormat(
                    device,
                    createinfo->format,
                    (createinfo->usage & SDL_GPU_TEXTUREUSAGE_FOVEATION_MAP) ? createinfo->type : SDL_GPU_TEXTURETYPE_2D,
                    createinfo->usage)) {
                SDL_assert_release(!"For 2D textures: the format is unsupported for the given usage");
                failed = true;
            }
        }

        if (failed) {
            return NULL;
        }
    }

    if (createinfo->usage & SDL_GPU_TEXTUREUSAGE_TRANSIENT) {
        const SDL_GPUTextureUsageFlags allowedAttachmentUsage =
            SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
        if ((createinfo->usage & allowedAttachmentUsage) == 0 ||
            (createinfo->usage & ~(allowedAttachmentUsage | SDL_GPU_TEXTUREUSAGE_TRANSIENT | SDL_GPU_TEXTUREUSAGE_SUBSAMPLED)) != 0 ||
            createinfo->num_levels != 1) {
            SDL_SetError("Invalid usage or mip level count for transient texture");
            return NULL;
        }
    }

    if (createinfo->usage & SDL_GPU_TEXTUREUSAGE_SUBSAMPLED) {
        const SDL_GPUTextureUsageFlags allowedAttachmentUsage =
            SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
        const SDL_GPUTextureUsageFlags allowedUsage =
            allowedAttachmentUsage |
            SDL_GPU_TEXTUREUSAGE_SUBSAMPLED |
            SDL_GPU_TEXTUREUSAGE_TRANSIENT |
            SDL_GPU_TEXTUREUSAGE_SAMPLER;
        if (!device->foveation_caps.supports_subsampled_attachments ||
            (createinfo->type != SDL_GPU_TEXTURETYPE_2D && createinfo->type != SDL_GPU_TEXTURETYPE_2D_ARRAY) ||
            createinfo->num_levels != 1 ||
            (createinfo->usage & allowedAttachmentUsage) == 0 ||
            (createinfo->usage & ~allowedUsage) != 0) {
            SDL_SetError("Invalid type, usage, mip count, or device support for subsampled texture");
            return NULL;
        }
    }

    if (createinfo->usage & SDL_GPU_TEXTUREUSAGE_FOVEATION_MAP) {
        const SDL_GPUFoveationCapabilities *caps = &device->foveation_caps;
        const SDL_GPUTextureUsageFlags allowedUsage =
            SDL_GPU_TEXTUREUSAGE_FOVEATION_MAP |
            (caps->supports_compute_write ? SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE : 0);
        if ((caps->method != SDL_GPU_FOVEATIONMETHOD_FRAGMENT_DENSITY_MAP &&
             caps->method != SDL_GPU_FOVEATIONMETHOD_SHADING_RATE_IMAGE) ||
            createinfo->num_levels != 1 ||
            createinfo->sample_count != SDL_GPU_SAMPLECOUNT_1 ||
            createinfo->format != caps->map_format ||
            (createinfo->usage & ~allowedUsage) != 0 ||
            !((createinfo->type == SDL_GPU_TEXTURETYPE_2D && createinfo->layer_count_or_depth == 1) ||
              (caps->supports_layered_map &&
               createinfo->type == SDL_GPU_TEXTURETYPE_2D_ARRAY &&
               createinfo->layer_count_or_depth >= 1))) {
            SDL_SetError("Invalid format, type, usage, mip count, sample count, or layers for foveation map texture");
            return NULL;
        }
    }

    if (createinfo->type == SDL_GPU_TEXTURETYPE_2D_ARRAY &&
        createinfo->sample_count > SDL_GPU_SAMPLECOUNT_1 &&
        !device->supports_multiview_msaa && !AF_SupportsMultiviewMSAA(device)) {
        SDL_SetError("Multisampled 2D array textures are not supported by this GPU device");
        return NULL;
    }

    if (createinfo->props != 0 &&
        SDL_GetPointerProperty(createinfo->props, SDL_PROP_GPU_TEXTURE_CREATE_METAL_TEXTURE_POINTER, NULL) != NULL &&
        SDL_strcmp(device->backend, "metal") != 0) {
        SDL_SetError("SDL_PROP_GPU_TEXTURE_CREATE_METAL_TEXTURE_POINTER is only supported on the Metal backend");
        return NULL;
    }

    return device->CreateTexture(
        device->driverData,
        createinfo);
}

Uint32 SDL_GetGPUTextureBackingCount(SDL_GPUTexture *texture)
{
    return texture ? ((const TextureCommonHeader *)texture)->backing_count : 0;
}

Uint32 SDL_GetGPUTextureTransientBackingCount(SDL_GPUTexture *texture)
{
    return texture ? ((const TextureCommonHeader *)texture)->transient_backing_count : 0;
}

SDL_GPUBuffer *SDL_CreateGPUBuffer(
    SDL_GPUDevice *device,
    const SDL_GPUBufferCreateInfo *createinfo)
{
    CHECK_DEVICE_MAGIC(device, NULL);

    CHECK_PARAM(createinfo == NULL) {
        SDL_InvalidParamError("createinfo");
        return NULL;
    }

    Uint32 size = createinfo->size;
    if (size < 4) {
        SDL_LogWarn(SDL_LOG_CATEGORY_GPU, "Cannot create a GPU buffer with size less than 4 bytes, resizing to 4 bytes");
        size = 4;
    }

    const char *debugName = SDL_GetStringProperty(createinfo->props, SDL_PROP_GPU_BUFFER_CREATE_NAME_STRING, NULL);
    bool persistentMap = SDL_GetBooleanProperty(createinfo->props, SDL_PROP_GPU_BUFFER_CREATE_PERSISTENT_MAP_BOOLEAN, false);

    if (persistentMap) {
        if (!device->supports_persistent_mapped_buffers) {
            SDL_SetError("Device does not support persistent mapped buffers");
            return NULL;
        }
        if (createinfo->usage == 0) {
            if (device->debug_mode) {
                SDL_assert_release(!"Persistent mapped buffers must specify at least one read usage flag!");
            }
            SDL_SetError("Persistent mapped buffers must specify at least one read usage flag");
            return NULL;
        }
        if ((createinfo->usage & (SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_WRITE | SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_WRITE |
                                  SDL_GPU_BUFFERUSAGE_QUERY | SDL_GPU_BUFFERUSAGE_ACCELERATION_STRUCTURE_SCRATCH)) != 0) {
            if (device->debug_mode) {
                SDL_assert_release(!"Persistent mapped buffers cannot be written by the GPU!");
            }
            SDL_SetError("Persistent mapped buffers cannot be written by the GPU");
            return NULL;
        }
    }

    return device->CreateBuffer(
        device->driverData,
        createinfo->usage,
        size,
        persistentMap,
        debugName);
}

void *SDL_GetGPUBufferMappedPointer(
    SDL_GPUDevice *device,
    SDL_GPUBuffer *buffer)
{
    BufferCommonHeader *header;

    CHECK_DEVICE_MAGIC(device, NULL);

    CHECK_PARAM(buffer == NULL) {
        SDL_InvalidParamError("buffer");
        return NULL;
    }

    header = (BufferCommonHeader *)buffer;
    if (!header->persistent_mapped) {
        SDL_SetError("Buffer was not created with persistent mapping");
        return NULL;
    }

    return device->GetBufferMappedPointer(
        device->driverData,
        buffer);
}

bool SDL_FlushGPUBufferRange(
    SDL_GPUDevice *device,
    SDL_GPUBuffer *buffer,
    Uint32 offset,
    Uint32 size)
{
    BufferCommonHeader *header;

    CHECK_DEVICE_MAGIC(device, false);

    CHECK_PARAM(buffer == NULL) {
        SDL_InvalidParamError("buffer");
        return false;
    }

    header = (BufferCommonHeader *)buffer;
    if (!header->persistent_mapped) {
        SDL_SetError("Buffer was not created with persistent mapping");
        return false;
    }

    if (offset > header->size || size > header->size - offset) {
        if (device->debug_mode) {
            SDL_assert_release(!"Flush range exceeds buffer bounds!");
        }
        SDL_SetError("Flush range exceeds buffer bounds");
        return false;
    }

    if (size == 0) {
        return true;
    }

    return device->FlushBufferRange(
        device->driverData,
        buffer,
        offset,
        size);
}

SDL_GPUTransferBuffer *SDL_CreateGPUTransferBuffer(
    SDL_GPUDevice *device,
    const SDL_GPUTransferBufferCreateInfo *createinfo)
{
    CHECK_DEVICE_MAGIC(device, NULL);

    CHECK_PARAM(createinfo == NULL) {
        SDL_InvalidParamError("createinfo");
        return NULL;
    }

    if (device->debug_mode) {
        if (createinfo->usage != SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD &&
            createinfo->usage != SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD) {
            SDL_assert_release(!"Invalid transfer buffer usage!");
            return NULL;
        }
    }

    const char *debugName = SDL_GetStringProperty(createinfo->props, SDL_PROP_GPU_TRANSFERBUFFER_CREATE_NAME_STRING, NULL);

    return device->CreateTransferBuffer(
        device->driverData,
        createinfo->usage,
        createinfo->size,
        debugName);
}

// Debug Naming

void SDL_SetGPUBufferName(
    SDL_GPUDevice *device,
    SDL_GPUBuffer *buffer,
    const char *text)
{
    CHECK_DEVICE_MAGIC(device, );

    CHECK_PARAM(buffer == NULL) {
        SDL_InvalidParamError("buffer");
        return;
    }
    CHECK_PARAM(text == NULL) {
        SDL_InvalidParamError("text");
        return;
    }

    device->SetBufferName(
        device->driverData,
        buffer,
        text);
}

void SDL_SetGPUTextureName(
    SDL_GPUDevice *device,
    SDL_GPUTexture *texture,
    const char *text)
{
    CHECK_DEVICE_MAGIC(device, );

    CHECK_PARAM(texture == NULL) {
        SDL_InvalidParamError("texture");
        return;
    }
    CHECK_PARAM(text == NULL) {
        SDL_InvalidParamError("text");
        return;
    }

    device->SetTextureName(
        device->driverData,
        texture,
        text);
}

void SDL_InsertGPUDebugLabel(
    SDL_GPUCommandBuffer *command_buffer,
    const char *text)
{
    CHECK_PARAM(command_buffer == NULL) {
        SDL_InvalidParamError("command_buffer");
        return;
    }
    CHECK_PARAM(text == NULL) {
        SDL_InvalidParamError("text");
        return;
    }

    if (COMMAND_BUFFER_DEVICE->debug_mode) {
        CHECK_COMMAND_BUFFER
    }

    COMMAND_BUFFER_DEVICE->InsertDebugLabel(
        command_buffer,
        text);
}

void SDL_PushGPUDebugGroup(
    SDL_GPUCommandBuffer *command_buffer,
    const char *name)
{
    CHECK_PARAM(command_buffer == NULL) {
        SDL_InvalidParamError("command_buffer");
        return;
    }
    CHECK_PARAM(name == NULL) {
        SDL_InvalidParamError("name");
        return;
    }

    if (COMMAND_BUFFER_DEVICE->debug_mode) {
        CHECK_COMMAND_BUFFER
    }

    COMMAND_BUFFER_DEVICE->PushDebugGroup(
        command_buffer,
        name);
}

void SDL_PopGPUDebugGroup(
    SDL_GPUCommandBuffer *command_buffer)
{
    CHECK_PARAM(command_buffer == NULL) {
        SDL_InvalidParamError("command_buffer");
        return;
    }

    if (COMMAND_BUFFER_DEVICE->debug_mode) {
        CHECK_COMMAND_BUFFER
    }

    COMMAND_BUFFER_DEVICE->PopDebugGroup(
        command_buffer);
}

// Disposal

void SDL_ReleaseGPUTexture(
    SDL_GPUDevice *device,
    SDL_GPUTexture *texture)
{
    if(texture == NULL) {
        return;
    }

    CHECK_DEVICE_MAGIC(device, );

    device->ReleaseTexture(
        device->driverData,
        texture);
}

void SDL_ReleaseGPUSampler(
    SDL_GPUDevice *device,
    SDL_GPUSampler *sampler)
{
    if(sampler == NULL) {
        return;
    }

    CHECK_DEVICE_MAGIC(device, );

    device->ReleaseSampler(
        device->driverData,
        sampler);
}

void SDL_ReleaseGPUBuffer(
    SDL_GPUDevice *device,
    SDL_GPUBuffer *buffer)
{
    if(buffer == NULL) {
        return;
    }

    CHECK_DEVICE_MAGIC(device, );

    device->ReleaseBuffer(
        device->driverData,
        buffer);
}

void SDL_ReleaseGPUTransferBuffer(
    SDL_GPUDevice *device,
    SDL_GPUTransferBuffer *transfer_buffer)
{
    if(transfer_buffer == NULL) {
        return;
    }

    CHECK_DEVICE_MAGIC(device, );

    device->ReleaseTransferBuffer(
        device->driverData,
        transfer_buffer);
}

void SDL_ReleaseGPUShader(
    SDL_GPUDevice *device,
    SDL_GPUShader *shader)
{
    if(shader == NULL) {
        return;
    }

    CHECK_DEVICE_MAGIC(device, );

    device->ReleaseShader(
        device->driverData,
        shader);
}

void SDL_ReleaseGPUComputePipeline(
    SDL_GPUDevice *device,
    SDL_GPUComputePipeline *compute_pipeline)
{
    if(compute_pipeline == NULL) {
        return;
    }

    CHECK_DEVICE_MAGIC(device, );

    device->ReleaseComputePipeline(
        device->driverData,
        compute_pipeline);
}

void SDL_ReleaseGPUGraphicsPipeline(
    SDL_GPUDevice *device,
    SDL_GPUGraphicsPipeline *graphics_pipeline)
{
    if(graphics_pipeline == NULL) {
        return;
    }

    CHECK_DEVICE_MAGIC(device, );

    device->ReleaseGraphicsPipeline(
        device->driverData,
        graphics_pipeline);
}

// Command Buffer

SDL_GPUCommandBuffer *SDL_AcquireGPUCommandBuffer(
    SDL_GPUDevice *device)
{
    SDL_GPUCommandBuffer *command_buffer;
    CommandBufferCommonHeader *commandBufferHeader;

    CHECK_DEVICE_MAGIC(device, NULL);

    command_buffer = device->AcquireCommandBuffer(
        device->driverData);

    if (command_buffer == NULL) {
        return NULL;
    }

    commandBufferHeader = (CommandBufferCommonHeader *)command_buffer;
    commandBufferHeader->device = device;
    commandBufferHeader->render_pass.command_buffer = command_buffer;
    commandBufferHeader->compute_pass.command_buffer = command_buffer;
    commandBufferHeader->copy_pass.command_buffer = command_buffer;
    commandBufferHeader->acceleration_structure_pass.command_buffer = command_buffer;
    commandBufferHeader->submitted = false;
    commandBufferHeader->pre_submit_callback_count = 0;

    if (device->debug_mode) {
        commandBufferHeader->render_pass.in_progress = false;
        commandBufferHeader->render_pass.graphics_pipeline = NULL;
        commandBufferHeader->render_pass.view_mask = 0;
        commandBufferHeader->compute_pass.in_progress = false;
        commandBufferHeader->compute_pass.compute_pipeline = NULL;
        commandBufferHeader->copy_pass.in_progress = false;
        commandBufferHeader->acceleration_structure_pass.in_progress = false;
        commandBufferHeader->swapchain_texture_acquired = false;
        commandBufferHeader->ignore_render_pass_texture_validation = false;
        SDL_zeroa(commandBufferHeader->render_pass.vertex_sampler_bound);
        SDL_zeroa(commandBufferHeader->render_pass.vertex_storage_texture_bound);
        SDL_zeroa(commandBufferHeader->render_pass.vertex_storage_buffer_bound);
        SDL_zeroa(commandBufferHeader->render_pass.fragment_sampler_bound);
        SDL_zeroa(commandBufferHeader->render_pass.fragment_storage_texture_bound);
        SDL_zeroa(commandBufferHeader->render_pass.fragment_storage_buffer_bound);
        SDL_zeroa(commandBufferHeader->compute_pass.sampler_bound);
        SDL_zeroa(commandBufferHeader->compute_pass.read_only_storage_texture_bound);
        SDL_zeroa(commandBufferHeader->compute_pass.read_only_storage_buffer_bound);
        SDL_zeroa(commandBufferHeader->compute_pass.read_write_storage_texture_bound);
        SDL_zeroa(commandBufferHeader->compute_pass.read_write_storage_buffer_bound);
        SDL_zeroa(commandBufferHeader->compute_pass.acceleration_structure_bound);
    }

    return command_buffer;
}

bool SDL_SetGPUCommandBufferTimingEnabled(
    SDL_GPUCommandBuffer *command_buffer,
    bool enabled)
{
    CHECK_PARAM(command_buffer == NULL) {
        SDL_InvalidParamError("command_buffer");
        return false;
    }

    if (COMMAND_BUFFER_DEVICE->debug_mode) {
        CHECK_COMMAND_BUFFER_RETURN_FALSE
        CHECK_ANY_PASS_IN_PROGRESS("Cannot change command buffer timing during a pass!", false);
    }

    return COMMAND_BUFFER_DEVICE->SetCommandBufferTimingEnabled(
        command_buffer,
        enabled);
}

bool SDL_AddGPUCommandBufferPreSubmitCallback(
    SDL_GPUCommandBuffer *command_buffer,
    SDL_GPUPreSubmitCallback callback,
    void *userdata)
{
    CommandBufferCommonHeader *commandBufferHeader;

    CHECK_PARAM(command_buffer == NULL) {
        SDL_InvalidParamError("command_buffer");
        return false;
    }
    CHECK_PARAM(callback == NULL) {
        SDL_InvalidParamError("callback");
        return false;
    }

    commandBufferHeader = (CommandBufferCommonHeader *)command_buffer;
    if (commandBufferHeader->submitted) {
        if (COMMAND_BUFFER_DEVICE->debug_mode) {
            SDL_assert_release(!"Cannot add pre-submit callback to an already submitted or cancelled command buffer!");
        }
        SDL_SetError("Cannot add pre-submit callback to an already submitted or cancelled command buffer");
        return false;
    }

    if (commandBufferHeader->pre_submit_callback_count == commandBufferHeader->pre_submit_callback_capacity) {
        Uint32 newCapacity = commandBufferHeader->pre_submit_callback_capacity > 0
            ? commandBufferHeader->pre_submit_callback_capacity * 2
            : 4;
        CommandBufferPreSubmitCallbackEntry *newEntries = (CommandBufferPreSubmitCallbackEntry *)SDL_realloc(
            commandBufferHeader->pre_submit_callbacks,
            newCapacity * sizeof(CommandBufferPreSubmitCallbackEntry));
        if (newEntries == NULL) {
            return false;
        }
        commandBufferHeader->pre_submit_callbacks = newEntries;
        commandBufferHeader->pre_submit_callback_capacity = newCapacity;
    }

    commandBufferHeader->pre_submit_callbacks[commandBufferHeader->pre_submit_callback_count].callback = callback;
    commandBufferHeader->pre_submit_callbacks[commandBufferHeader->pre_submit_callback_count].userdata = userdata;
    commandBufferHeader->pre_submit_callback_count += 1;

    return true;
}

void *SDL_GetGPUMetalCommandBuffer(
    SDL_GPUCommandBuffer *command_buffer)
{
    CHECK_PARAM(command_buffer == NULL) {
        SDL_InvalidParamError("command_buffer");
        return NULL;
    }

    if (COMMAND_BUFFER_DEVICE->GetMetalCommandBuffer == NULL) {
        SDL_SetError("SDL_GetGPUMetalCommandBuffer is only supported on the Metal backend");
        return NULL;
    }

    return COMMAND_BUFFER_DEVICE->GetMetalCommandBuffer(command_buffer);
}

bool SDL_PresentGPUMetalDrawable(
    SDL_GPUCommandBuffer *command_buffer,
    void *mtl_drawable)
{
    CommandBufferCommonHeader *commandBufferHeader;

    CHECK_PARAM(command_buffer == NULL) {
        SDL_InvalidParamError("command_buffer");
        return false;
    }
    CHECK_PARAM(mtl_drawable == NULL) {
        SDL_InvalidParamError("mtl_drawable");
        return false;
    }

    commandBufferHeader = (CommandBufferCommonHeader *)command_buffer;
    if (COMMAND_BUFFER_DEVICE->PresentMetalDrawable == NULL) {
        SDL_SetError("SDL_PresentGPUMetalDrawable is only supported on the Metal backend");
        return false;
    }

    if (commandBufferHeader->submitted) {
        if (COMMAND_BUFFER_DEVICE->debug_mode) {
            SDL_assert_release(!"Cannot present Metal drawable on an already submitted or cancelled command buffer!");
        }
        SDL_SetError("Cannot present Metal drawable on an already submitted or cancelled command buffer");
        return false;
    }

    return COMMAND_BUFFER_DEVICE->PresentMetalDrawable(command_buffer, mtl_drawable);
}

bool SDL_AddGPUMetalDrawablePresentCallback(
    SDL_GPUCommandBuffer *command_buffer,
    SDL_GPUMetalPresentCallback callback,
    void *userdata)
{
    CommandBufferCommonHeader *commandBufferHeader;

    CHECK_PARAM(command_buffer == NULL) {
        SDL_InvalidParamError("command_buffer");
        return false;
    }
    CHECK_PARAM(callback == NULL) {
        SDL_InvalidParamError("callback");
        return false;
    }

    commandBufferHeader = (CommandBufferCommonHeader *)command_buffer;
    if (COMMAND_BUFFER_DEVICE->AddMetalDrawablePresentCallback == NULL) {
        SDL_SetError("SDL_AddGPUMetalDrawablePresentCallback is only supported on the Metal backend");
        return false;
    }

    if (commandBufferHeader->submitted) {
        if (COMMAND_BUFFER_DEVICE->debug_mode) {
            SDL_assert_release(!"Cannot add Metal present callback to an already submitted or cancelled command buffer!");
        }
        SDL_SetError("Cannot add Metal present callback to an already submitted or cancelled command buffer");
        return false;
    }

    return COMMAND_BUFFER_DEVICE->AddMetalDrawablePresentCallback(command_buffer, callback, userdata);
}

// Uniforms

void SDL_PushGPUVertexUniformData(
    SDL_GPUCommandBuffer *command_buffer,
    Uint32 slot_index,
    const void *data,
    Uint32 length)
{
    CHECK_PARAM(command_buffer == NULL) {
        SDL_InvalidParamError("command_buffer");
        return;
    }
    CHECK_PARAM(data == NULL) {
        SDL_InvalidParamError("data");
        return;
    }
    CHECK_PARAM(slot_index >= MAX_UNIFORM_BUFFERS_PER_STAGE) {
        SDL_SetError("slot_index exceeds MAX_UNIFORM_BUFFERS_PER_STAGE");
        return;
    }

    if (COMMAND_BUFFER_DEVICE->debug_mode) {
        CHECK_COMMAND_BUFFER
    }

    COMMAND_BUFFER_DEVICE->PushVertexUniformData(
        command_buffer,
        slot_index,
        data,
        length);
}

void SDL_PushGPUFragmentUniformData(
    SDL_GPUCommandBuffer *command_buffer,
    Uint32 slot_index,
    const void *data,
    Uint32 length)
{
    CHECK_PARAM(command_buffer == NULL) {
        SDL_InvalidParamError("command_buffer");
        return;
    }
    CHECK_PARAM(data == NULL) {
        SDL_InvalidParamError("data");
        return;
    }
    CHECK_PARAM(slot_index >= MAX_UNIFORM_BUFFERS_PER_STAGE) {
        SDL_SetError("slot_index exceeds MAX_UNIFORM_BUFFERS_PER_STAGE");
        return;
    }

    if (COMMAND_BUFFER_DEVICE->debug_mode) {
        CHECK_COMMAND_BUFFER
    }

    COMMAND_BUFFER_DEVICE->PushFragmentUniformData(
        command_buffer,
        slot_index,
        data,
        length);
}

void SDL_PushGPUComputeUniformData(
    SDL_GPUCommandBuffer *command_buffer,
    Uint32 slot_index,
    const void *data,
    Uint32 length)
{
    CHECK_PARAM(command_buffer == NULL) {
        SDL_InvalidParamError("command_buffer");
        return;
    }
    CHECK_PARAM(data == NULL) {
        SDL_InvalidParamError("data");
        return;
    }
    CHECK_PARAM(slot_index >= MAX_UNIFORM_BUFFERS_PER_STAGE) {
        SDL_SetError("slot_index exceeds MAX_UNIFORM_BUFFERS_PER_STAGE");
        return;
    }

    if (COMMAND_BUFFER_DEVICE->debug_mode) {
        CHECK_COMMAND_BUFFER
    }

    COMMAND_BUFFER_DEVICE->PushComputeUniformData(
        command_buffer,
        slot_index,
        data,
        length);
}

static bool SDL_GPU_CheckQueryBuffer(const SDL_GPUBuffer *buffer)
{
    const BufferCommonHeader *header = (const BufferCommonHeader *)buffer;
    if (!header || header->persistent_mapped || !(header->usage & SDL_GPU_BUFFERUSAGE_QUERY)) {
        return SDL_SetError("A query buffer must have SDL_GPU_BUFFERUSAGE_QUERY and cannot be persistently mapped");
    }
    if (header->size < sizeof(Uint64)) {
        return SDL_SetError("Query buffer is too small for a query result");
    }
    return true;
}

static bool SDL_GPU_CheckTimestampInfo(const SDL_GPUTimestampInfo *info)
{
    if (!info) {
        return true;
    }
    if (!SDL_GPU_CheckQueryBuffer(info->timestamp_buffer)) {
        return false;
    }
    if (info->pass_start_timestamp_offset % sizeof(Uint64) || info->pass_end_timestamp_offset % sizeof(Uint64)) {
        return SDL_SetError("Timestamp offsets must be 8-byte aligned");
    }

    const BufferCommonHeader *buffer = (const BufferCommonHeader *)info->timestamp_buffer;
    if (info->pass_start_timestamp_offset > buffer->size - sizeof(Uint64) ||
        info->pass_end_timestamp_offset > buffer->size - sizeof(Uint64)) {
        return SDL_SetError("Timestamp destination range exceeds buffer size");
    }
    return true;
}

// Render Pass

static bool SDL_GPU_CheckStorageTextureBinding(const SDL_GPUStorageTextureReadWriteBinding *binding, bool compute)
{
    const TextureCommonHeader *texture = (const TextureCommonHeader *)binding->texture;
    const SDL_GPUTextureUsageFlags usage = compute
        ? SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE | SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_SIMULTANEOUS_READ_WRITE
        : SDL_GPU_TEXTUREUSAGE_GRAPHICS_STORAGE_WRITE | SDL_GPU_TEXTUREUSAGE_GRAPHICS_STORAGE_SIMULTANEOUS_READ_WRITE;

    if (!texture || !(texture->info.usage & usage)) {
        return SDL_SetError("Storage texture must support %s writes", compute ? "compute" : "graphics");
    }
    if (binding->mip_level >= texture->info.num_levels) {
        return SDL_SetError("Invalid storage texture mip level");
    }
    // A volume has one subresource per mip. Depth slices are not array layers.
    if (texture->info.type == SDL_GPU_TEXTURETYPE_3D) {
        if (binding->layer != 0) {
            return SDL_SetError("A 3D storage texture must use layer zero");
        }
    } else if (!(compute && binding->layer == SDL_GPU_STORAGE_TEXTURE_ALL_LAYERS) &&
               binding->layer >= texture->info.layer_count_or_depth) {
        return SDL_SetError("Invalid storage texture layer");
    }
    return true;
}

static bool SDL_GPU_CheckGraphicsWrites(
    const SDL_GPUStorageTextureReadWriteBinding *textures, Uint32 num_textures,
    const SDL_GPUStorageBufferReadWriteBinding *buffers, Uint32 num_buffers)
{
    for (Uint32 i = 0; i < num_textures; ++i) {
        if (!SDL_GPU_CheckStorageTextureBinding(&textures[i], false)) {
            return false;
        }
    }
    for (Uint32 i = 0; i < num_buffers; ++i) {
        const BufferCommonHeader *buffer = (const BufferCommonHeader *)buffers[i].buffer;
        if (!buffer || buffer->persistent_mapped || !(buffer->usage & SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_WRITE)) {
            return SDL_SetError("A graphics storage buffer must support graphics writes and cannot be persistently mapped");
        }
    }
    return true;
}

static SDL_GPURenderPass *SDL_BeginGPURenderPassInternal(
    SDL_GPUCommandBuffer *command_buffer,
    const SDL_GPURenderPassInfo *render_pass_info,
    const SDL_GPURenderPassCreateInfo *createinfo)
{
    CommandBufferCommonHeader *commandBufferHeader;
    const Uint32 view_mask = createinfo ? createinfo->view_mask : 0;
    const Uint32 required_layers = SDL_GPU_ViewMaskRequiredLayers(view_mask);
    SDL_GPUTexture *foveation_map = createinfo ? createinfo->foveation_map : NULL;
    const SDL_GPUFoveationOffset *foveation_offsets = createinfo ? createinfo->foveation_offsets : NULL;
    const Uint32 num_foveation_offsets = createinfo ? createinfo->num_foveation_offsets : 0;
    SDL_GPURasterizationRateMap *rasterization_rate_map = createinfo ? createinfo->rasterization_rate_map : NULL;

    CHECK_PARAM(command_buffer == NULL) {
        SDL_InvalidParamError("command_buffer");
        return NULL;
    }
    CHECK_PARAM(render_pass_info == NULL) {
        SDL_InvalidParamError("render_pass_info");
        return NULL;
    }
    CHECK_PARAM(render_pass_info->color_target_infos == NULL && render_pass_info->num_color_targets > 0) {
        SDL_InvalidParamError("color_target_infos");
        return NULL;
    }
    CHECK_PARAM(render_pass_info->readwrite_vertex_storage_texture_bindings == NULL && render_pass_info->num_readwrite_vertex_storage_texture_bindings > 0) {
        SDL_InvalidParamError("readwrite_vertex_storage_texture_bindings");
        return NULL;
    }
    CHECK_PARAM(render_pass_info->readwrite_vertex_storage_buffer_bindings == NULL && render_pass_info->num_readwrite_vertex_storage_buffer_bindings > 0) {
        SDL_InvalidParamError("readwrite_vertex_storage_buffer_bindings");
        return NULL;
    }
    CHECK_PARAM(render_pass_info->readwrite_fragment_storage_texture_bindings == NULL && render_pass_info->num_readwrite_fragment_storage_texture_bindings > 0) {
        SDL_InvalidParamError("readwrite_fragment_storage_texture_bindings");
        return NULL;
    }
    CHECK_PARAM(render_pass_info->readwrite_fragment_storage_buffer_bindings == NULL && render_pass_info->num_readwrite_fragment_storage_buffer_bindings > 0) {
        SDL_InvalidParamError("readwrite_fragment_storage_buffer_bindings");
        return NULL;
    }
    CHECK_PARAM(render_pass_info->num_color_targets > MAX_COLOR_TARGET_BINDINGS) {
        SDL_InvalidParamError("num_color_targets");
        return NULL;
    }
    CHECK_PARAM(render_pass_info->num_readwrite_vertex_storage_texture_bindings > MAX_STORAGE_WRITE_TEXTURES) {
        SDL_InvalidParamError("num_readwrite_vertex_storage_texture_bindings");
        return NULL;
    }
    CHECK_PARAM(render_pass_info->num_readwrite_vertex_storage_buffer_bindings > MAX_STORAGE_WRITE_BUFFERS) {
        SDL_InvalidParamError("num_readwrite_vertex_storage_buffer_bindings");
        return NULL;
    }
    CHECK_PARAM(render_pass_info->num_readwrite_fragment_storage_texture_bindings > MAX_STORAGE_WRITE_TEXTURES) {
        SDL_InvalidParamError("num_readwrite_fragment_storage_texture_bindings");
        return NULL;
    }
    CHECK_PARAM(render_pass_info->num_readwrite_fragment_storage_buffer_bindings > MAX_STORAGE_WRITE_BUFFERS) {
        SDL_InvalidParamError("num_readwrite_fragment_storage_buffer_bindings");
        return NULL;
    }
    if (!SDL_GPU_CheckTimestampInfo(render_pass_info->timestamp_info) ||
        (render_pass_info->occlusion_buffer && !SDL_GPU_CheckQueryBuffer(render_pass_info->occlusion_buffer))) {
        return NULL;
    }
    if (!SDL_GPU_CheckGraphicsWrites(render_pass_info->readwrite_vertex_storage_texture_bindings, render_pass_info->num_readwrite_vertex_storage_texture_bindings,
                                     render_pass_info->readwrite_vertex_storage_buffer_bindings, render_pass_info->num_readwrite_vertex_storage_buffer_bindings) ||
        !SDL_GPU_CheckGraphicsWrites(render_pass_info->readwrite_fragment_storage_texture_bindings, render_pass_info->num_readwrite_fragment_storage_texture_bindings,
                                     render_pass_info->readwrite_fragment_storage_buffer_bindings, render_pass_info->num_readwrite_fragment_storage_buffer_bindings)) {
        return NULL;
    }

    const Uint32 num_color_targets = render_pass_info->num_color_targets;
    const SDL_GPUColorTargetInfo *color_target_infos = render_pass_info->color_target_infos;
    const SDL_GPUDepthStencilTargetInfo2 *depth_stencil_target_info = render_pass_info->depth_stencil_target_info;

    if (view_mask != 0) {
        if (COMMAND_BUFFER_DEVICE->max_multiview_views == 0) {
            SDL_SetError("Single-pass multiview is not supported by this GPU device");
            return NULL;
        }
        if (required_layers > COMMAND_BUFFER_DEVICE->max_multiview_views) {
            SDL_SetError("Render pass view_mask requires %u views, but device supports at most %u",
                         required_layers, COMMAND_BUFFER_DEVICE->max_multiview_views);
            return NULL;
        }
        if (num_color_targets == 0 && depth_stencil_target_info == NULL) {
            SDL_SetError("Multiview render pass requires at least one color or depth-stencil target");
            return NULL;
        }
        for (Uint32 i = 0; i < num_color_targets; i += 1) {
            if (color_target_infos[i].texture == NULL) {
                SDL_InvalidParamError("color_target_infos[i].texture");
                return NULL;
            }
            TextureCommonHeader *textureHeader = (TextureCommonHeader *)color_target_infos[i].texture;
            if (textureHeader->info.type == SDL_GPU_TEXTURETYPE_3D) {
                SDL_SetError("Multiview color target cannot be a 3D texture");
                return NULL;
            }
            if (!(textureHeader->info.usage & SDL_GPU_TEXTUREUSAGE_COLOR_TARGET)) {
                SDL_SetError("Multiview color target must have COLOR_TARGET usage");
                return NULL;
            }
            if (textureHeader->info.sample_count > SDL_GPU_SAMPLECOUNT_1 &&
                !COMMAND_BUFFER_DEVICE->supports_multiview_msaa) {
                SDL_SetError("Multisampled single-pass multiview is not supported by this GPU device");
                return NULL;
            }
            if (color_target_infos[i].mip_level >= textureHeader->info.num_levels ||
                color_target_infos[i].layer_or_depth_plane > textureHeader->info.layer_count_or_depth ||
                required_layers > textureHeader->info.layer_count_or_depth - color_target_infos[i].layer_or_depth_plane) {
                SDL_SetError("Multiview color target does not have enough array layers for view_mask");
                return NULL;
            }
            if (color_target_infos[i].store_op == SDL_GPU_STOREOP_RESOLVE ||
                color_target_infos[i].store_op == SDL_GPU_STOREOP_RESOLVE_AND_STORE) {
                if (color_target_infos[i].resolve_texture == NULL) {
                    SDL_InvalidParamError("color_target_infos[i].resolve_texture");
                    return NULL;
                }
                TextureCommonHeader *resolveHeader = (TextureCommonHeader *)color_target_infos[i].resolve_texture;
                if (resolveHeader->info.type == SDL_GPU_TEXTURETYPE_3D) {
                    SDL_SetError("Multiview resolve target cannot be a 3D texture");
                    return NULL;
                }
                if (!(resolveHeader->info.usage & SDL_GPU_TEXTUREUSAGE_COLOR_TARGET)) {
                    SDL_SetError("Multiview resolve target must have COLOR_TARGET usage");
                    return NULL;
                }
                if (color_target_infos[i].resolve_mip_level >= resolveHeader->info.num_levels ||
                    color_target_infos[i].resolve_layer > resolveHeader->info.layer_count_or_depth ||
                    required_layers > resolveHeader->info.layer_count_or_depth - color_target_infos[i].resolve_layer) {
                    SDL_SetError("Multiview resolve target does not have enough array layers for view_mask");
                    return NULL;
                }
            }
        }
        if (depth_stencil_target_info != NULL) {
            if (depth_stencil_target_info->texture == NULL) {
                SDL_InvalidParamError("depth_stencil_target_info->texture");
                return NULL;
            }
            TextureCommonHeader *depthHeader = (TextureCommonHeader *)depth_stencil_target_info->texture;
            if (depthHeader->info.type == SDL_GPU_TEXTURETYPE_3D) {
                SDL_SetError("Multiview depth-stencil target cannot be a 3D texture");
                return NULL;
            }
            if (!(depthHeader->info.usage & SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET)) {
                SDL_SetError("Multiview depth-stencil target must have DEPTH_STENCIL_TARGET usage");
                return NULL;
            }
            if (depthHeader->info.sample_count > SDL_GPU_SAMPLECOUNT_1 &&
                !COMMAND_BUFFER_DEVICE->supports_multiview_msaa) {
                SDL_SetError("Multisampled single-pass multiview is not supported by this GPU device");
                return NULL;
            }
            if (depth_stencil_target_info->mip_level >= depthHeader->info.num_levels ||
                depth_stencil_target_info->layer > depthHeader->info.layer_count_or_depth ||
                required_layers > depthHeader->info.layer_count_or_depth - depth_stencil_target_info->layer) {
                SDL_SetError("Multiview depth-stencil target does not have enough array layers for view_mask");
                return NULL;
            }
        }
    }

    if (foveation_map != NULL && rasterization_rate_map != NULL) {
        SDL_SetError("foveation_map and rasterization_rate_map are mutually exclusive");
        return NULL;
    }

    if (foveation_map == NULL && (foveation_offsets != NULL || num_foveation_offsets > 0)) {
        SDL_SetError("foveation_offsets requires a non-NULL foveation_map");
        return NULL;
    }

    if (rasterization_rate_map != NULL) {
        const SDL_GPUFoveationCapabilities *caps = &COMMAND_BUFFER_DEVICE->foveation_caps;
        const RasterizationRateMapCommonHeader *rrmHeader = (const RasterizationRateMapCommonHeader *)rasterization_rate_map;
        Uint32 maxPhysWidth = 0;
        Uint32 maxPhysHeight = 0;

        if (caps->method != SDL_GPU_FOVEATIONMETHOD_RASTERIZATION_RATE_MAP ||
            COMMAND_BUFFER_DEVICE->GetRasterizationRateMapPhysicalSize == NULL) {
            SDL_SetError("Foveated render passes with a rasterization_rate_map are not supported on this GPU device");
            return NULL;
        }
        if (num_color_targets == 0 && depth_stencil_target_info == NULL) {
            SDL_SetError("Foveated render pass requires at least one color or depth-stencil target");
            return NULL;
        }
        if (rrmHeader->num_layers < required_layers) {
            SDL_SetError("rasterization_rate_map layer count (%u) is less than required render pass layers (%u)",
                         rrmHeader->num_layers, required_layers);
            return NULL;
        }
        for (Uint32 l = 0; l < required_layers; l += 1) {
            Uint32 pw = 0;
            Uint32 ph = 0;
            if (!COMMAND_BUFFER_DEVICE->GetRasterizationRateMapPhysicalSize(
                    COMMAND_BUFFER_DEVICE->driverData,
                    rasterization_rate_map,
                    l,
                    &pw,
                    &ph)) {
                return NULL;
            }
            maxPhysWidth = SDL_max(maxPhysWidth, pw);
            maxPhysHeight = SDL_max(maxPhysHeight, ph);
        }
        for (Uint32 i = 0; i < num_color_targets; i += 1) {
            if (color_target_infos[i].texture == NULL) {
                SDL_InvalidParamError("color_target_infos[i].texture");
                return NULL;
            }
            const TextureCommonHeader *texHeader = (const TextureCommonHeader *)color_target_infos[i].texture;
            const Uint32 w = SDL_max(1u, texHeader->info.width >> color_target_infos[i].mip_level);
            const Uint32 h = SDL_max(1u, texHeader->info.height >> color_target_infos[i].mip_level);
            if (w < maxPhysWidth || h < maxPhysHeight) {
                SDL_SetError("Color target %u dimensions (%ux%u) are smaller than rasterization_rate_map physical size (%ux%u)",
                             i, w, h, maxPhysWidth, maxPhysHeight);
                return NULL;
            }
            if (color_target_infos[i].store_op == SDL_GPU_STOREOP_RESOLVE ||
                color_target_infos[i].store_op == SDL_GPU_STOREOP_RESOLVE_AND_STORE) {
                if (color_target_infos[i].resolve_texture == NULL) {
                    SDL_InvalidParamError("color_target_infos[i].resolve_texture");
                    return NULL;
                }
                const TextureCommonHeader *resolveHeader = (const TextureCommonHeader *)color_target_infos[i].resolve_texture;
                const Uint32 rw = SDL_max(1u, resolveHeader->info.width >> color_target_infos[i].resolve_mip_level);
                const Uint32 rh = SDL_max(1u, resolveHeader->info.height >> color_target_infos[i].resolve_mip_level);
                if (rw < maxPhysWidth || rh < maxPhysHeight) {
                    SDL_SetError("Resolve target %u dimensions (%ux%u) are smaller than rasterization_rate_map physical size (%ux%u)",
                                 i, rw, rh, maxPhysWidth, maxPhysHeight);
                    return NULL;
                }
            }
        }
        if (depth_stencil_target_info != NULL) {
            if (depth_stencil_target_info->texture == NULL) {
                SDL_InvalidParamError("depth_stencil_target_info->texture");
                return NULL;
            }
            const TextureCommonHeader *depthHeader = (const TextureCommonHeader *)depth_stencil_target_info->texture;
            const Uint32 w = SDL_max(1u, depthHeader->info.width >> depth_stencil_target_info->mip_level);
            const Uint32 h = SDL_max(1u, depthHeader->info.height >> depth_stencil_target_info->mip_level);
            if (w < maxPhysWidth || h < maxPhysHeight) {
                SDL_SetError("Depth-stencil target dimensions (%ux%u) are smaller than rasterization_rate_map physical size (%ux%u)",
                             w, h, maxPhysWidth, maxPhysHeight);
                return NULL;
            }
        }
    }

    if (foveation_map != NULL) {
        const SDL_GPUFoveationCapabilities *caps = &COMMAND_BUFFER_DEVICE->foveation_caps;
        const TextureCommonHeader *mapHeader = (const TextureCommonHeader *)foveation_map;
        Uint32 targetWidth = SDL_MAX_UINT32;
        Uint32 targetHeight = SDL_MAX_UINT32;
        SDL_GPUSampleCount passSampleCount = SDL_GPU_SAMPLECOUNT_1;
        bool hasTarget = false;

        if (caps->method != SDL_GPU_FOVEATIONMETHOD_FRAGMENT_DENSITY_MAP &&
            caps->method != SDL_GPU_FOVEATIONMETHOD_SHADING_RATE_IMAGE) {
            SDL_SetError("Foveated render passes with a foveation map are not supported on this GPU device");
            return NULL;
        }
        if ((mapHeader->info.usage & SDL_GPU_TEXTUREUSAGE_FOVEATION_MAP) == 0) {
            SDL_SetError("foveation_map must be created with SDL_GPU_TEXTUREUSAGE_FOVEATION_MAP");
            return NULL;
        }
        if (num_color_targets == 0 && depth_stencil_target_info == NULL) {
            SDL_SetError("Foveated render pass requires at least one color or depth-stencil target");
            return NULL;
        }

        for (Uint32 i = 0; i < num_color_targets; i += 1) {
            if (color_target_infos[i].texture == NULL) {
                SDL_InvalidParamError("color_target_infos[i].texture");
                return NULL;
            }
            const TextureCommonHeader *texHeader = (const TextureCommonHeader *)color_target_infos[i].texture;
            const Uint32 w = SDL_max(1u, texHeader->info.width >> color_target_infos[i].mip_level);
            const Uint32 h = SDL_max(1u, texHeader->info.height >> color_target_infos[i].mip_level);
            targetWidth = SDL_min(targetWidth, w);
            targetHeight = SDL_min(targetHeight, h);
            passSampleCount = texHeader->info.sample_count;
            hasTarget = true;
        }
        if (depth_stencil_target_info != NULL) {
            if (depth_stencil_target_info->texture == NULL) {
                SDL_InvalidParamError("depth_stencil_target_info->texture");
                return NULL;
            }
            const TextureCommonHeader *depthHeader = (const TextureCommonHeader *)depth_stencil_target_info->texture;
            const Uint32 w = SDL_max(1u, depthHeader->info.width >> depth_stencil_target_info->mip_level);
            const Uint32 h = SDL_max(1u, depthHeader->info.height >> depth_stencil_target_info->mip_level);
            targetWidth = SDL_min(targetWidth, w);
            targetHeight = SDL_min(targetHeight, h);
            if (!hasTarget) {
                passSampleCount = depthHeader->info.sample_count;
            }
            hasTarget = true;
        }

        if (!hasTarget || !SDL_GPU_FoveationSupportsSamples(caps, passSampleCount)) {
            SDL_SetError("Foveated rendering does not support the render target sample count on this GPU device");
            return NULL;
        }

        if (caps->method == SDL_GPU_FOVEATIONMETHOD_SHADING_RATE_IMAGE) {
            const Uint32 minMapWidth = (targetWidth + caps->tile_width - 1) / caps->tile_width;
            const Uint32 minMapHeight = (targetHeight + caps->tile_height - 1) / caps->tile_height;
            if (mapHeader->info.width < minMapWidth || mapHeader->info.height < minMapHeight) {
                SDL_SetError("foveation_map dimensions (%ux%u) are smaller than required (%ux%u) for target %ux%u",
                             mapHeader->info.width, mapHeader->info.height, minMapWidth, minMapHeight, targetWidth, targetHeight);
                return NULL;
            }
        } else if (mapHeader->info.width == 0 || mapHeader->info.height == 0) {
            SDL_SetError("foveation_map dimensions must be >= 1");
            return NULL;
        }

        if (mapHeader->info.layer_count_or_depth != 1 &&
            !(view_mask != 0 && caps->supports_layered_map && mapHeader->info.layer_count_or_depth >= required_layers)) {
            SDL_SetError("Incompatible foveation_map layer count (%u) for render pass",
                         mapHeader->info.layer_count_or_depth);
            return NULL;
        }

        if (num_foveation_offsets > 0) {
            if (foveation_offsets == NULL) {
                SDL_InvalidParamError("foveation_offsets");
                return NULL;
            }
            if (!caps->supports_offset || caps->offset_granularity_x == 0 || caps->offset_granularity_y == 0) {
                SDL_SetError("Per-view foveation offsets are not supported on this GPU device");
                return NULL;
            }
            if (num_foveation_offsets != 1 && num_foveation_offsets != required_layers) {
                SDL_SetError("num_foveation_offsets (%u) must be 1 or match the render pass layer count (%u)",
                             num_foveation_offsets, required_layers);
                return NULL;
            }
            if (num_foveation_offsets > 1 && mapHeader->info.layer_count_or_depth == 1) {
                SDL_SetError("Per-view foveation_offsets require a layered foveation_map");
                return NULL;
            }
            for (Uint32 i = 0; i < num_foveation_offsets; i += 1) {
                if ((foveation_offsets[i].x % (Sint32)caps->offset_granularity_x) != 0 ||
                    (foveation_offsets[i].y % (Sint32)caps->offset_granularity_y) != 0) {
                    SDL_SetError("foveation_offsets[%u] (%d,%d) is not aligned to offset granularity (%u,%u)",
                                 i, foveation_offsets[i].x, foveation_offsets[i].y,
                                 caps->offset_granularity_x, caps->offset_granularity_y);
                    return NULL;
                }
            }
        }
    }

    if (COMMAND_BUFFER_DEVICE->debug_mode) {
        CHECK_COMMAND_BUFFER_RETURN_NULL
        CHECK_ANY_PASS_IN_PROGRESS("Cannot begin render pass during another pass!", NULL);

        for (Uint32 i = 0; i < num_color_targets; i += 1) {
            TextureCommonHeader *textureHeader = (TextureCommonHeader *)color_target_infos[i].texture;

            if (textureHeader == NULL) {
                SDL_assert_release(!"Color target texture cannot be NULL!");
                return NULL;
            }

            if (color_target_infos[i].cycle && color_target_infos[i].load_op == SDL_GPU_LOADOP_LOAD) {
                SDL_assert_release(!"Cannot cycle color target when load op is LOAD!");
                return NULL;
            }

            if (textureHeader->info.usage & SDL_GPU_TEXTUREUSAGE_TRANSIENT) {
                if (color_target_infos[i].load_op == SDL_GPU_LOADOP_LOAD) {
                    SDL_assert_release(!"Transient color target cannot use LOAD load op!");
                    return NULL;
                }
                if (color_target_infos[i].store_op != SDL_GPU_STOREOP_DONT_CARE &&
                    color_target_infos[i].store_op != SDL_GPU_STOREOP_RESOLVE) {
                    SDL_assert_release(!"Transient color target must use DONT_CARE or RESOLVE store op!");
                    return NULL;
                }
            }

            if (color_target_infos[i].store_op == SDL_GPU_STOREOP_RESOLVE || color_target_infos[i].store_op == SDL_GPU_STOREOP_RESOLVE_AND_STORE) {
                if (color_target_infos[i].resolve_texture == NULL) {
                    SDL_assert_release(!"Store op is RESOLVE or RESOLVE_AND_STORE but resolve_texture is NULL!");
                    return NULL;
                } else {
                    TextureCommonHeader *resolveTextureHeader = (TextureCommonHeader *)color_target_infos[i].resolve_texture;
                    if (textureHeader->info.sample_count == SDL_GPU_SAMPLECOUNT_1) {
                        SDL_assert_release(!"Store op is RESOLVE or RESOLVE_AND_STORE but texture is not multisample!");
                        return NULL;
                    }
                    if (resolveTextureHeader->info.sample_count != SDL_GPU_SAMPLECOUNT_1) {
                        SDL_assert_release(!"Resolve texture must have a sample count of 1!");
                        return NULL;
                    }
                    if (resolveTextureHeader->info.format != textureHeader->info.format) {
                        SDL_assert_release(!"Resolve texture must have the same format as its corresponding color target!");
                        return NULL;
                    }
                    if (resolveTextureHeader->info.type == SDL_GPU_TEXTURETYPE_3D) {
                        SDL_assert_release(!"Resolve texture must not be of TEXTURETYPE_3D!");
                        return NULL;
                    }
                    if (!(resolveTextureHeader->info.usage & SDL_GPU_TEXTUREUSAGE_COLOR_TARGET)) {
                        SDL_assert_release(!"Resolve texture usage must include COLOR_TARGET!");
                        return NULL;
                    }
                    if (resolveTextureHeader->info.usage & SDL_GPU_TEXTUREUSAGE_TRANSIENT) {
                        SDL_assert_release(!"Resolve texture usage must not include TRANSIENT!");
                        return NULL;
                    }
                }
            }

            if (color_target_infos[i].layer_or_depth_plane >= textureHeader->info.layer_count_or_depth) {
                SDL_assert_release(!"Color target layer index must be less than the texture's layer count!");
                return NULL;
            }

            if (color_target_infos[i].mip_level >= textureHeader->info.num_levels) {
                SDL_assert_release(!"Color target mip level must be less than the texture's level count!");
                return NULL;
            }
        }

        if (depth_stencil_target_info != NULL) {
            TextureCommonHeader *textureHeader = (TextureCommonHeader *)depth_stencil_target_info->texture;

            if (textureHeader == NULL) {
                SDL_assert_release(!"Depth-stencil target texture cannot be NULL!");
                return NULL;
            }

            if (!(textureHeader->info.usage & SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET)) {
                SDL_assert_release(!"Depth target must have been created with the DEPTH_STENCIL_TARGET usage flag!");
                return NULL;
            }

            if (depth_stencil_target_info->cycle && (depth_stencil_target_info->load_op == SDL_GPU_LOADOP_LOAD || depth_stencil_target_info->stencil_load_op == SDL_GPU_LOADOP_LOAD)) {
                SDL_assert_release(!"Cannot cycle depth target when load op or stencil load op is LOAD!");
                return NULL;
            }

            if (depth_stencil_target_info->store_op == SDL_GPU_STOREOP_RESOLVE ||
                depth_stencil_target_info->stencil_store_op == SDL_GPU_STOREOP_RESOLVE ||
                depth_stencil_target_info->store_op == SDL_GPU_STOREOP_RESOLVE_AND_STORE ||
                depth_stencil_target_info->stencil_store_op == SDL_GPU_STOREOP_RESOLVE_AND_STORE) {
                SDL_assert_release(!"RESOLVE store ops are not supported for depth-stencil targets!");
                return NULL;
            }

            if (textureHeader->info.usage & SDL_GPU_TEXTUREUSAGE_TRANSIENT) {
                if (depth_stencil_target_info->load_op == SDL_GPU_LOADOP_LOAD) {
                    SDL_assert_release(!"Transient depth target cannot use LOAD load op!");
                    return NULL;
                }
                if (depth_stencil_target_info->store_op != SDL_GPU_STOREOP_DONT_CARE) {
                    SDL_assert_release(!"Transient depth target must use DONT_CARE store op!");
                    return NULL;
                }
                if (IsStencilFormat(textureHeader->info.format)) {
                    if (depth_stencil_target_info->stencil_load_op == SDL_GPU_LOADOP_LOAD) {
                        SDL_assert_release(!"Transient stencil target cannot use LOAD load op!");
                        return NULL;
                    }
                    if (depth_stencil_target_info->stencil_store_op != SDL_GPU_STOREOP_DONT_CARE) {
                        SDL_assert_release(!"Transient stencil target must use DONT_CARE store op!");
                        return NULL;
                    }
                }
            }
        }
    }

    if (!COMMAND_BUFFER_DEVICE->BeginRenderPass(command_buffer, render_pass_info, createinfo)) {
        return NULL;
    }

    commandBufferHeader = (CommandBufferCommonHeader *)command_buffer;
    commandBufferHeader->render_pass.occlusion_buffer_size = render_pass_info->occlusion_buffer ? ((const BufferCommonHeader *)render_pass_info->occlusion_buffer)->size : 0;
    commandBufferHeader->render_pass.occlusion_query_count = 0;
    commandBufferHeader->render_pass.active_occlusion_offset = SDL_MAX_UINT32;

    if (COMMAND_BUFFER_DEVICE->debug_mode) {
        commandBufferHeader->render_pass.in_progress = true;
        commandBufferHeader->render_pass.view_mask = view_mask;
        commandBufferHeader->render_pass.foveated = (foveation_map != NULL || rasterization_rate_map != NULL);
        commandBufferHeader->render_pass.max_viewport_width = SDL_MAX_UINT32;
        commandBufferHeader->render_pass.max_viewport_height = SDL_MAX_UINT32;

        for (Uint32 i = 0; i < num_color_targets; i += 1) {
            commandBufferHeader->render_pass.color_targets[i] = color_target_infos[i].texture;

            TextureCommonHeader *textureHeader = (TextureCommonHeader *)color_target_infos[i].texture;
            commandBufferHeader->render_pass.max_viewport_width = SDL_min(commandBufferHeader->render_pass.max_viewport_width, textureHeader->info.width);
            commandBufferHeader->render_pass.max_viewport_height = SDL_min(commandBufferHeader->render_pass.max_viewport_height, textureHeader->info.height);
        }
        commandBufferHeader->render_pass.num_color_targets = num_color_targets;

        if (depth_stencil_target_info != NULL) {
            commandBufferHeader->render_pass.depth_stencil_target = depth_stencil_target_info->texture;

            TextureCommonHeader *textureHeader = (TextureCommonHeader *)depth_stencil_target_info->texture;
            commandBufferHeader->render_pass.max_viewport_width = SDL_min(commandBufferHeader->render_pass.max_viewport_width, textureHeader->info.width);
            commandBufferHeader->render_pass.max_viewport_height = SDL_min(commandBufferHeader->render_pass.max_viewport_height, textureHeader->info.height);
        } else {
            commandBufferHeader->render_pass.depth_stencil_target = NULL;
        }
        if (rasterization_rate_map != NULL) {
            const RasterizationRateMapCommonHeader *rrmHeader = (const RasterizationRateMapCommonHeader *)rasterization_rate_map;
            commandBufferHeader->render_pass.max_viewport_width = rrmHeader->screen_width;
            commandBufferHeader->render_pass.max_viewport_height = rrmHeader->screen_height;
        }
    }

    return (SDL_GPURenderPass *)&(commandBufferHeader->render_pass);
}

static SDL_GPURenderPass *SDL_BeginGPURenderPassLegacy(
    SDL_GPUCommandBuffer *command_buffer,
    const SDL_GPUColorTargetInfo *color_target_infos,
    Uint32 num_color_targets,
    const SDL_GPUDepthStencilTargetInfo *depth_stencil_target_info,
    const SDL_GPURenderPassCreateInfo *createinfo)
{
    return SDL_BeginGPURenderPassInternal(
        command_buffer,
        &(SDL_GPURenderPassInfo){
            .color_target_infos = color_target_infos,
            .num_color_targets = num_color_targets,
            .depth_stencil_target_info = depth_stencil_target_info == NULL ? NULL : &(SDL_GPUDepthStencilTargetInfo2){
                .texture = depth_stencil_target_info->texture,
                .clear_depth = depth_stencil_target_info->clear_depth,
                .load_op = depth_stencil_target_info->load_op,
                .store_op = depth_stencil_target_info->store_op,
                .stencil_load_op = depth_stencil_target_info->stencil_load_op,
                .stencil_store_op = depth_stencil_target_info->stencil_store_op,
                .cycle = depth_stencil_target_info->cycle,
                .clear_stencil = depth_stencil_target_info->clear_stencil,
                .mip_level = depth_stencil_target_info->mip_level,
                .layer = depth_stencil_target_info->layer
            }
        },
        createinfo);
}

SDL_GPURenderPass *SDL_BeginGPURenderPass2(
    SDL_GPUCommandBuffer *command_buffer,
    const SDL_GPURenderPassInfo *render_pass_info)
{
    return SDL_BeginGPURenderPassInternal(command_buffer, render_pass_info, NULL);
}

SDL_GPURenderPass *SDL_BeginGPURenderPass(
    SDL_GPUCommandBuffer *command_buffer,
    const SDL_GPUColorTargetInfo *color_target_infos,
    Uint32 num_color_targets,
    const SDL_GPUDepthStencilTargetInfo *depth_stencil_target_info)
{
    return SDL_BeginGPURenderPassLegacy(
        command_buffer,
        color_target_infos,
        num_color_targets,
        depth_stencil_target_info,
        NULL);
}

SDL_GPURenderPass *SDL_BeginGPURenderPassEx(
    SDL_GPUCommandBuffer *command_buffer,
    const SDL_GPURenderPassCreateInfo *createinfo)
{
    CHECK_PARAM(createinfo == NULL) {
        SDL_InvalidParamError("createinfo");
        return NULL;
    }

    return SDL_BeginGPURenderPassLegacy(
        command_buffer,
        createinfo->color_target_infos,
        createinfo->num_color_targets,
        createinfo->depth_stencil_target_info,
        createinfo);
}

void SDL_BindGPUGraphicsPipeline(
    SDL_GPURenderPass *render_pass,
    SDL_GPUGraphicsPipeline *graphics_pipeline)
{
    CHECK_PARAM(render_pass == NULL) {
        SDL_InvalidParamError("render_pass");
        return;
    }
    CHECK_PARAM(graphics_pipeline == NULL) {
        SDL_InvalidParamError("graphics_pipeline");
        return;
    }

    if (RENDERPASS_DEVICE->debug_mode) {
        CHECK_RENDERPASS

        RenderPass *pass = (RenderPass *)render_pass;
        GraphicsPipelineCommonHeader *pipelineHeader = (GraphicsPipelineCommonHeader *)graphics_pipeline;
        if (pipelineHeader->view_mask != pass->view_mask) {
            SDL_assert_release(!"Graphics pipeline view_mask does not match the active render pass view_mask!");
            return;
        }
        if (pipelineHeader->enable_foveation != pass->foveated) {
            SDL_assert_release(!"Graphics pipeline enable_foveation does not match the active render pass foveation state!");
            return;
        }
    }

    RENDERPASS_DEVICE->BindGraphicsPipeline(
        RENDERPASS_COMMAND_BUFFER,
        graphics_pipeline);

    if (RENDERPASS_DEVICE->debug_mode) {
        RENDERPASS_BOUND_PIPELINE = graphics_pipeline;
    }
}

void SDL_SetGPUViewport(
    SDL_GPURenderPass *render_pass,
    const SDL_GPUViewport *viewport)
{
    CHECK_PARAM(render_pass == NULL) {
        SDL_InvalidParamError("render_pass");
        return;
    }
    CHECK_PARAM(viewport == NULL) {
        SDL_InvalidParamError("viewport");
        return;
    }

    if (RENDERPASS_DEVICE->debug_mode) {
        CHECK_RENDERPASS

        RenderPass *pass = (RenderPass *)render_pass;
        if (((viewport->x + viewport->w) > pass->max_viewport_width) ||
            ((viewport->y + viewport->h) > pass->max_viewport_height)) {
            SDL_assert_release(!"Viewport size exceeds current render target dimensions");
            return;
        }
    }

    RENDERPASS_DEVICE->SetViewport(
        RENDERPASS_COMMAND_BUFFER,
        viewport);
}

void SDL_SetGPUViewports(
    SDL_GPURenderPass *render_pass,
    const SDL_GPUViewport *viewports,
    Uint32 num_viewports)
{
    CHECK_PARAM(render_pass == NULL) {
        SDL_InvalidParamError("render_pass");
        return;
    }
    CHECK_PARAM(viewports == NULL) {
        SDL_InvalidParamError("viewports");
        return;
    }
    CHECK_PARAM(num_viewports == 0 || num_viewports > RENDERPASS_DEVICE->max_viewports) {
        SDL_InvalidParamError("num_viewports");
        return;
    }

    if (RENDERPASS_DEVICE->debug_mode) {
        CHECK_RENDERPASS

        RenderPass *pass = (RenderPass *)render_pass;
        for (Uint32 i = 0; i < num_viewports; i += 1) {
            if (((viewports[i].x + viewports[i].w) > pass->max_viewport_width) ||
                ((viewports[i].y + viewports[i].h) > pass->max_viewport_height)) {
                SDL_assert_release(!"Viewport size exceeds current render target dimensions");
                return;
            }
        }
    }

    RENDERPASS_DEVICE->SetViewports(
        RENDERPASS_COMMAND_BUFFER,
        viewports,
        num_viewports);
}

void SDL_SetGPUScissor(
    SDL_GPURenderPass *render_pass,
    const SDL_Rect *scissor)
{
    CHECK_PARAM(render_pass == NULL) {
        SDL_InvalidParamError("render_pass");
        return;
    }
    CHECK_PARAM(scissor == NULL) {
        SDL_InvalidParamError("scissor");
        return;
    }

    if (RENDERPASS_DEVICE->debug_mode) {
        CHECK_RENDERPASS

        RenderPass *pass = (RenderPass *)render_pass;
        if (((Uint32) (scissor->x + scissor->w) > pass->max_viewport_width) ||
            ((Uint32) (scissor->y + scissor->h) > pass->max_viewport_height)) {
            SDL_assert_release(!"Scissor rectangle size exceeds current render target dimensions");
            return;
        }
    }

    RENDERPASS_DEVICE->SetScissor(
        RENDERPASS_COMMAND_BUFFER,
        scissor);
}

void SDL_SetGPUScissors(
    SDL_GPURenderPass *render_pass,
    const SDL_Rect *scissors,
    Uint32 num_scissors)
{
    CHECK_PARAM(render_pass == NULL) {
        SDL_InvalidParamError("render_pass");
        return;
    }
    CHECK_PARAM(scissors == NULL) {
        SDL_InvalidParamError("scissors");
        return;
    }
    CHECK_PARAM(num_scissors == 0 || num_scissors > RENDERPASS_DEVICE->max_viewports) {
        SDL_InvalidParamError("num_scissors");
        return;
    }

    if (RENDERPASS_DEVICE->debug_mode) {
        CHECK_RENDERPASS

        RenderPass *pass = (RenderPass *)render_pass;
        for (Uint32 i = 0; i < num_scissors; i += 1) {
            if (((Uint32)(scissors[i].x + scissors[i].w) > pass->max_viewport_width) ||
                ((Uint32)(scissors[i].y + scissors[i].h) > pass->max_viewport_height)) {
                SDL_assert_release(!"Scissor rectangle size exceeds current render target dimensions");
                return;
            }
        }
    }

    RENDERPASS_DEVICE->SetScissors(
        RENDERPASS_COMMAND_BUFFER,
        scissors,
        num_scissors);
}

void SDL_SetGPUBlendConstants(
    SDL_GPURenderPass *render_pass,
    SDL_FColor blend_constants)
{
    CHECK_PARAM(render_pass == NULL) {
        SDL_InvalidParamError("render_pass");
        return;
    }

    if (RENDERPASS_DEVICE->debug_mode) {
        CHECK_RENDERPASS
    }

    RENDERPASS_DEVICE->SetBlendConstants(
        RENDERPASS_COMMAND_BUFFER,
        blend_constants);
}

void SDL_SetGPUStencilReference(
    SDL_GPURenderPass *render_pass,
    Uint8 reference)
{
    CHECK_PARAM(render_pass == NULL) {
        SDL_InvalidParamError("render_pass");
        return;
    }

    if (RENDERPASS_DEVICE->debug_mode) {
        CHECK_RENDERPASS
    }

    RENDERPASS_DEVICE->SetStencilReference(
        RENDERPASS_COMMAND_BUFFER,
        reference);
}

void SDL_BindGPUVertexBuffers(
    SDL_GPURenderPass *render_pass,
    Uint32 first_binding,
    const SDL_GPUBufferBinding *bindings,
    Uint32 num_bindings)
{
    CHECK_PARAM(render_pass == NULL) {
        SDL_InvalidParamError("render_pass");
        return;
    }
    CHECK_PARAM(bindings == NULL && num_bindings > 0) {
        SDL_InvalidParamError("bindings");
        return;
    }
    CHECK_PARAM(first_binding + num_bindings > MAX_VERTEX_BUFFERS) {
        SDL_SetError("first_binding + num_bindings exceeds MAX_VERTEX_BUFFERS");
        return;
    }

    if (RENDERPASS_DEVICE->debug_mode) {
        CHECK_RENDERPASS

        for (Uint32 i = 0; i < num_bindings; i += 1) {
            if (bindings[i].buffer == NULL) {
                SDL_assert_release(!"Vertex buffer cannot be NULL!");
                return;
            }
        }
    }

    RENDERPASS_DEVICE->BindVertexBuffers(
        RENDERPASS_COMMAND_BUFFER,
        first_binding,
        bindings,
        num_bindings);
}

void SDL_BindGPUIndexBuffer(
    SDL_GPURenderPass *render_pass,
    const SDL_GPUBufferBinding *binding,
    SDL_GPUIndexElementSize index_element_size)
{
    CHECK_PARAM(render_pass == NULL) {
        SDL_InvalidParamError("render_pass");
        return;
    }
    CHECK_PARAM(binding == NULL) {
        SDL_InvalidParamError("binding");
        return;
    }

    if (RENDERPASS_DEVICE->debug_mode) {
        CHECK_RENDERPASS

        if (binding->buffer == NULL) {
            SDL_assert_release(!"Index buffer cannot be NULL!");
            return;
        }
    }

    RENDERPASS_DEVICE->BindIndexBuffer(
        RENDERPASS_COMMAND_BUFFER,
        binding,
        index_element_size);
}

void SDL_BindGPUVertexSamplers(
    SDL_GPURenderPass *render_pass,
    Uint32 first_slot,
    const SDL_GPUTextureSamplerBinding *texture_sampler_bindings,
    Uint32 num_bindings)
{
    CHECK_PARAM(render_pass == NULL) {
        SDL_InvalidParamError("render_pass");
        return;
    }
    CHECK_PARAM(texture_sampler_bindings == NULL && num_bindings > 0) {
        SDL_InvalidParamError("texture_sampler_bindings");
        return;
    }
    CHECK_PARAM(first_slot + num_bindings > MAX_TEXTURE_SAMPLERS_PER_STAGE) {
        SDL_SetError("first_slot + num_bindings exceeds MAX_TEXTURE_SAMPLERS_PER_STAGE");
        return;
    }

    if (RENDERPASS_DEVICE->debug_mode) {
        CHECK_RENDERPASS

        if (!((CommandBufferCommonHeader *)RENDERPASS_COMMAND_BUFFER)->ignore_render_pass_texture_validation) {
            CHECK_SAMPLER_TEXTURES
        }

        if (!SDL_GPU_CheckSamplerBindings(texture_sampler_bindings, num_bindings)) {
            return;
        }

        for (Uint32 i = 0; i < num_bindings; i += 1) {
            ((RenderPass *)render_pass)->vertex_sampler_bound[first_slot + i] = true;
        }
    }

    if (num_bindings == 0) {
        return;
    }

    RENDERPASS_DEVICE->BindVertexSamplers(
        RENDERPASS_COMMAND_BUFFER,
        first_slot,
        texture_sampler_bindings,
        num_bindings);
}

void SDL_BindGPUVertexStorageTextures(
    SDL_GPURenderPass *render_pass,
    Uint32 first_slot,
    SDL_GPUTexture *const *storage_textures,
    Uint32 num_bindings)
{
    CHECK_PARAM(render_pass == NULL) {
        SDL_InvalidParamError("render_pass");
        return;
    }
    CHECK_PARAM(storage_textures == NULL && num_bindings > 0) {
        SDL_InvalidParamError("storage_textures");
        return;
    }
    CHECK_PARAM(first_slot + num_bindings > MAX_STORAGE_TEXTURES_PER_STAGE) {
        SDL_SetError("first_slot + num_bindings exceeds MAX_STORAGE_TEXTURES_PER_STAGE");
        return;
    }

    if (RENDERPASS_DEVICE->debug_mode) {
        CHECK_RENDERPASS
        CHECK_STORAGE_TEXTURES

        if (!SDL_GPU_CheckStorageTextures(storage_textures, num_bindings)) {
            return;
        }

        for (Uint32 i = 0; i < num_bindings; i += 1) {
            ((RenderPass *)render_pass)->vertex_storage_texture_bound[first_slot + i] = true;
        }
    }

    RENDERPASS_DEVICE->BindVertexStorageTextures(
        RENDERPASS_COMMAND_BUFFER,
        first_slot,
        storage_textures,
        num_bindings);
}

void SDL_BindGPUVertexStorageBuffers(
    SDL_GPURenderPass *render_pass,
    Uint32 first_slot,
    SDL_GPUBuffer *const *storage_buffers,
    Uint32 num_bindings)
{
    CHECK_PARAM(render_pass == NULL) {
        SDL_InvalidParamError("render_pass");
        return;
    }
    CHECK_PARAM(storage_buffers == NULL && num_bindings > 0) {
        SDL_InvalidParamError("storage_buffers");
        return;
    }
    CHECK_PARAM(first_slot + num_bindings > MAX_STORAGE_BUFFERS_PER_STAGE) {
        SDL_SetError("first_slot + num_bindings exceeds MAX_STORAGE_BUFFERS_PER_STAGE");
        return;
    }

    if (RENDERPASS_DEVICE->debug_mode) {
        CHECK_RENDERPASS

        if (!SDL_GPU_CheckStorageBuffers(storage_buffers, num_bindings)) {
            return;
        }

        for (Uint32 i = 0; i < num_bindings; i += 1) {
            ((RenderPass *)render_pass)->vertex_storage_buffer_bound[first_slot + i] = true;
        }
    }

    RENDERPASS_DEVICE->BindVertexStorageBuffers(
        RENDERPASS_COMMAND_BUFFER,
        first_slot,
        storage_buffers,
        num_bindings);
}

void SDL_BindGPUFragmentSamplers(
    SDL_GPURenderPass *render_pass,
    Uint32 first_slot,
    const SDL_GPUTextureSamplerBinding *texture_sampler_bindings,
    Uint32 num_bindings)
{
    CHECK_PARAM(render_pass == NULL) {
        SDL_InvalidParamError("render_pass");
        return;
    }
    CHECK_PARAM(texture_sampler_bindings == NULL && num_bindings > 0) {
        SDL_InvalidParamError("texture_sampler_bindings");
        return;
    }
    CHECK_PARAM(first_slot + num_bindings > MAX_TEXTURE_SAMPLERS_PER_STAGE) {
        SDL_SetError("first_slot + num_bindings exceeds MAX_TEXTURE_SAMPLERS_PER_STAGE");
        return;
    }

    if (RENDERPASS_DEVICE->debug_mode) {
        CHECK_RENDERPASS

        if (!((CommandBufferCommonHeader *)RENDERPASS_COMMAND_BUFFER)->ignore_render_pass_texture_validation) {
            CHECK_SAMPLER_TEXTURES
        }

        if (!SDL_GPU_CheckSamplerBindings(texture_sampler_bindings, num_bindings)) {
            return;
        }

        for (Uint32 i = 0; i < num_bindings; i += 1) {
            ((RenderPass *)render_pass)->fragment_sampler_bound[first_slot + i] = true;
        }
    }

    if (num_bindings == 0) {
        return;
    }

    RENDERPASS_DEVICE->BindFragmentSamplers(
        RENDERPASS_COMMAND_BUFFER,
        first_slot,
        texture_sampler_bindings,
        num_bindings);
}

void SDL_BindGPUFragmentStorageTextures(
    SDL_GPURenderPass *render_pass,
    Uint32 first_slot,
    SDL_GPUTexture *const *storage_textures,
    Uint32 num_bindings)
{
    CHECK_PARAM(render_pass == NULL) {
        SDL_InvalidParamError("render_pass");
        return;
    }
    CHECK_PARAM(storage_textures == NULL && num_bindings > 0) {
        SDL_InvalidParamError("storage_textures");
        return;
    }
    CHECK_PARAM(first_slot + num_bindings > MAX_STORAGE_TEXTURES_PER_STAGE) {
        SDL_SetError("first_slot + num_bindings exceeds MAX_STORAGE_TEXTURES_PER_STAGE");
        return;
    }

    if (RENDERPASS_DEVICE->debug_mode) {
        CHECK_RENDERPASS
        CHECK_STORAGE_TEXTURES

        if (!SDL_GPU_CheckStorageTextures(storage_textures, num_bindings)) {
            return;
        }

        for (Uint32 i = 0; i < num_bindings; i += 1) {
            ((RenderPass *)render_pass)->fragment_storage_texture_bound[first_slot + i] = true;
        }
    }

    RENDERPASS_DEVICE->BindFragmentStorageTextures(
        RENDERPASS_COMMAND_BUFFER,
        first_slot,
        storage_textures,
        num_bindings);
}

void SDL_BindGPUFragmentStorageBuffers(
    SDL_GPURenderPass *render_pass,
    Uint32 first_slot,
    SDL_GPUBuffer *const *storage_buffers,
    Uint32 num_bindings)
{
    CHECK_PARAM(render_pass == NULL) {
        SDL_InvalidParamError("render_pass");
        return;
    }
    CHECK_PARAM(storage_buffers == NULL && num_bindings > 0) {
        SDL_InvalidParamError("storage_buffers");
        return;
    }
    CHECK_PARAM(first_slot + num_bindings > MAX_STORAGE_BUFFERS_PER_STAGE) {
        SDL_SetError("first_slot + num_bindings exceeds MAX_STORAGE_BUFFERS_PER_STAGE");
        return;
    }

    if (RENDERPASS_DEVICE->debug_mode) {
        CHECK_RENDERPASS

        if (!SDL_GPU_CheckStorageBuffers(storage_buffers, num_bindings)) {
            return;
        }

        for (Uint32 i = 0; i < num_bindings; i += 1) {
            ((RenderPass *)render_pass)->fragment_storage_buffer_bound[first_slot + i] = true;
        }
    }

    RENDERPASS_DEVICE->BindFragmentStorageBuffers(
        RENDERPASS_COMMAND_BUFFER,
        first_slot,
        storage_buffers,
        num_bindings);
}

void SDL_DrawGPUIndexedPrimitives(
    SDL_GPURenderPass *render_pass,
    Uint32 num_indices,
    Uint32 num_instances,
    Uint32 first_index,
    Sint32 vertex_offset,
    Uint32 first_instance)
{
    CHECK_PARAM(render_pass == NULL) {
        SDL_InvalidParamError("render_pass");
        return;
    }

    if (RENDERPASS_DEVICE->debug_mode) {
        CHECK_RENDERPASS
        CHECK_GRAPHICS_PIPELINE_BOUND
        if (!SDL_GPU_CheckGraphicsBindings(render_pass)) {
            return;
        }
    }

    RENDERPASS_DEVICE->DrawIndexedPrimitives(
        RENDERPASS_COMMAND_BUFFER,
        num_indices,
        num_instances,
        first_index,
        vertex_offset,
        first_instance);
}

void SDL_DrawGPUPrimitives(
    SDL_GPURenderPass *render_pass,
    Uint32 num_vertices,
    Uint32 num_instances,
    Uint32 first_vertex,
    Uint32 first_instance)
{
    CHECK_PARAM(render_pass == NULL) {
        SDL_InvalidParamError("render_pass");
        return;
    }

    if (RENDERPASS_DEVICE->debug_mode) {
        CHECK_RENDERPASS
        CHECK_GRAPHICS_PIPELINE_BOUND
        if (!SDL_GPU_CheckGraphicsBindings(render_pass)) {
            return;
        }
    }

    RENDERPASS_DEVICE->DrawPrimitives(
        RENDERPASS_COMMAND_BUFFER,
        num_vertices,
        num_instances,
        first_vertex,
        first_instance);
}

void SDL_DrawGPUPrimitivesIndirect(
    SDL_GPURenderPass *render_pass,
    SDL_GPUBuffer *buffer,
    Uint32 offset,
    Uint32 draw_count)
{
    CHECK_PARAM(render_pass == NULL) {
        SDL_InvalidParamError("render_pass");
        return;
    }
    CHECK_PARAM(buffer == NULL) {
        SDL_InvalidParamError("buffer");
        return;
    }

    if (RENDERPASS_DEVICE->debug_mode) {
        CHECK_RENDERPASS
        CHECK_GRAPHICS_PIPELINE_BOUND
        if (!SDL_GPU_CheckGraphicsBindings(render_pass)) {
            return;
        }
    }

    RENDERPASS_DEVICE->DrawPrimitivesIndirect(
        RENDERPASS_COMMAND_BUFFER,
        buffer,
        offset,
        draw_count);
}

void SDL_DrawGPUIndexedPrimitivesIndirect(
    SDL_GPURenderPass *render_pass,
    SDL_GPUBuffer *buffer,
    Uint32 offset,
    Uint32 draw_count)
{
    CHECK_PARAM(render_pass == NULL) {
        SDL_InvalidParamError("render_pass");
        return;
    }
    CHECK_PARAM(buffer == NULL) {
        SDL_InvalidParamError("buffer");
        return;
    }

    if (RENDERPASS_DEVICE->debug_mode) {
        CHECK_RENDERPASS
        CHECK_GRAPHICS_PIPELINE_BOUND
        if (!SDL_GPU_CheckGraphicsBindings(render_pass)) {
            return;
        }
    }

    RENDERPASS_DEVICE->DrawIndexedPrimitivesIndirect(
        RENDERPASS_COMMAND_BUFFER,
        buffer,
        offset,
        draw_count);
}

void SDL_DrawGPUPrimitivesIndirectCount(
    SDL_GPURenderPass *render_pass,
    SDL_GPUBuffer *buffer,
    Uint32 offset,
    SDL_GPUBuffer *count_buffer,
    Uint32 count_offset,
    Uint32 max_draw_count)
{
    CHECK_PARAM(render_pass == NULL) {
        SDL_InvalidParamError("render_pass");
        return;
    }
    CHECK_PARAM(buffer == NULL) {
        SDL_InvalidParamError("buffer");
        return;
    }
    CHECK_PARAM(count_buffer == NULL) {
        SDL_InvalidParamError("count_buffer");
        return;
    }

    if (RENDERPASS_DEVICE->debug_mode) {
        CHECK_RENDERPASS
        CHECK_GRAPHICS_PIPELINE_BOUND
        if (!SDL_GPU_CheckGraphicsBindings(render_pass)) {
            return;
        }
        if (!RENDERPASS_DEVICE->supports_draw_indirect_count) {
            SDL_assert_release(!"Indirect draw count is not supported by this GPU device!");
            return;
        }
        if ((offset % 4) != 0) {
            SDL_assert_release(!"Indirect draw buffer offset must be a multiple of 4!");
            return;
        }
        if ((count_offset % 4) != 0) {
            SDL_assert_release(!"Indirect draw count buffer offset must be a multiple of 4!");
            return;
        }
    }

    if (!RENDERPASS_DEVICE->supports_draw_indirect_count || max_draw_count == 0) {
        return;
    }

    RENDERPASS_DEVICE->DrawPrimitivesIndirectCount(
        RENDERPASS_COMMAND_BUFFER,
        buffer,
        offset,
        count_buffer,
        count_offset,
        max_draw_count);
}

void SDL_DrawGPUIndexedPrimitivesIndirectCount(
    SDL_GPURenderPass *render_pass,
    SDL_GPUBuffer *buffer,
    Uint32 offset,
    SDL_GPUBuffer *count_buffer,
    Uint32 count_offset,
    Uint32 max_draw_count)
{
    CHECK_PARAM(render_pass == NULL) {
        SDL_InvalidParamError("render_pass");
        return;
    }
    CHECK_PARAM(buffer == NULL) {
        SDL_InvalidParamError("buffer");
        return;
    }
    CHECK_PARAM(count_buffer == NULL) {
        SDL_InvalidParamError("count_buffer");
        return;
    }

    if (RENDERPASS_DEVICE->debug_mode) {
        CHECK_RENDERPASS
        CHECK_GRAPHICS_PIPELINE_BOUND
        if (!SDL_GPU_CheckGraphicsBindings(render_pass)) {
            return;
        }
        if (!RENDERPASS_DEVICE->supports_draw_indirect_count) {
            SDL_assert_release(!"Indirect draw count is not supported by this GPU device!");
            return;
        }
        if ((offset % 4) != 0) {
            SDL_assert_release(!"Indirect draw buffer offset must be a multiple of 4!");
            return;
        }
        if ((count_offset % 4) != 0) {
            SDL_assert_release(!"Indirect draw count buffer offset must be a multiple of 4!");
            return;
        }
    }

    if (!RENDERPASS_DEVICE->supports_draw_indirect_count || max_draw_count == 0) {
        return;
    }

    RENDERPASS_DEVICE->DrawIndexedPrimitivesIndirectCount(
        RENDERPASS_COMMAND_BUFFER,
        buffer,
        offset,
        count_buffer,
        count_offset,
        max_draw_count);
}

void SDL_BeginGPUOcclusionQuery(
    SDL_GPURenderPass *render_pass,
    SDL_GPUOcclusionQueryType type,
    Uint32 offset)
{
    CHECK_PARAM(render_pass == NULL) {
        SDL_InvalidParamError("render_pass");
        return;
    }

    if (RENDERPASS_DEVICE->debug_mode) {
        CHECK_RENDERPASS
    }

    RenderPass *pass = (RenderPass *)render_pass;
    if (!pass->occlusion_buffer_size) {
        SDL_SetError("Render pass has no occlusion buffer");
        return;
    }
    if (type != SDL_GPU_OCCLUSION_QUERY_BINARY && type != SDL_GPU_OCCLUSION_QUERY_PRECISE) {
        SDL_InvalidParamError("type");
        return;
    }
    if (offset % sizeof(Uint64) || offset > pass->occlusion_buffer_size - sizeof(Uint64) ||
        (RENDERPASS_DEVICE->max_occlusion_query_offset && offset > RENDERPASS_DEVICE->max_occlusion_query_offset)) {
        SDL_InvalidParamError("offset");
        return;
    }
    if (pass->active_occlusion_offset != SDL_MAX_UINT32) {
        SDL_SetError("An occlusion query is already active");
        return;
    }
    if (pass->occlusion_query_count >= MAX_OCCLUSION_QUERIES_PER_PASS) {
        SDL_SetError("Too many occlusion queries in one render pass");
        return;
    }
    pass->active_occlusion_offset = offset;
    pass->occlusion_query_count += 1;

    RENDERPASS_DEVICE->BeginOcclusionQuery(
        RENDERPASS_COMMAND_BUFFER,
        type,
        offset);
}

void SDL_EndGPUOcclusionQuery(
    SDL_GPURenderPass *render_pass,
    Uint32 offset)
{
    CHECK_PARAM(render_pass == NULL) {
        SDL_InvalidParamError("render_pass");
        return;
    }

    if (RENDERPASS_DEVICE->debug_mode) {
        CHECK_RENDERPASS
    }

    RenderPass *pass = (RenderPass *)render_pass;
    if (pass->active_occlusion_offset == SDL_MAX_UINT32 || pass->active_occlusion_offset != offset) {
        SDL_SetError("Occlusion query offset does not match an active query");
        return;
    }
    pass->active_occlusion_offset = SDL_MAX_UINT32;

    RENDERPASS_DEVICE->EndOcclusionQuery(
        RENDERPASS_COMMAND_BUFFER,
        offset);
}

void SDL_EndGPURenderPass(
    SDL_GPURenderPass *render_pass)
{
    CHECK_PARAM(render_pass == NULL) {
        SDL_InvalidParamError("render_pass");
        return;
    }

    CommandBufferCommonHeader *commandBufferCommonHeader;
    commandBufferCommonHeader = (CommandBufferCommonHeader *)RENDERPASS_COMMAND_BUFFER;

    if (RENDERPASS_DEVICE->debug_mode) {
        CHECK_RENDERPASS
    }

    if (commandBufferCommonHeader->render_pass.active_occlusion_offset != SDL_MAX_UINT32) {
        SDL_SetError("Cannot end a render pass with an active occlusion query");
        return;
    }
    commandBufferCommonHeader->render_pass.occlusion_buffer_size = 0;

    RENDERPASS_DEVICE->EndRenderPass(
        RENDERPASS_COMMAND_BUFFER);

    if (RENDERPASS_DEVICE->debug_mode) {
        commandBufferCommonHeader->render_pass.in_progress = false;
        commandBufferCommonHeader->render_pass.view_mask = 0;
        for (Uint32 i = 0; i < MAX_COLOR_TARGET_BINDINGS; i += 1)
        {
            commandBufferCommonHeader->render_pass.color_targets[i] = NULL;
        }
        commandBufferCommonHeader->render_pass.num_color_targets = 0;
        commandBufferCommonHeader->render_pass.depth_stencil_target = NULL;
        commandBufferCommonHeader->render_pass.graphics_pipeline = NULL;
        SDL_zeroa(commandBufferCommonHeader->render_pass.vertex_sampler_bound);
        SDL_zeroa(commandBufferCommonHeader->render_pass.vertex_storage_texture_bound);
        SDL_zeroa(commandBufferCommonHeader->render_pass.vertex_storage_buffer_bound);
        SDL_zeroa(commandBufferCommonHeader->render_pass.fragment_sampler_bound);
        SDL_zeroa(commandBufferCommonHeader->render_pass.fragment_storage_texture_bound);
        SDL_zeroa(commandBufferCommonHeader->render_pass.fragment_storage_buffer_bound);
    }
}

// Compute Pass

SDL_GPUComputePass *SDL_BeginGPUComputePass(
    SDL_GPUCommandBuffer *command_buffer,
    const SDL_GPUStorageTextureReadWriteBinding *storage_texture_bindings,
    Uint32 num_storage_texture_bindings,
    const SDL_GPUStorageBufferReadWriteBinding *storage_buffer_bindings,
    Uint32 num_storage_buffer_bindings)
{
    return SDL_BeginGPUComputePass2(
        command_buffer,
        &(SDL_GPUComputePassInfo){
            .readwrite_storage_texture_bindings = storage_texture_bindings,
            .num_readwrite_storage_texture_bindings = num_storage_texture_bindings,
            .readwrite_storage_buffer_bindings = storage_buffer_bindings,
            .num_readwrite_storage_buffer_bindings = num_storage_buffer_bindings
        });
}

SDL_GPUComputePass *SDL_BeginGPUComputePass2(
    SDL_GPUCommandBuffer *command_buffer,
    const SDL_GPUComputePassInfo *compute_pass_info)
{
    CommandBufferCommonHeader *commandBufferHeader;

    CHECK_PARAM(command_buffer == NULL) {
        SDL_InvalidParamError("command_buffer");
        return NULL;
    }
    CHECK_PARAM(compute_pass_info == NULL) {
        SDL_InvalidParamError("compute_pass_info");
        return NULL;
    }
    CHECK_PARAM(compute_pass_info->readwrite_storage_texture_bindings == NULL && compute_pass_info->num_readwrite_storage_texture_bindings > 0) {
        SDL_InvalidParamError("storage_texture_bindings");
        return NULL;
    }
    CHECK_PARAM(compute_pass_info->readwrite_storage_buffer_bindings == NULL && compute_pass_info->num_readwrite_storage_buffer_bindings > 0) {
        SDL_InvalidParamError("storage_buffer_bindings");
        return NULL;
    }
    CHECK_PARAM(compute_pass_info->num_readwrite_storage_texture_bindings > MAX_STORAGE_WRITE_TEXTURES) {
        SDL_InvalidParamError("num_storage_texture_bindings");
        return NULL;
    }
    CHECK_PARAM(compute_pass_info->num_readwrite_storage_buffer_bindings > MAX_STORAGE_WRITE_BUFFERS) {
        SDL_InvalidParamError("num_storage_buffer_bindings");
        return NULL;
    }
    if (!SDL_GPU_CheckTimestampInfo(compute_pass_info->timestamp_info)) {
        return NULL;
    }
    for (Uint32 i = 0; i < compute_pass_info->num_readwrite_storage_texture_bindings; ++i) {
        if (!SDL_GPU_CheckStorageTextureBinding(&compute_pass_info->readwrite_storage_texture_bindings[i], true)) {
            return NULL;
        }
    }

    if (COMMAND_BUFFER_DEVICE->debug_mode) {
        CHECK_COMMAND_BUFFER_RETURN_NULL
        CHECK_ANY_PASS_IN_PROGRESS("Cannot begin compute pass during another pass!", NULL);

        for (Uint32 i = 0; i < compute_pass_info->num_readwrite_storage_buffer_bindings; i += 1) {
            if (compute_pass_info->readwrite_storage_buffer_bindings[i].buffer == NULL) {
                SDL_assert_release(!"Storage buffer cannot be NULL!");
                return NULL;
            }
            if (((BufferCommonHeader *)compute_pass_info->readwrite_storage_buffer_bindings[i].buffer)->persistent_mapped) {
                SDL_assert_release(!"Cannot bind a persistently mapped buffer as a compute read-write storage buffer!");
                return NULL;
            }
        }
    }
    for (Uint32 i = 0; i < compute_pass_info->num_readwrite_storage_buffer_bindings; i += 1) {
        if (compute_pass_info->readwrite_storage_buffer_bindings[i].buffer != NULL &&
            ((BufferCommonHeader *)compute_pass_info->readwrite_storage_buffer_bindings[i].buffer)->persistent_mapped) {
            SDL_SetError("Cannot bind a persistently mapped buffer as a compute read-write storage buffer");
            return NULL;
        }
    }

    COMMAND_BUFFER_DEVICE->BeginComputePass(
        command_buffer,
        compute_pass_info);

    commandBufferHeader = (CommandBufferCommonHeader *)command_buffer;

    if (COMMAND_BUFFER_DEVICE->debug_mode) {
        commandBufferHeader->compute_pass.in_progress = true;

        for (Uint32 i = 0; i < compute_pass_info->num_readwrite_storage_texture_bindings; i += 1) {
            commandBufferHeader->compute_pass.read_write_storage_texture_bound[i] = true;
        }

        for (Uint32 i = 0; i < compute_pass_info->num_readwrite_storage_buffer_bindings; i += 1) {
            commandBufferHeader->compute_pass.read_write_storage_buffer_bound[i] = true;
        }
    }

    return (SDL_GPUComputePass *)&(commandBufferHeader->compute_pass);
}

void SDL_BindGPUComputePipeline(
    SDL_GPUComputePass *compute_pass,
    SDL_GPUComputePipeline *compute_pipeline)
{
    CHECK_PARAM(compute_pass == NULL) {
        SDL_InvalidParamError("compute_pass");
        return;
    }
    CHECK_PARAM(compute_pipeline == NULL) {
        SDL_InvalidParamError("compute_pipeline");
        return;
    }

    if (COMPUTEPASS_DEVICE->debug_mode) {
        CHECK_COMPUTEPASS
    }

    COMPUTEPASS_DEVICE->BindComputePipeline(
        COMPUTEPASS_COMMAND_BUFFER,
        compute_pipeline);

    if (COMPUTEPASS_DEVICE->debug_mode) {
        COMPUTEPASS_BOUND_PIPELINE = compute_pipeline;
    }
}

void SDL_BindGPUComputeSamplers(
    SDL_GPUComputePass *compute_pass,
    Uint32 first_slot,
    const SDL_GPUTextureSamplerBinding *texture_sampler_bindings,
    Uint32 num_bindings)
{
    CHECK_PARAM(compute_pass == NULL) {
        SDL_InvalidParamError("compute_pass");
        return;
    }
    CHECK_PARAM(texture_sampler_bindings == NULL && num_bindings > 0) {
        SDL_InvalidParamError("texture_sampler_bindings");
        return;
    }
    CHECK_PARAM(first_slot + num_bindings > MAX_TEXTURE_SAMPLERS_PER_STAGE) {
        SDL_SetError("first_slot + num_bindings exceeds MAX_TEXTURE_SAMPLERS_PER_STAGE");
        return;
    }

    if (COMPUTEPASS_DEVICE->debug_mode) {
        CHECK_COMPUTEPASS

        if (!SDL_GPU_CheckSamplerBindings(texture_sampler_bindings, num_bindings)) {
            return;
        }

        for (Uint32 i = 0; i < num_bindings; i += 1) {
            ((ComputePass *)compute_pass)->sampler_bound[first_slot + i] = true;
        }
    }

    COMPUTEPASS_DEVICE->BindComputeSamplers(
        COMPUTEPASS_COMMAND_BUFFER,
        first_slot,
        texture_sampler_bindings,
        num_bindings);
}

void SDL_BindGPUComputeStorageTextures(
    SDL_GPUComputePass *compute_pass,
    Uint32 first_slot,
    SDL_GPUTexture *const *storage_textures,
    Uint32 num_bindings)
{
    CHECK_PARAM(compute_pass == NULL) {
        SDL_InvalidParamError("compute_pass");
        return;
    }
    CHECK_PARAM(storage_textures == NULL && num_bindings > 0) {
        SDL_InvalidParamError("storage_textures");
        return;
    }
    CHECK_PARAM(first_slot + num_bindings > MAX_STORAGE_TEXTURES_PER_STAGE) {
        SDL_SetError("first_slot + num_bindings exceeds MAX_STORAGE_TEXTURES_PER_STAGE");
        return;
    }

    if (COMPUTEPASS_DEVICE->debug_mode) {
        CHECK_COMPUTEPASS

        if (!SDL_GPU_CheckStorageTextures(storage_textures, num_bindings)) {
            return;
        }

        for (Uint32 i = 0; i < num_bindings; i += 1) {
            ((ComputePass *)compute_pass)->read_only_storage_texture_bound[first_slot + i] = true;
        }
    }

    COMPUTEPASS_DEVICE->BindComputeStorageTextures(
        COMPUTEPASS_COMMAND_BUFFER,
        first_slot,
        storage_textures,
        num_bindings);
}

void SDL_BindGPUComputeStorageBuffers(
    SDL_GPUComputePass *compute_pass,
    Uint32 first_slot,
    SDL_GPUBuffer *const *storage_buffers,
    Uint32 num_bindings)
{
    CHECK_PARAM(compute_pass == NULL) {
        SDL_InvalidParamError("compute_pass");
        return;
    }
    CHECK_PARAM(storage_buffers == NULL && num_bindings > 0) {
        SDL_InvalidParamError("storage_buffers");
        return;
    }
    CHECK_PARAM(first_slot + num_bindings > MAX_STORAGE_BUFFERS_PER_STAGE) {
        SDL_SetError("first_slot + num_bindings exceeds MAX_STORAGE_BUFFERS_PER_STAGE");
        return;
    }

    if (COMPUTEPASS_DEVICE->debug_mode) {
        CHECK_COMPUTEPASS

        if (!SDL_GPU_CheckStorageBuffers(storage_buffers, num_bindings)) {
            return;
        }

        for (Uint32 i = 0; i < num_bindings; i += 1) {
            ((ComputePass *)compute_pass)->read_only_storage_buffer_bound[first_slot + i] = true;
        }
    }

    COMPUTEPASS_DEVICE->BindComputeStorageBuffers(
        COMPUTEPASS_COMMAND_BUFFER,
        first_slot,
        storage_buffers,
        num_bindings);
}

void SDL_DispatchGPUCompute(
    SDL_GPUComputePass *compute_pass,
    Uint32 groupcount_x,
    Uint32 groupcount_y,
    Uint32 groupcount_z)
{
    CHECK_PARAM(compute_pass == NULL) {
        SDL_InvalidParamError("compute_pass");
        return;
    }

    if (COMPUTEPASS_DEVICE->debug_mode) {
        CHECK_COMPUTEPASS
        CHECK_COMPUTE_PIPELINE_BOUND
        if (!SDL_GPU_CheckComputeBindings(compute_pass)) {
            return;
        }
    }

    COMPUTEPASS_DEVICE->DispatchCompute(
        COMPUTEPASS_COMMAND_BUFFER,
        groupcount_x,
        groupcount_y,
        groupcount_z);
}

void SDL_DispatchGPUComputeIndirect(
    SDL_GPUComputePass *compute_pass,
    SDL_GPUBuffer *buffer,
    Uint32 offset)
{
    CHECK_PARAM(compute_pass == NULL) {
        SDL_InvalidParamError("compute_pass");
        return;
    }

    if (COMPUTEPASS_DEVICE->debug_mode) {
        CHECK_COMPUTEPASS
        CHECK_COMPUTE_PIPELINE_BOUND
        if (!SDL_GPU_CheckComputeBindings(compute_pass)) {
            return;
        }
    }

    COMPUTEPASS_DEVICE->DispatchComputeIndirect(
        COMPUTEPASS_COMMAND_BUFFER,
        buffer,
        offset);
}

void SDL_EndGPUComputePass(
    SDL_GPUComputePass *compute_pass)
{
    CommandBufferCommonHeader *commandBufferCommonHeader;

    CHECK_PARAM(compute_pass == NULL) {
        SDL_InvalidParamError("compute_pass");
        return;
    }

    if (COMPUTEPASS_DEVICE->debug_mode) {
        CHECK_COMPUTEPASS
    }

    COMPUTEPASS_DEVICE->EndComputePass(
        COMPUTEPASS_COMMAND_BUFFER);

    if (COMPUTEPASS_DEVICE->debug_mode) {
        commandBufferCommonHeader = (CommandBufferCommonHeader *)COMPUTEPASS_COMMAND_BUFFER;
        commandBufferCommonHeader->compute_pass.in_progress = false;
        commandBufferCommonHeader->compute_pass.compute_pipeline = NULL;
        SDL_zeroa(commandBufferCommonHeader->compute_pass.sampler_bound);
        SDL_zeroa(commandBufferCommonHeader->compute_pass.read_only_storage_texture_bound);
        SDL_zeroa(commandBufferCommonHeader->compute_pass.read_only_storage_buffer_bound);
        SDL_zeroa(commandBufferCommonHeader->compute_pass.read_write_storage_texture_bound);
        SDL_zeroa(commandBufferCommonHeader->compute_pass.read_write_storage_buffer_bound);
        SDL_zeroa(commandBufferCommonHeader->compute_pass.acceleration_structure_bound);
    }
}

// TransferBuffer Data

void *SDL_MapGPUTransferBuffer(
    SDL_GPUDevice *device,
    SDL_GPUTransferBuffer *transfer_buffer,
    bool cycle)
{
    CHECK_DEVICE_MAGIC(device, NULL);

    CHECK_PARAM(transfer_buffer == NULL) {
        SDL_InvalidParamError("transfer_buffer");
        return NULL;
    }

    return device->MapTransferBuffer(
        device->driverData,
        transfer_buffer,
        cycle);
}

void SDL_UnmapGPUTransferBuffer(
    SDL_GPUDevice *device,
    SDL_GPUTransferBuffer *transfer_buffer)
{
    CHECK_DEVICE_MAGIC(device, );

    CHECK_PARAM(transfer_buffer == NULL) {
        SDL_InvalidParamError("transfer_buffer");
        return;
    }

    device->UnmapTransferBuffer(
        device->driverData,
        transfer_buffer);
}

// Copy Pass

SDL_GPUCopyPass *SDL_BeginGPUCopyPass(
    SDL_GPUCommandBuffer *command_buffer)
{
    SDL_GPUCopyPassInfo copy_pass_info = { 0 };
    return SDL_BeginGPUCopyPass2(
        command_buffer,
        &copy_pass_info);
}

SDL_GPUCopyPass *SDL_BeginGPUCopyPass2(
    SDL_GPUCommandBuffer *command_buffer,
    const SDL_GPUCopyPassInfo *copy_pass_info)
{
    CommandBufferCommonHeader *commandBufferHeader;

    CHECK_PARAM(command_buffer == NULL) {
        SDL_InvalidParamError("command_buffer");
        return NULL;
    }
    CHECK_PARAM(copy_pass_info == NULL) {
        SDL_InvalidParamError("copy_pass_info");
        return NULL;
    }
    if (!SDL_GPU_CheckTimestampInfo(copy_pass_info->timestamp_info)) {
        return NULL;
    }

    if (COMMAND_BUFFER_DEVICE->debug_mode) {
        CHECK_COMMAND_BUFFER_RETURN_NULL
        CHECK_ANY_PASS_IN_PROGRESS("Cannot begin copy pass during another pass!", NULL);
    }

    COMMAND_BUFFER_DEVICE->BeginCopyPass(
        command_buffer,
        copy_pass_info);

    commandBufferHeader = (CommandBufferCommonHeader *)command_buffer;

    if (COMMAND_BUFFER_DEVICE->debug_mode) {
        commandBufferHeader->copy_pass.in_progress = true;
    }

    return (SDL_GPUCopyPass *)&(commandBufferHeader->copy_pass);
}

void SDL_UploadToGPUTexture(
    SDL_GPUCopyPass *copy_pass,
    const SDL_GPUTextureTransferInfo *source,
    const SDL_GPUTextureRegion *destination,
    bool cycle)
{
    CHECK_PARAM(copy_pass == NULL) {
        SDL_InvalidParamError("copy_pass");
        return;
    }
    CHECK_PARAM(source == NULL) {
        SDL_InvalidParamError("source");
        return;
    }
    CHECK_PARAM(destination == NULL) {
        SDL_InvalidParamError("destination");
        return;
    }

    if (COPYPASS_DEVICE->debug_mode) {
        CHECK_COPYPASS
        if (source->transfer_buffer == NULL) {
            SDL_assert_release(!"Source transfer buffer cannot be NULL!");
            return;
        }
        if (destination->texture == NULL) {
            SDL_assert_release(!"Destination texture cannot be NULL!");
            return;
        }
        if (((TextureCommonHeader *)destination->texture)->info.usage & SDL_GPU_TEXTUREUSAGE_TRANSIENT) {
            SDL_assert_release(!"Cannot upload to a transient texture!");
            return;
        }
        if (((TextureCommonHeader *)destination->texture)->info.usage & SDL_GPU_TEXTUREUSAGE_SUBSAMPLED) {
            SDL_assert_release(!"Cannot upload to a subsampled texture!");
            return;
        }
    }
    if (destination->texture != NULL &&
        (((TextureCommonHeader *)destination->texture)->info.usage & SDL_GPU_TEXTUREUSAGE_SUBSAMPLED)) {
        SDL_SetError("Cannot upload to a subsampled texture");
        return;
    }

    COPYPASS_DEVICE->UploadToTexture(
        COPYPASS_COMMAND_BUFFER,
        source,
        destination,
        cycle);
}

void SDL_UploadToGPUBuffer(
    SDL_GPUCopyPass *copy_pass,
    const SDL_GPUTransferBufferLocation *source,
    const SDL_GPUBufferRegion *destination,
    bool cycle)
{
    CHECK_PARAM(copy_pass == NULL) {
        SDL_InvalidParamError("copy_pass");
        return;
    }
    CHECK_PARAM(source == NULL) {
        SDL_InvalidParamError("source");
        return;
    }
    CHECK_PARAM(destination == NULL) {
        SDL_InvalidParamError("destination");
        return;
    }

    if (COPYPASS_DEVICE->debug_mode) {
        CHECK_COPYPASS
        if (source->transfer_buffer == NULL) {
            SDL_assert_release(!"Source transfer buffer cannot be NULL!");
            return;
        }
        if (destination->buffer == NULL) {
            SDL_assert_release(!"Destination buffer cannot be NULL!");
            return;
        }
        if (((BufferCommonHeader *)destination->buffer)->persistent_mapped) {
            SDL_assert_release(!"Cannot upload into a persistently mapped buffer!");
            return;
        }
    }
    if (destination->buffer != NULL &&
        ((BufferCommonHeader *)destination->buffer)->persistent_mapped) {
        SDL_SetError("Cannot upload into a persistently mapped buffer");
        return;
    }

    COPYPASS_DEVICE->UploadToBuffer(
        COPYPASS_COMMAND_BUFFER,
        source,
        destination,
        cycle);
}

void SDL_CopyGPUTextureToTexture(
    SDL_GPUCopyPass *copy_pass,
    const SDL_GPUTextureLocation *source,
    const SDL_GPUTextureLocation *destination,
    Uint32 w,
    Uint32 h,
    Uint32 d,
    bool cycle)
{
    CHECK_PARAM(copy_pass == NULL) {
        SDL_InvalidParamError("copy_pass");
        return;
    }
    CHECK_PARAM(source == NULL) {
        SDL_InvalidParamError("source");
        return;
    }
    CHECK_PARAM(destination == NULL) {
        SDL_InvalidParamError("destination");
        return;
    }

    if (COPYPASS_DEVICE->debug_mode) {
        CHECK_COPYPASS
        if (source->texture == NULL) {
            SDL_assert_release(!"Source texture cannot be NULL!");
            return;
        }
        if (destination->texture == NULL) {
            SDL_assert_release(!"Destination texture cannot be NULL!");
            return;
        }

        TextureCommonHeader *srcHeader = (TextureCommonHeader *)source->texture;
        TextureCommonHeader *dstHeader = (TextureCommonHeader *)destination->texture;
        if ((srcHeader->info.usage & SDL_GPU_TEXTUREUSAGE_TRANSIENT) ||
            (dstHeader->info.usage & SDL_GPU_TEXTUREUSAGE_TRANSIENT)) {
            SDL_assert_release(!"Cannot copy to or from a transient texture!");
            return;
        }
        if ((srcHeader->info.usage & SDL_GPU_TEXTUREUSAGE_SUBSAMPLED) ||
            (dstHeader->info.usage & SDL_GPU_TEXTUREUSAGE_SUBSAMPLED)) {
            SDL_assert_release(!"Cannot copy to or from a subsampled texture!");
            return;
        }
        if (srcHeader->info.format != dstHeader->info.format) {
            SDL_assert_release(!"Source and destination textures must have the same format!");
            return;
        }
    }
    if ((source->texture != NULL && (((TextureCommonHeader *)source->texture)->info.usage & SDL_GPU_TEXTUREUSAGE_SUBSAMPLED)) ||
        (destination->texture != NULL && (((TextureCommonHeader *)destination->texture)->info.usage & SDL_GPU_TEXTUREUSAGE_SUBSAMPLED))) {
        SDL_SetError("Cannot copy to or from a subsampled texture");
        return;
    }

    COPYPASS_DEVICE->CopyTextureToTexture(
        COPYPASS_COMMAND_BUFFER,
        source,
        destination,
        w,
        h,
        d,
        cycle);
}

void SDL_CopyGPUTextureToBuffer(
    SDL_GPUCopyPass *copy_pass,
    const SDL_GPUTextureRegion *source,
    const SDL_GPUTextureCopyInfo *destination,
    bool cycle)
{
    CHECK_PARAM(copy_pass == NULL) {
        SDL_InvalidParamError("copy_pass");
        return;
    }
    CHECK_PARAM(source == NULL) {
        SDL_InvalidParamError("source");
        return;
    }
    CHECK_PARAM(destination == NULL) {
        SDL_InvalidParamError("destination");
        return;
    }

    if (COPYPASS_DEVICE->debug_mode) {
        CHECK_COPYPASS
        if (source->texture == NULL) {
            SDL_assert_release(!"Source texture cannot be NULL!");
            return;
        }
        if (destination->buffer == NULL) {
            SDL_assert_release(!"Destination buffer cannot be NULL!");
            return;
        }
    }

    if (source->texture && (((TextureCommonHeader *)source->texture)->info.usage & (SDL_GPU_TEXTUREUSAGE_TRANSIENT | SDL_GPU_TEXTUREUSAGE_SUBSAMPLED))) {
        SDL_SetError("Cannot copy from a transient or subsampled texture");
        return;
    }
    if (destination->buffer && ((BufferCommonHeader *)destination->buffer)->persistent_mapped) {
        SDL_SetError("Cannot copy into a persistently mapped buffer");
        return;
    }

    COPYPASS_DEVICE->CopyTextureToBuffer(
        COPYPASS_COMMAND_BUFFER,
        source,
        destination,
        cycle);
}

void SDL_CopyGPUBufferToBuffer(
    SDL_GPUCopyPass *copy_pass,
    const SDL_GPUBufferLocation *source,
    const SDL_GPUBufferLocation *destination,
    Uint32 size,
    bool cycle)
{
    CHECK_PARAM(copy_pass == NULL) {
        SDL_InvalidParamError("copy_pass");
        return;
    }
    CHECK_PARAM(source == NULL) {
        SDL_InvalidParamError("source");
        return;
    }
    CHECK_PARAM(destination == NULL) {
        SDL_InvalidParamError("destination");
        return;
    }

    if (COPYPASS_DEVICE->debug_mode) {
        CHECK_COPYPASS
        if (source->buffer == NULL) {
            SDL_assert_release(!"Source buffer cannot be NULL!");
            return;
        }
        if (destination->buffer == NULL) {
            SDL_assert_release(!"Destination buffer cannot be NULL!");
            return;
        }
        if (((BufferCommonHeader *)destination->buffer)->persistent_mapped) {
            SDL_assert_release(!"Cannot copy into a persistently mapped buffer!");
            return;
        }
    }
    if (destination->buffer != NULL &&
        ((BufferCommonHeader *)destination->buffer)->persistent_mapped) {
        SDL_SetError("Cannot copy into a persistently mapped buffer");
        return;
    }

    COPYPASS_DEVICE->CopyBufferToBuffer(
        COPYPASS_COMMAND_BUFFER,
        source,
        destination,
        size,
        cycle);
}

void SDL_CopyGPUBufferToTexture(
    SDL_GPUCopyPass *copy_pass,
    const SDL_GPUTextureCopyInfo *source,
    const SDL_GPUTextureRegion *destination,
    bool cycle)
{
    CHECK_PARAM(copy_pass == NULL) {
        SDL_InvalidParamError("copy_pass");
        return;
    }
    CHECK_PARAM(source == NULL) {
        SDL_InvalidParamError("source");
        return;
    }
    CHECK_PARAM(destination == NULL) {
        SDL_InvalidParamError("destination");
        return;
    }

    if (COPYPASS_DEVICE->debug_mode) {
        CHECK_COPYPASS
        if (source->buffer == NULL) {
            SDL_assert_release(!"Source buffer cannot be NULL!");
            return;
        }
        if (destination->texture == NULL) {
            SDL_assert_release(!"Destination texture cannot be NULL!");
            return;
        }
    }

    if (destination->texture && (((TextureCommonHeader *)destination->texture)->info.usage & (SDL_GPU_TEXTUREUSAGE_TRANSIENT | SDL_GPU_TEXTUREUSAGE_SUBSAMPLED))) {
        SDL_SetError("Cannot copy into a transient or subsampled texture");
        return;
    }

    COPYPASS_DEVICE->CopyBufferToTexture(
        COPYPASS_COMMAND_BUFFER,
        source,
        destination,
        cycle);
}

void SDL_DownloadFromGPUTexture(
    SDL_GPUCopyPass *copy_pass,
    const SDL_GPUTextureRegion *source,
    const SDL_GPUTextureTransferInfo *destination)
{
    CHECK_PARAM(copy_pass == NULL) {
        SDL_InvalidParamError("copy_pass");
        return;
    }
    CHECK_PARAM(source == NULL) {
        SDL_InvalidParamError("source");
        return;
    }
    CHECK_PARAM(destination == NULL) {
        SDL_InvalidParamError("destination");
        return;
    }

    if (COPYPASS_DEVICE->debug_mode) {
        CHECK_COPYPASS
        if (source->texture == NULL) {
            SDL_assert_release(!"Source texture cannot be NULL!");
            return;
        }
        if (((TextureCommonHeader *)source->texture)->info.usage & SDL_GPU_TEXTUREUSAGE_TRANSIENT) {
            SDL_assert_release(!"Cannot download from a transient texture!");
            return;
        }
        if (((TextureCommonHeader *)source->texture)->info.usage & SDL_GPU_TEXTUREUSAGE_SUBSAMPLED) {
            SDL_assert_release(!"Cannot download from a subsampled texture!");
            return;
        }
        if (destination->transfer_buffer == NULL) {
            SDL_assert_release(!"Destination transfer buffer cannot be NULL!");
            return;
        }
    }
    if (source->texture != NULL &&
        (((TextureCommonHeader *)source->texture)->info.usage & SDL_GPU_TEXTUREUSAGE_SUBSAMPLED)) {
        SDL_SetError("Cannot download from a subsampled texture");
        return;
    }

    COPYPASS_DEVICE->DownloadFromTexture(
        COPYPASS_COMMAND_BUFFER,
        source,
        destination);
}

void SDL_DownloadFromGPUBuffer(
    SDL_GPUCopyPass *copy_pass,
    const SDL_GPUBufferRegion *source,
    const SDL_GPUTransferBufferLocation *destination)
{
    CHECK_PARAM(copy_pass == NULL) {
        SDL_InvalidParamError("copy_pass");
        return;
    }
    CHECK_PARAM(source == NULL) {
        SDL_InvalidParamError("source");
        return;
    }
    CHECK_PARAM(destination == NULL) {
        SDL_InvalidParamError("destination");
        return;
    }

    if (COPYPASS_DEVICE->debug_mode) {
        CHECK_COPYPASS
        if (source->buffer == NULL) {
            SDL_assert_release(!"Source buffer cannot be NULL!");
            return;
        }
        if (destination->transfer_buffer == NULL) {
            SDL_assert_release(!"Destination transfer buffer cannot be NULL!");
            return;
        }
    }

    COPYPASS_DEVICE->DownloadFromBuffer(
        COPYPASS_COMMAND_BUFFER,
        source,
        destination);
}

void SDL_EndGPUCopyPass(
    SDL_GPUCopyPass *copy_pass)
{
    CHECK_PARAM(copy_pass == NULL) {
        SDL_InvalidParamError("copy_pass");
        return;
    }

    if (COPYPASS_DEVICE->debug_mode) {
        CHECK_COPYPASS
    }

    COPYPASS_DEVICE->EndCopyPass(
        COPYPASS_COMMAND_BUFFER);

    if (COPYPASS_DEVICE->debug_mode) {
        ((CommandBufferCommonHeader *)COPYPASS_COMMAND_BUFFER)->copy_pass.in_progress = false;
    }
}

void SDL_GenerateMipmapsForGPUTexture(
    SDL_GPUCommandBuffer *command_buffer,
    SDL_GPUTexture *texture)
{
    CHECK_PARAM(command_buffer == NULL) {
        SDL_InvalidParamError("command_buffer");
        return;
    }
    CHECK_PARAM(texture == NULL) {
        SDL_InvalidParamError("texture");
        return;
    }

    if (COMMAND_BUFFER_DEVICE->debug_mode) {
        CHECK_COMMAND_BUFFER
        CHECK_ANY_PASS_IN_PROGRESS("Cannot generate mipmaps during a pass!", );

        TextureCommonHeader *header = (TextureCommonHeader *)texture;
        if (header->info.num_levels <= 1) {
            SDL_assert_release(!"Cannot generate mipmaps for texture with num_levels <= 1!");
            return;
        }

        if (!(header->info.usage & SDL_GPU_TEXTUREUSAGE_SAMPLER) || !(header->info.usage & SDL_GPU_TEXTUREUSAGE_COLOR_TARGET)) {
            SDL_assert_release(!"GenerateMipmaps texture must be created with SAMPLER and COLOR_TARGET usage flags!");
            return;
        }

        CommandBufferCommonHeader *commandBufferHeader = (CommandBufferCommonHeader *)command_buffer;
        commandBufferHeader->ignore_render_pass_texture_validation = true;
    }

    COMMAND_BUFFER_DEVICE->GenerateMipmaps(
        command_buffer,
        texture);

    if (COMMAND_BUFFER_DEVICE->debug_mode) {
        CommandBufferCommonHeader *commandBufferHeader = (CommandBufferCommonHeader *)command_buffer;
        commandBufferHeader->ignore_render_pass_texture_validation = false;
    }
}

void SDL_BlitGPUTexture(
    SDL_GPUCommandBuffer *command_buffer,
    const SDL_GPUBlitInfo *info)
{
    CHECK_PARAM(command_buffer == NULL) {
        SDL_InvalidParamError("command_buffer");
        return;
    }
    CHECK_PARAM(info == NULL) {
        SDL_InvalidParamError("info");
        return;
    }

    if (COMMAND_BUFFER_DEVICE->debug_mode) {
        CHECK_COMMAND_BUFFER
        CHECK_ANY_PASS_IN_PROGRESS("Cannot blit during a pass!", );

        // Validation
        bool failed = false;
        TextureCommonHeader *srcHeader = (TextureCommonHeader *)info->source.texture;
        TextureCommonHeader *dstHeader = (TextureCommonHeader *)info->destination.texture;

        if (srcHeader == NULL) {
            SDL_assert_release(!"Blit source texture must be non-NULL");
            return; // attempting to proceed will crash
        }
        if (dstHeader == NULL) {
            SDL_assert_release(!"Blit destination texture must be non-NULL");
            return; // attempting to proceed will crash
        }
        if (srcHeader->info.sample_count != SDL_GPU_SAMPLECOUNT_1) {
            SDL_assert_release(!"Blit source texture must have a sample count of 1");
            failed = true;
        }
        if ((srcHeader->info.usage & SDL_GPU_TEXTUREUSAGE_SAMPLER) == 0) {
            SDL_assert_release(!"Blit source texture must be created with the SAMPLER usage flag");
            failed = true;
        }
        if ((dstHeader->info.usage & SDL_GPU_TEXTUREUSAGE_COLOR_TARGET) == 0) {
            SDL_assert_release(!"Blit destination texture must be created with the COLOR_TARGET usage flag");
            failed = true;
        }
        if (dstHeader->info.usage & SDL_GPU_TEXTUREUSAGE_TRANSIENT) {
            SDL_assert_release(!"Blit destination texture cannot be transient");
            failed = true;
        }
        if (IsDepthFormat(srcHeader->info.format)) {
            SDL_assert_release(!"Blit source texture cannot have a depth format");
            failed = true;
        }
        if (info->source.w == 0 || info->source.h == 0 || info->destination.w == 0 || info->destination.h == 0) {
            SDL_assert_release(!"Blit source/destination regions must have non-zero width, height, and depth");
            failed = true;
        }

        if (failed) {
            return;
        }
    }

    COMMAND_BUFFER_DEVICE->Blit(
        command_buffer,
        info);
}

// Submission/Presentation

bool SDL_WindowSupportsGPUSwapchainComposition(
    SDL_GPUDevice *device,
    SDL_Window *window,
    SDL_GPUSwapchainComposition swapchain_composition)
{
    CHECK_DEVICE_MAGIC(device, false);

    CHECK_PARAM(window == NULL) {
        SDL_InvalidParamError("window");
        return false;
    }

    if (device->debug_mode) {
        CHECK_SWAPCHAINCOMPOSITION_ENUM_INVALID(swapchain_composition, false);
    }

    return device->SupportsSwapchainComposition(
        device->driverData,
        window,
        swapchain_composition);
}

bool SDL_WindowSupportsGPUPresentMode(
    SDL_GPUDevice *device,
    SDL_Window *window,
    SDL_GPUPresentMode present_mode)
{
    CHECK_DEVICE_MAGIC(device, false);

    CHECK_PARAM(window == NULL) {
        SDL_InvalidParamError("window");
        return false;
    }

    if (device->debug_mode) {
        CHECK_PRESENTMODE_ENUM_INVALID(present_mode, false);
    }

    return device->SupportsPresentMode(
        device->driverData,
        window,
        present_mode);
}

bool SDL_ClaimWindowForGPUDevice(
    SDL_GPUDevice *device,
    SDL_Window *window)
{
    CHECK_DEVICE_MAGIC(device, false);

    CHECK_PARAM(window == NULL) {
        return SDL_InvalidParamError("window");
    }

    if ((window->flags & SDL_WINDOW_TRANSPARENT) != 0) {
        return SDL_SetError("The GPU API doesn't support transparent windows");
    }

    return device->ClaimWindow(
        device->driverData,
        window);
}

void SDL_ReleaseWindowFromGPUDevice(
    SDL_GPUDevice *device,
    SDL_Window *window)
{
    CHECK_DEVICE_MAGIC(device, );

    CHECK_PARAM(window == NULL) {
        SDL_InvalidParamError("window");
        return;
    }

    device->ReleaseWindow(
        device->driverData,
        window);
}

bool SDL_SetGPUSwapchainParameters(
    SDL_GPUDevice *device,
    SDL_Window *window,
    SDL_GPUSwapchainComposition swapchain_composition,
    SDL_GPUPresentMode present_mode)
{
    CHECK_DEVICE_MAGIC(device, false);

    CHECK_PARAM(window == NULL) {
        SDL_InvalidParamError("window");
        return false;
    }

    if (device->debug_mode) {
        CHECK_SWAPCHAINCOMPOSITION_ENUM_INVALID(swapchain_composition, false);
        CHECK_PRESENTMODE_ENUM_INVALID(present_mode, false);
    }

    return device->SetSwapchainParameters(
        device->driverData,
        window,
        swapchain_composition,
        present_mode);
}

bool SDL_SetGPUAllowedFramesInFlight(
    SDL_GPUDevice *device,
    Uint32 allowed_frames_in_flight)
{
    CHECK_DEVICE_MAGIC(device, false);

    if (device->debug_mode) {
        if (allowed_frames_in_flight < 1 || allowed_frames_in_flight > 3)
        {
            SDL_COMPILE_TIME_ASSERT(max_frames_in_flight, MAX_FRAMES_IN_FLIGHT == 3);
            SDL_assert_release(!"allowed_frames_in_flight value must be between 1 and 3!");
        }
    }

    allowed_frames_in_flight = SDL_clamp(allowed_frames_in_flight, 1, 3);
    return device->SetAllowedFramesInFlight(
        device->driverData,
        allowed_frames_in_flight);
}

SDL_GPUTextureFormat SDL_GetGPUSwapchainTextureFormat(
    SDL_GPUDevice *device,
    SDL_Window *window)
{
    CHECK_DEVICE_MAGIC(device, SDL_GPU_TEXTUREFORMAT_INVALID);

    CHECK_PARAM(window == NULL) {
        SDL_InvalidParamError("window");
        return SDL_GPU_TEXTUREFORMAT_INVALID;
    }

    return device->GetSwapchainTextureFormat(
        device->driverData,
        window);
}

SDL_GPUSwapchainTransform SDL_GetGPUSwapchainTransform(
    SDL_GPUDevice *device,
    SDL_Window *window)
{
    CHECK_DEVICE_MAGIC(device, SDL_GPU_SWAPCHAINTRANSFORM_IDENTITY);

    CHECK_PARAM(window == NULL) {
        SDL_InvalidParamError("window");
        return SDL_GPU_SWAPCHAINTRANSFORM_IDENTITY;
    }

    if (device->GetSwapchainTransform == NULL) {
        return SDL_GPU_SWAPCHAINTRANSFORM_IDENTITY;
    }

    return device->GetSwapchainTransform(
        device->driverData,
        window);
}

bool SDL_AcquireGPUSwapchainTexture(
    SDL_GPUCommandBuffer *command_buffer,
    SDL_Window *window,
    SDL_GPUTexture **swapchain_texture,
    Uint32 *swapchain_texture_width,
    Uint32 *swapchain_texture_height)
{
    CommandBufferCommonHeader *commandBufferHeader = (CommandBufferCommonHeader *)command_buffer;

    CHECK_PARAM(command_buffer == NULL) {
        return SDL_InvalidParamError("command_buffer");
    }
    CHECK_PARAM(window == NULL) {
        return SDL_InvalidParamError("window");
    }
    CHECK_PARAM(swapchain_texture == NULL) {
        return SDL_InvalidParamError("swapchain_texture");
    }

    if (COMMAND_BUFFER_DEVICE->debug_mode) {
        CHECK_COMMAND_BUFFER_RETURN_FALSE
        CHECK_ANY_PASS_IN_PROGRESS("Cannot acquire a swapchain texture during a pass!", false);
    }

    bool result = COMMAND_BUFFER_DEVICE->AcquireSwapchainTexture(
        command_buffer,
        window,
        swapchain_texture,
        swapchain_texture_width,
        swapchain_texture_height);

    if (*swapchain_texture != NULL){
        commandBufferHeader->swapchain_texture_acquired = true;
    }

    return result;
}

bool SDL_WaitForGPUSwapchain(
    SDL_GPUDevice *device,
    SDL_Window *window)
{
    CHECK_DEVICE_MAGIC(device, false);

    CHECK_PARAM(window == NULL) {
        return SDL_InvalidParamError("window");
    }

    return device->WaitForSwapchain(
        device->driverData,
        window);
}

bool SDL_WaitAndAcquireGPUSwapchainTexture(
    SDL_GPUCommandBuffer *command_buffer,
    SDL_Window *window,
    SDL_GPUTexture **swapchain_texture,
    Uint32 *swapchain_texture_width,
    Uint32 *swapchain_texture_height)
{
    CommandBufferCommonHeader *commandBufferHeader = (CommandBufferCommonHeader *)command_buffer;

    CHECK_PARAM(command_buffer == NULL) {
        return SDL_InvalidParamError("command_buffer");
    }
    CHECK_PARAM(window == NULL) {
        return SDL_InvalidParamError("window");
    }
    CHECK_PARAM(swapchain_texture == NULL) {
        return SDL_InvalidParamError("swapchain_texture");
    }

    if (COMMAND_BUFFER_DEVICE->debug_mode) {
        CHECK_COMMAND_BUFFER_RETURN_FALSE
        CHECK_ANY_PASS_IN_PROGRESS("Cannot acquire a swapchain texture during a pass!", false);
    }

    bool result = COMMAND_BUFFER_DEVICE->WaitAndAcquireSwapchainTexture(
        command_buffer,
        window,
        swapchain_texture,
        swapchain_texture_width,
        swapchain_texture_height);

    if (*swapchain_texture != NULL){
        commandBufferHeader->swapchain_texture_acquired = true;
    }

    return result;
}

bool SDL_SubmitGPUCommandBuffer(
    SDL_GPUCommandBuffer *command_buffer)
{
    CommandBufferCommonHeader *commandBufferHeader = (CommandBufferCommonHeader *)command_buffer;

    CHECK_PARAM(command_buffer == NULL) {
        SDL_InvalidParamError("command_buffer");
        return false;
    }

    if (COMMAND_BUFFER_DEVICE->debug_mode) {
        CHECK_COMMAND_BUFFER_RETURN_FALSE
        if (
            commandBufferHeader->render_pass.in_progress ||
            commandBufferHeader->compute_pass.in_progress ||
            commandBufferHeader->copy_pass.in_progress ||
            commandBufferHeader->acceleration_structure_pass.in_progress) {
            SDL_assert_release(!"Cannot submit command buffer while a pass is in progress!");
            return false;
        }
    }

    commandBufferHeader->submitted = true;

    return COMMAND_BUFFER_DEVICE->Submit(
        command_buffer);
}

SDL_GPUFence *SDL_SubmitGPUCommandBufferAndAcquireFence(
    SDL_GPUCommandBuffer *command_buffer)
{
    CommandBufferCommonHeader *commandBufferHeader = (CommandBufferCommonHeader *)command_buffer;

    CHECK_PARAM(command_buffer == NULL) {
        SDL_InvalidParamError("command_buffer");
        return NULL;
    }

    if (COMMAND_BUFFER_DEVICE->debug_mode) {
        CHECK_COMMAND_BUFFER_RETURN_NULL
        if (
            commandBufferHeader->render_pass.in_progress ||
            commandBufferHeader->compute_pass.in_progress ||
            commandBufferHeader->copy_pass.in_progress ||
            commandBufferHeader->acceleration_structure_pass.in_progress) {
            SDL_assert_release(!"Cannot submit command buffer while a pass is in progress!");
            return NULL;
        }
    }

    commandBufferHeader->submitted = true;

    return COMMAND_BUFFER_DEVICE->SubmitAndAcquireFence(
        command_buffer);
}

bool SDL_CancelGPUCommandBuffer(
    SDL_GPUCommandBuffer *command_buffer)
{
    CommandBufferCommonHeader *commandBufferHeader = (CommandBufferCommonHeader *)command_buffer;

    CHECK_PARAM(command_buffer == NULL) {
        SDL_InvalidParamError("command_buffer");
        return false;
    }

    if (COMMAND_BUFFER_DEVICE->debug_mode) {
        CHECK_COMMAND_BUFFER_RETURN_FALSE
        if (commandBufferHeader->swapchain_texture_acquired) {
            SDL_assert_release(!"Cannot cancel command buffer after a swapchain texture has been acquired!");
            return false;
        }
    }

    commandBufferHeader->submitted = true;
    SDL_GPU_ClearPreSubmitCallbacks(command_buffer);

    return COMMAND_BUFFER_DEVICE->Cancel(
        command_buffer);
}

bool SDL_WaitForGPUIdle(
    SDL_GPUDevice *device)
{
    CHECK_DEVICE_MAGIC(device, false);

    return device->Wait(
        device->driverData);
}

bool SDL_WaitForGPUFences(
    SDL_GPUDevice *device,
    bool wait_all,
    SDL_GPUFence *const *fences,
    Uint32 num_fences)
{
    CHECK_DEVICE_MAGIC(device, false);

    if (!num_fences) {
        return true;
    }

    CHECK_PARAM(fences == NULL) {
        SDL_InvalidParamError("fences");
        return false;
    }

    for (Uint32 i = 0; i < num_fences; ++i) {
        CHECK_PARAM(fences[i] == NULL) {
            SDL_InvalidParamError("fences");
            return false;
        }
    }

    return device->WaitForFences(
        device->driverData,
        wait_all,
        fences,
        num_fences);
}

bool SDL_QueryGPUFence(
    SDL_GPUDevice *device,
    SDL_GPUFence *fence)
{
    CHECK_DEVICE_MAGIC(device, false);

    CHECK_PARAM(fence == NULL) {
        SDL_InvalidParamError("fence");
        return false;
    }

    return device->QueryFence(
        device->driverData,
        fence);
}

bool SDL_GetGPUFenceCommandBufferTimeNS(
    SDL_GPUDevice *device,
    SDL_GPUFence *fence,
    Uint64 *start_ns,
    Uint64 *end_ns)
{
    if (start_ns != NULL) {
        *start_ns = 0;
    }
    if (end_ns != NULL) {
        *end_ns = 0;
    }

    CHECK_DEVICE_MAGIC(device, false);

    CHECK_PARAM(fence == NULL) {
        SDL_InvalidParamError("fence");
        return false;
    }

    return device->GetFenceCommandBufferTimeNS(
        device->driverData,
        fence,
        start_ns,
        end_ns);
}

void SDL_ReleaseGPUFence(
    SDL_GPUDevice *device,
    SDL_GPUFence *fence)
{
    if(fence == NULL) {
        return;
    }

    CHECK_DEVICE_MAGIC(device, );

    device->ReleaseFence(
        device->driverData,
        fence);
}

SDL_GPUTimestampQueryPool *SDL_CreateGPUTimestampQueryPool(
    SDL_GPUDevice *device,
    Uint32 capacity)
{
    CHECK_DEVICE_MAGIC(device, NULL);

    CHECK_PARAM(capacity == 0) {
        SDL_InvalidParamError("capacity");
        return NULL;
    }

    if (!device->supports_timestamp_queries) {
        SDL_SetError("GPU timestamp query pools are not supported by this device");
        return NULL;
    }

    return device->CreateTimestampQueryPool(
        device->driverData,
        capacity);
}

void SDL_ReleaseGPUTimestampQueryPool(
    SDL_GPUDevice *device,
    SDL_GPUTimestampQueryPool *pool)
{
    if (pool == NULL) {
        return;
    }

    CHECK_DEVICE_MAGIC(device, );

    device->ReleaseTimestampQueryPool(
        device->driverData,
        pool);
}

void SDL_ResetGPUTimestampQueryPool(
    SDL_GPUCommandBuffer *command_buffer,
    SDL_GPUTimestampQueryPool *pool,
    Uint32 first_query,
    Uint32 query_count)
{
    CHECK_PARAM(command_buffer == NULL) {
        SDL_InvalidParamError("command_buffer");
        return;
    }
    CHECK_PARAM(pool == NULL) {
        SDL_InvalidParamError("pool");
        return;
    }
    if (query_count == 0) {
        return;
    }

    const Uint32 capacity = ((TimestampQueryPoolCommonHeader *)pool)->capacity;
    if (COMMAND_BUFFER_DEVICE->debug_mode) {
        CHECK_COMMAND_BUFFER
        CHECK_ANY_PASS_IN_PROGRESS("Cannot reset timestamp query pool during a pass!", );
        if (first_query >= capacity || query_count > capacity - first_query) {
            SDL_assert_release(!"Timestamp query reset range exceeds pool capacity!");
            return;
        }
    }
    if (first_query >= capacity || query_count > capacity - first_query) {
        return;
    }

    COMMAND_BUFFER_DEVICE->ResetTimestampQueryPool(
        command_buffer,
        pool,
        first_query,
        query_count);
}

void SDL_SetGPUNextPassTimestamps(
    SDL_GPUCommandBuffer *command_buffer,
    SDL_GPUTimestampQueryPool *pool,
    Uint32 begin_query_index,
    Uint32 end_query_index)
{
    CHECK_PARAM(command_buffer == NULL) {
        SDL_InvalidParamError("command_buffer");
        return;
    }

    if (COMMAND_BUFFER_DEVICE->debug_mode) {
        CHECK_COMMAND_BUFFER
        CHECK_ANY_PASS_IN_PROGRESS("Cannot set pass timestamps while a pass is in progress!", );
    }

    if (pool != NULL) {
        const Uint32 capacity = ((TimestampQueryPoolCommonHeader *)pool)->capacity;
        const bool beginInvalid = (begin_query_index != SDL_GPU_TIMESTAMP_DONT_SAMPLE && begin_query_index >= capacity);
        const bool endInvalid = (end_query_index != SDL_GPU_TIMESTAMP_DONT_SAMPLE && end_query_index >= capacity);
        if (COMMAND_BUFFER_DEVICE->debug_mode) {
            if (beginInvalid || endInvalid) {
                SDL_assert_release(!"Pass timestamp query index exceeds pool capacity!");
                return;
            }
        }
        if (beginInvalid || endInvalid) {
            return;
        }
    }

    COMMAND_BUFFER_DEVICE->SetNextPassTimestamps(
        command_buffer,
        pool,
        begin_query_index,
        end_query_index);
}

void SDL_WriteGPUTimestamp(
    SDL_GPUCommandBuffer *command_buffer,
    SDL_GPUTimestampQueryPool *pool,
    Uint32 query_index)
{
    CHECK_PARAM(command_buffer == NULL) {
        SDL_InvalidParamError("command_buffer");
        return;
    }
    CHECK_PARAM(pool == NULL) {
        SDL_InvalidParamError("pool");
        return;
    }

    const Uint32 capacity = ((TimestampQueryPoolCommonHeader *)pool)->capacity;
    if (COMMAND_BUFFER_DEVICE->debug_mode) {
        CHECK_COMMAND_BUFFER
        CHECK_ANY_PASS_IN_PROGRESS("Cannot write standalone GPU timestamp during a pass!", );
        if (!COMMAND_BUFFER_DEVICE->supports_standalone_timestamps) {
            SDL_assert_release(!"Standalone GPU timestamps are not supported on this device; use SDL_SetGPUNextPassTimestamps()!");
            return;
        }
        if (query_index >= capacity) {
            SDL_assert_release(!"Timestamp query index exceeds pool capacity!");
            return;
        }
    }

    if (!COMMAND_BUFFER_DEVICE->supports_standalone_timestamps || query_index >= capacity) {
        return;
    }

    COMMAND_BUFFER_DEVICE->WriteTimestamp(
        command_buffer,
        pool,
        query_index);
}

bool SDL_GetGPUTimestampQueryResultsNS(
    SDL_GPUDevice *device,
    SDL_GPUTimestampQueryPool *pool,
    Uint32 first_query,
    Uint32 query_count,
    Uint64 *out_timestamps_ns)
{
    CHECK_DEVICE_MAGIC(device, false);
    CHECK_PARAM(pool == NULL) {
        SDL_InvalidParamError("pool");
        return false;
    }
    if (query_count == 0) {
        return true;
    }
    CHECK_PARAM(out_timestamps_ns == NULL) {
        SDL_InvalidParamError("out_timestamps_ns");
        return false;
    }

    const Uint32 capacity = ((TimestampQueryPoolCommonHeader *)pool)->capacity;
    if (first_query >= capacity || query_count > capacity - first_query) {
        SDL_SetError("Timestamp query result range exceeds pool capacity");
        return false;
    }

    return device->GetTimestampQueryResultsNS(
        device->driverData,
        pool,
        first_query,
        query_count,
        out_timestamps_ns);
}

float SDL_GetGPUTimestampFrequency(SDL_GPUDevice *device)
{
    CHECK_DEVICE_MAGIC(device, 0);
    return device->GetTimestampFrequency(device->driverData);
}

Uint32 SDL_CalculateGPUTextureFormatSize(
    SDL_GPUTextureFormat format,
    Uint32 width,
    Uint32 height,
    Uint32 depth_or_layer_count)
{
    Uint32 blockWidth = SDL_max(Texture_GetBlockWidth(format), 1);
    Uint32 blockHeight = SDL_max(Texture_GetBlockHeight(format), 1);
    Uint32 blocksPerRow = (width + blockWidth - 1) / blockWidth;
    Uint32 blocksPerColumn = (height + blockHeight - 1) / blockHeight;
    return depth_or_layer_count * blocksPerRow * blocksPerColumn * SDL_GPUTextureFormatTexelBlockSize(format);
}

SDL_PixelFormat SDL_GetPixelFormatFromGPUTextureFormat(SDL_GPUTextureFormat format)
{
    switch (format) {
    case SDL_GPU_TEXTUREFORMAT_B4G4R4A4_UNORM:
        return SDL_PIXELFORMAT_ARGB4444;
    case SDL_GPU_TEXTUREFORMAT_B5G6R5_UNORM:
        return SDL_PIXELFORMAT_RGB565;
    case SDL_GPU_TEXTUREFORMAT_B5G5R5A1_UNORM:
        return SDL_PIXELFORMAT_ARGB1555;
    case SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UINT:
        return SDL_PIXELFORMAT_RGBA32;
    case SDL_GPU_TEXTUREFORMAT_R8G8B8A8_SNORM:
        return SDL_PIXELFORMAT_RGBA32;
    case SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM:
        return SDL_PIXELFORMAT_RGBA32;
    case SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM_SRGB:
        return SDL_PIXELFORMAT_RGBA32;
    case SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM:
        return SDL_PIXELFORMAT_BGRA32;
    case SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM_SRGB:
        return SDL_PIXELFORMAT_BGRA32;
    case SDL_GPU_TEXTUREFORMAT_R10G10B10A2_UNORM:
        return SDL_PIXELFORMAT_ABGR2101010;
    case SDL_GPU_TEXTUREFORMAT_R16G16B16A16_UINT:
        return SDL_PIXELFORMAT_RGBA64;
    case SDL_GPU_TEXTUREFORMAT_R16G16B16A16_UNORM:
        return SDL_PIXELFORMAT_RGBA64;
    case SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT:
        return SDL_PIXELFORMAT_RGBA64_FLOAT;
    case SDL_GPU_TEXTUREFORMAT_R32G32B32A32_FLOAT:
        return SDL_PIXELFORMAT_RGBA128_FLOAT;
    default:
        return SDL_PIXELFORMAT_UNKNOWN;
    }
}

SDL_GPUTextureFormat SDL_GetGPUTextureFormatFromPixelFormat(SDL_PixelFormat format)
{
    switch (format) {
    case SDL_PIXELFORMAT_ARGB4444:
        return SDL_GPU_TEXTUREFORMAT_B4G4R4A4_UNORM;
    case SDL_PIXELFORMAT_RGB565:
        return SDL_GPU_TEXTUREFORMAT_B5G6R5_UNORM;
    case SDL_PIXELFORMAT_ARGB1555:
        return SDL_GPU_TEXTUREFORMAT_B5G5R5A1_UNORM;
    case SDL_PIXELFORMAT_BGRA32:
    case SDL_PIXELFORMAT_BGRX32:
        return SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM;
    case SDL_PIXELFORMAT_RGBA32:
    case SDL_PIXELFORMAT_RGBX32:
        return SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    case SDL_PIXELFORMAT_ABGR2101010:
        return SDL_GPU_TEXTUREFORMAT_R10G10B10A2_UNORM;
    case SDL_PIXELFORMAT_RGBA64:
        return SDL_GPU_TEXTUREFORMAT_R16G16B16A16_UNORM;
    case SDL_PIXELFORMAT_RGBA64_FLOAT:
        return SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT;
    case SDL_PIXELFORMAT_RGBA128_FLOAT:
        return SDL_GPU_TEXTUREFORMAT_R32G32B32A32_FLOAT;
    default:
        return SDL_GPU_TEXTUREFORMAT_INVALID;
    }
}

XrResult SDL_CreateGPUXRSession(
    SDL_GPUDevice *device,
    const XrSessionCreateInfo *createinfo,
    XrSession *session)
{
    CHECK_DEVICE_MAGIC(device, XR_ERROR_HANDLE_INVALID);

    return device->CreateXRSession(device->driverData, createinfo, session);
}

SDL_GPUTextureFormat* SDL_GetGPUXRSwapchainFormats(
    SDL_GPUDevice *device,
    XrSession session,
    int *num_formats)
{
    CHECK_DEVICE_MAGIC(device, NULL);

    return device->GetXRSwapchainFormats(device->driverData, session, num_formats);
}

XrResult SDL_CreateGPUXRSwapchain(
    SDL_GPUDevice *device,
    XrSession session,
    const XrSwapchainCreateInfo *createinfo,
    SDL_GPUTextureFormat format,
    XrSwapchain *swapchain,
    SDL_GPUTexture ***textures)
{
    CHECK_DEVICE_MAGIC(device, XR_ERROR_HANDLE_INVALID);

    return device->CreateXRSwapchain(device->driverData, session, createinfo, format, swapchain, textures);
}

SDL_GPUTexture *SDL_GetGPUXRSwapchainFoveationTexture(
    SDL_GPUDevice *device,
    SDL_GPUTexture *swapchain_texture)
{
    CHECK_DEVICE_MAGIC(device, NULL);

    CHECK_PARAM(swapchain_texture == NULL) {
        SDL_InvalidParamError("swapchain_texture");
        return NULL;
    }

    if (device->GetXRSwapchainFoveationTexture == NULL) {
        return NULL;
    }

    return device->GetXRSwapchainFoveationTexture(device->driverData, swapchain_texture);
}

SDL_GPUResourceTable *SDL_CreateGPUResourceTable(
    SDL_GPUDevice *device,
    const SDL_GPUResourceTableCreateInfo *createinfo)
{
    CHECK_DEVICE_MAGIC(device, NULL);

    CHECK_PARAM(createinfo == NULL) {
        SDL_InvalidParamError("createinfo");
        return NULL;
    }

    if (!device->supports_bindless) {
        SDL_SetError("Bindless resource tables are not supported by this device");
        return NULL;
    }

    if (createinfo->max_textures == 0 &&
        createinfo->max_samplers == 0 &&
        createinfo->max_storage_buffers == 0) {
        SDL_SetError("Resource table must request at least one texture, sampler, or storage buffer slot");
        return NULL;
    }

    if (createinfo->max_textures > device->bindless_max_textures ||
        createinfo->max_samplers > device->bindless_max_samplers ||
        createinfo->max_storage_buffers > device->bindless_max_buffers) {
        SDL_SetError("Resource table capacity exceeds device bindless limits");
        return NULL;
    }

    return device->CreateResourceTable(device->driverData, createinfo);
}

void SDL_ReleaseGPUResourceTable(
    SDL_GPUDevice *device,
    SDL_GPUResourceTable *table)
{
    if (table == NULL) {
        return;
    }

    CHECK_DEVICE_MAGIC(device, );

    device->ReleaseResourceTable(device->driverData, table);
}

bool SDL_UpdateGPUResourceTableTextures(
    SDL_GPUDevice *device,
    SDL_GPUResourceTable *table,
    Uint32 first_slot,
    SDL_GPUTexture *const *textures,
    Uint32 count)
{
    CHECK_DEVICE_MAGIC(device, false);
    CHECK_PARAM(table == NULL) {
        SDL_InvalidParamError("table");
        return false;
    }
    if (count == 0) {
        return true;
    }
    CHECK_PARAM(textures == NULL) {
        SDL_InvalidParamError("textures");
        return false;
    }
    const Uint32 maxSlots = ((ResourceTableCommonHeader *)table)->max_textures;
    if (first_slot >= maxSlots || count > maxSlots - first_slot) {
        SDL_SetError("Resource table texture slot range out of bounds");
        return false;
    }
    return device->UpdateResourceTableTextures(device->driverData, table, first_slot, textures, count);
}

bool SDL_UpdateGPUResourceTableSamplers(
    SDL_GPUDevice *device,
    SDL_GPUResourceTable *table,
    Uint32 first_slot,
    SDL_GPUSampler *const *samplers,
    Uint32 count)
{
    CHECK_DEVICE_MAGIC(device, false);
    CHECK_PARAM(table == NULL) {
        SDL_InvalidParamError("table");
        return false;
    }
    if (count == 0) {
        return true;
    }
    CHECK_PARAM(samplers == NULL) {
        SDL_InvalidParamError("samplers");
        return false;
    }
    const Uint32 maxSlots = ((ResourceTableCommonHeader *)table)->max_samplers;
    if (first_slot >= maxSlots || count > maxSlots - first_slot) {
        SDL_SetError("Resource table sampler slot range out of bounds");
        return false;
    }
    return device->UpdateResourceTableSamplers(device->driverData, table, first_slot, samplers, count);
}

bool SDL_UpdateGPUResourceTableStorageBuffers(
    SDL_GPUDevice *device,
    SDL_GPUResourceTable *table,
    Uint32 first_slot,
    SDL_GPUBuffer *const *buffers,
    Uint32 count)
{
    CHECK_DEVICE_MAGIC(device, false);
    CHECK_PARAM(table == NULL) {
        SDL_InvalidParamError("table");
        return false;
    }
    if (count == 0) {
        return true;
    }
    CHECK_PARAM(buffers == NULL) {
        SDL_InvalidParamError("buffers");
        return false;
    }
    const Uint32 maxSlots = ((ResourceTableCommonHeader *)table)->max_storage_buffers;
    if (first_slot >= maxSlots || count > maxSlots - first_slot) {
        SDL_SetError("Resource table storage buffer slot range out of bounds");
        return false;
    }
    return device->UpdateResourceTableStorageBuffers(device->driverData, table, first_slot, buffers, count);
}

void SDL_BindGPURenderPassResourceTable(
    SDL_GPURenderPass *render_pass,
    SDL_GPUResourceTable *table)
{
    CHECK_PARAM(render_pass == NULL) {
        SDL_InvalidParamError("render_pass");
        return;
    }
    if (RENDERPASS_DEVICE->debug_mode) {
        CHECK_RENDERPASS
    }
    RENDERPASS_DEVICE->BindRenderPassResourceTable(RENDERPASS_COMMAND_BUFFER, table);
}

void SDL_BindGPUComputeResourceTable(
    SDL_GPUComputePass *compute_pass,
    SDL_GPUResourceTable *table)
{
    CHECK_PARAM(compute_pass == NULL) {
        SDL_InvalidParamError("compute_pass");
        return;
    }
    if (COMPUTEPASS_DEVICE->debug_mode) {
        CHECK_COMPUTEPASS
    }
    COMPUTEPASS_DEVICE->BindComputeResourceTable(COMPUTEPASS_COMMAND_BUFFER, table);
}

bool SDL_GetGPUAccelerationStructureBuildSizes(
    SDL_GPUDevice *device,
    const SDL_GPUAccelerationStructureBuildInfo *buildinfo,
    SDL_GPUAccelerationStructureSizes *sizes)
{
    CHECK_DEVICE_MAGIC(device, false);
    CHECK_PARAM(buildinfo == NULL) {
        SDL_InvalidParamError("buildinfo");
        return false;
    }
    CHECK_PARAM(sizes == NULL) {
        SDL_InvalidParamError("sizes");
        return false;
    }
    if (!device->supports_raytracing_inline) {
        SDL_SetError("Inline ray tracing is not supported by this device");
        return false;
    }
    if (buildinfo->type != SDL_GPU_ACCELERATIONSTRUCTURETYPE_BOTTOM_LEVEL &&
        buildinfo->type != SDL_GPU_ACCELERATIONSTRUCTURETYPE_TOP_LEVEL) {
        SDL_InvalidParamError("buildinfo->type");
        return false;
    }
    if (buildinfo->type == SDL_GPU_ACCELERATIONSTRUCTURETYPE_BOTTOM_LEVEL) {
        if (buildinfo->num_geometries > 0 && buildinfo->geometries == NULL) {
            SDL_InvalidParamError("buildinfo->geometries");
            return false;
        }
        for (Uint32 i = 0; i < buildinfo->num_geometries; i += 1) {
            if (buildinfo->geometries[i].index_count > 0 && (buildinfo->geometries[i].index_count % 3) != 0) {
                SDL_SetError("Triangle geometry index_count must be a multiple of 3");
                return false;
            }
        }
    }
    return device->GetAccelerationStructureBuildSizes(device->driverData, buildinfo, sizes);
}

SDL_GPUAccelerationStructure *SDL_CreateGPUAccelerationStructure(
    SDL_GPUDevice *device,
    const SDL_GPUAccelerationStructureCreateInfo *createinfo)
{
    CHECK_DEVICE_MAGIC(device, NULL);
    CHECK_PARAM(createinfo == NULL) {
        SDL_InvalidParamError("createinfo");
        return NULL;
    }
    if (!device->supports_raytracing_inline) {
        SDL_SetError("Inline ray tracing is not supported by this device");
        return NULL;
    }
    if (createinfo->type != SDL_GPU_ACCELERATIONSTRUCTURETYPE_BOTTOM_LEVEL &&
        createinfo->type != SDL_GPU_ACCELERATIONSTRUCTURETYPE_TOP_LEVEL) {
        SDL_InvalidParamError("createinfo->type");
        return NULL;
    }
    if (createinfo->size == 0) {
        SDL_SetError("Acceleration structure size must be greater than 0");
        return NULL;
    }
    return device->CreateAccelerationStructure(device->driverData, createinfo);
}

void SDL_ReleaseGPUAccelerationStructure(
    SDL_GPUDevice *device,
    SDL_GPUAccelerationStructure *acceleration_structure)
{
    CHECK_DEVICE_MAGIC(device, );
    if (acceleration_structure == NULL) {
        return;
    }
    device->ReleaseAccelerationStructure(device->driverData, acceleration_structure);
}

SDL_GPUAccelerationStructurePass *SDL_BeginGPUAccelerationStructurePass(
    SDL_GPUCommandBuffer *command_buffer)
{
    CommandBufferCommonHeader *commandBufferHeader;

    CHECK_PARAM(command_buffer == NULL) {
        SDL_InvalidParamError("command_buffer");
        return NULL;
    }

    if (!COMMAND_BUFFER_DEVICE->supports_raytracing_inline) {
        SDL_SetError("Inline ray tracing is not supported by this device");
        return NULL;
    }

    if (COMMAND_BUFFER_DEVICE->debug_mode) {
        CHECK_COMMAND_BUFFER_RETURN_NULL
        CHECK_ANY_PASS_IN_PROGRESS("Cannot begin acceleration structure pass during another pass!", NULL)
    }

    COMMAND_BUFFER_DEVICE->BeginAccelerationStructurePass(command_buffer);

    commandBufferHeader = (CommandBufferCommonHeader *)command_buffer;
    commandBufferHeader->acceleration_structure_pass.command_buffer = command_buffer;
    if (COMMAND_BUFFER_DEVICE->debug_mode) {
        commandBufferHeader->acceleration_structure_pass.in_progress = true;
    }

    return (SDL_GPUAccelerationStructurePass *)&(commandBufferHeader->acceleration_structure_pass);
}

void SDL_BuildGPUAccelerationStructure(
    SDL_GPUAccelerationStructurePass *as_pass,
    const SDL_GPUAccelerationStructureBuildInfo *buildinfo,
    SDL_GPUAccelerationStructure *src,
    SDL_GPUAccelerationStructure *dst,
    SDL_GPUBuffer *scratch_buffer,
    Uint64 scratch_offset)
{
    (void)SDL_TryBuildGPUAccelerationStructure(as_pass, buildinfo, src, dst, scratch_buffer, scratch_offset);
}

bool SDL_TryBuildGPUAccelerationStructure(
    SDL_GPUAccelerationStructurePass *as_pass,
    const SDL_GPUAccelerationStructureBuildInfo *buildinfo,
    SDL_GPUAccelerationStructure *src,
    SDL_GPUAccelerationStructure *dst,
    SDL_GPUBuffer *scratch_buffer,
    Uint64 scratch_offset)
{
    CHECK_PARAM(as_pass == NULL) {
        return SDL_InvalidParamError("as_pass");
    }
    CHECK_PARAM(buildinfo == NULL) {
        return SDL_InvalidParamError("buildinfo");
    }
    CHECK_PARAM(dst == NULL) {
        return SDL_InvalidParamError("dst");
    }

    if (ACCELERATIONSTRUCTUREPASS_DEVICE->debug_mode) {
        if (!((Pass *)as_pass)->in_progress) {
            return SDL_SetError("Acceleration structure pass not in progress");
        }
        AccelerationStructureCommonHeader *dstHeader = (AccelerationStructureCommonHeader *)dst;
        if (buildinfo->type != dstHeader->type) {
            return SDL_SetError("Acceleration structure buildinfo type must match destination type");
        }
        if (src != NULL && ((AccelerationStructureCommonHeader *)src)->type != dstHeader->type) {
            return SDL_SetError("Source and destination acceleration structure types must match");
        }
        if (buildinfo->mode == SDL_GPU_ACCELERATIONSTRUCTUREBUILDMODE_BUILD && scratch_buffer == NULL) {
            return SDL_SetError("Scratch buffer cannot be NULL for acceleration structure BUILD");
        }
        if (scratch_buffer != NULL) {
            BufferCommonHeader *scratchHeader = (BufferCommonHeader *)scratch_buffer;
            if (!(scratchHeader->usage & SDL_GPU_BUFFERUSAGE_ACCELERATION_STRUCTURE_SCRATCH)) {
                return SDL_SetError("Scratch buffer must be created with SDL_GPU_BUFFERUSAGE_ACCELERATION_STRUCTURE_SCRATCH");
            }
            Uint32 align = ACCELERATIONSTRUCTUREPASS_DEVICE->raytracing_scratch_alignment;
            if (align > 1 && (scratch_offset % align) != 0) {
                return SDL_SetError("Scratch buffer offset is not aligned to device raytracing scratch alignment");
            }
        }
        if (buildinfo->type == SDL_GPU_ACCELERATIONSTRUCTURETYPE_BOTTOM_LEVEL) {
            if (buildinfo->num_geometries > 0 && buildinfo->geometries == NULL) {
                return SDL_SetError("BLAS geometries cannot be NULL when num_geometries > 0");
            }
            for (Uint32 i = 0; i < buildinfo->num_geometries; i += 1) {
                const SDL_GPUAccelerationStructureGeometryTriangles *g = &buildinfo->geometries[i];
                if (g->vertex_buffer == NULL) {
                    return SDL_SetError("BLAS triangle geometry vertex_buffer cannot be NULL");
                }
                if (!(((BufferCommonHeader *)g->vertex_buffer)->usage & SDL_GPU_BUFFERUSAGE_ACCELERATION_STRUCTURE_BUILD_INPUT)) {
                    return SDL_SetError("BLAS vertex_buffer must have SDL_GPU_BUFFERUSAGE_ACCELERATION_STRUCTURE_BUILD_INPUT");
                }
                if (g->vertex_stride == 0) {
                    return SDL_SetError("BLAS triangle geometry vertex_stride must be > 0");
                }
                if (g->index_count > 0) {
                    if (g->index_buffer == NULL) {
                        return SDL_SetError("BLAS triangle geometry index_buffer cannot be NULL when index_count > 0");
                    }
                    if (!(((BufferCommonHeader *)g->index_buffer)->usage & SDL_GPU_BUFFERUSAGE_ACCELERATION_STRUCTURE_BUILD_INPUT)) {
                        return SDL_SetError("BLAS index_buffer must have SDL_GPU_BUFFERUSAGE_ACCELERATION_STRUCTURE_BUILD_INPUT");
                    }
                    if ((g->index_count % 3) != 0) {
                        return SDL_SetError("BLAS triangle geometry index_count must be a multiple of 3");
                    }
                }
            }
        } else {
            if (buildinfo->num_instances > 0 && buildinfo->instances == NULL) {
                return SDL_SetError("TLAS instances cannot be NULL when num_instances > 0");
            }
            for (Uint32 i = 0; i < buildinfo->num_instances; i += 1) {
                if (buildinfo->instances[i].blas == NULL) {
                    return SDL_SetError("TLAS instance blas cannot be NULL");
                }
                if (((AccelerationStructureCommonHeader *)buildinfo->instances[i].blas)->type != SDL_GPU_ACCELERATIONSTRUCTURETYPE_BOTTOM_LEVEL) {
                    return SDL_SetError("TLAS instance blas must be a BOTTOM_LEVEL acceleration structure");
                }
            }
        }
    }

    return ACCELERATIONSTRUCTUREPASS_DEVICE->BuildAccelerationStructure(
        ACCELERATIONSTRUCTUREPASS_COMMAND_BUFFER,
        buildinfo,
        src,
        dst,
        scratch_buffer,
        scratch_offset);
}

void SDL_CopyGPUAccelerationStructure(
    SDL_GPUAccelerationStructurePass *as_pass,
    SDL_GPUAccelerationStructure *src,
    SDL_GPUAccelerationStructure *dst,
    SDL_GPUAccelerationStructureCopyMode mode)
{
    CHECK_PARAM(as_pass == NULL) {
        SDL_InvalidParamError("as_pass");
        return;
    }
    CHECK_PARAM(src == NULL) {
        SDL_InvalidParamError("src");
        return;
    }
    CHECK_PARAM(dst == NULL) {
        SDL_InvalidParamError("dst");
        return;
    }

    if (ACCELERATIONSTRUCTUREPASS_DEVICE->debug_mode) {
        CHECK_ACCELERATIONSTRUCTUREPASS
        if (((AccelerationStructureCommonHeader *)src)->type != ((AccelerationStructureCommonHeader *)dst)->type) {
            SDL_assert_release(!"Source and destination acceleration structure types must match!");
            return;
        }
    }

    ACCELERATIONSTRUCTUREPASS_DEVICE->CopyAccelerationStructure(
        ACCELERATIONSTRUCTUREPASS_COMMAND_BUFFER,
        src,
        dst,
        mode);
}

bool SDL_WriteGPUAccelerationStructureCompactedSize(
    SDL_GPUAccelerationStructurePass *as_pass,
    SDL_GPUAccelerationStructure *source,
    SDL_GPUBuffer *dst_buffer,
    Uint32 dst_offset)
{
    CHECK_PARAM(as_pass == NULL) {
        return SDL_InvalidParamError("as_pass");
    }
    CHECK_PARAM(source == NULL) {
        return SDL_InvalidParamError("source");
    }
    CHECK_PARAM(dst_buffer == NULL) {
        return SDL_InvalidParamError("dst_buffer");
    }

    if ((dst_offset % sizeof(Uint64)) != 0) {
        return SDL_SetError("Compacted size destination offset must be 8-byte aligned");
    }

    BufferCommonHeader *dstHeader = (BufferCommonHeader *)dst_buffer;
    if (dst_offset > dstHeader->size || (dstHeader->size - dst_offset) < sizeof(Uint64)) {
        return SDL_SetError("Compacted size destination range exceeds buffer size");
    }
    if (!(dstHeader->usage & SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_WRITE)) {
        return SDL_SetError("Compacted size destination buffer must have SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_WRITE");
    }

    if (!ACCELERATIONSTRUCTUREPASS_DEVICE->supports_raytracing_inline ||
        !ACCELERATIONSTRUCTUREPASS_DEVICE->supports_raytracing_compaction) {
        return SDL_SetError("Acceleration structure compaction is not supported by this device");
    }

    if (ACCELERATIONSTRUCTUREPASS_DEVICE->debug_mode) {
        if (!((Pass *)as_pass)->in_progress) {
            return SDL_SetError("Acceleration structure pass not in progress");
        }
    }

    if (ACCELERATIONSTRUCTUREPASS_DEVICE->WriteAccelerationStructureCompactedSize == NULL) {
        return SDL_Unsupported();
    }

    return ACCELERATIONSTRUCTUREPASS_DEVICE->WriteAccelerationStructureCompactedSize(
        ACCELERATIONSTRUCTUREPASS_COMMAND_BUFFER,
        source,
        dst_buffer,
        dst_offset);
}

void SDL_EndGPUAccelerationStructurePass(
    SDL_GPUAccelerationStructurePass *as_pass)
{
    CHECK_PARAM(as_pass == NULL) {
        SDL_InvalidParamError("as_pass");
        return;
    }

    if (ACCELERATIONSTRUCTUREPASS_DEVICE->debug_mode) {
        CHECK_ACCELERATIONSTRUCTUREPASS
    }

    ACCELERATIONSTRUCTUREPASS_DEVICE->EndAccelerationStructurePass(
        ACCELERATIONSTRUCTUREPASS_COMMAND_BUFFER);

    if (ACCELERATIONSTRUCTUREPASS_DEVICE->debug_mode) {
        ((CommandBufferCommonHeader *)ACCELERATIONSTRUCTUREPASS_COMMAND_BUFFER)->acceleration_structure_pass.in_progress = false;
    }
}

void SDL_BindGPUComputeAccelerationStructures(
    SDL_GPUComputePass *compute_pass,
    Uint32 first_slot,
    SDL_GPUAccelerationStructure *const *acceleration_structures,
    Uint32 num_bindings)
{
    CHECK_PARAM(compute_pass == NULL) {
        SDL_InvalidParamError("compute_pass");
        return;
    }
    CHECK_PARAM(acceleration_structures == NULL && num_bindings > 0) {
        SDL_InvalidParamError("acceleration_structures");
        return;
    }
    CHECK_PARAM(first_slot + num_bindings > MAX_COMPUTE_ACCELERATION_STRUCTURES) {
        SDL_SetError("first_slot + num_bindings exceeds MAX_COMPUTE_ACCELERATION_STRUCTURES");
        return;
    }

    if (COMPUTEPASS_DEVICE->debug_mode) {
        CHECK_COMPUTEPASS
        for (Uint32 i = 0; i < num_bindings; i += 1) {
            if (acceleration_structures[i] == NULL) {
                SDL_assert_release(!"Bound compute acceleration structure cannot be NULL!");
                return;
            }
            if (((AccelerationStructureCommonHeader *)acceleration_structures[i])->type != SDL_GPU_ACCELERATIONSTRUCTURETYPE_TOP_LEVEL) {
                SDL_assert_release(!"Only TOP_LEVEL acceleration structures can be bound to compute!");
                return;
            }
            ((ComputePass *)compute_pass)->acceleration_structure_bound[first_slot + i] = true;
        }
    }

    COMPUTEPASS_DEVICE->BindComputeAccelerationStructures(
        COMPUTEPASS_COMMAND_BUFFER,
        first_slot,
        acceleration_structures,
        num_bindings);
}
