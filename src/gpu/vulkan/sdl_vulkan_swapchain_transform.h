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

// Shared by the Vulkan backend and its headless swapchain transform tests.
#ifndef SDL_VULKAN_SWAPCHAIN_TRANSFORM_H
#define SDL_VULKAN_SWAPCHAIN_TRANSFORM_H

typedef struct VulkanSwapchainTransformSelection
{
    VkSurfaceTransformFlagBitsKHR preTransform;
    SDL_GPUSwapchainTransform sdlTransform;
    VkExtent2D imageExtent;
    bool matchedCurrentTransform;
} VulkanSwapchainTransformSelection;

SDL_FORCE_INLINE SDL_GPUSwapchainTransform VULKAN_INTERNAL_VkTransformToSDL(
    VkSurfaceTransformFlagBitsKHR transform,
    bool *isSupportedRotation)
{
    switch (transform) {
    case VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR:
        if (isSupportedRotation) {
            *isSupportedRotation = true;
        }
        return SDL_GPU_SWAPCHAINTRANSFORM_IDENTITY;
    case VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR:
        if (isSupportedRotation) {
            *isSupportedRotation = true;
        }
        return SDL_GPU_SWAPCHAINTRANSFORM_ROTATE_90;
    case VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR:
        if (isSupportedRotation) {
            *isSupportedRotation = true;
        }
        return SDL_GPU_SWAPCHAINTRANSFORM_ROTATE_180;
    case VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR:
        if (isSupportedRotation) {
            *isSupportedRotation = true;
        }
        return SDL_GPU_SWAPCHAINTRANSFORM_ROTATE_270;
    default:
        if (isSupportedRotation) {
            *isSupportedRotation = false;
        }
        return SDL_GPU_SWAPCHAINTRANSFORM_IDENTITY;
    }
}

SDL_FORCE_INLINE VulkanSwapchainTransformSelection VULKAN_INTERNAL_SelectSwapchainTransformAndExtent(
    const VkSurfaceCapabilitiesKHR *capabilities,
    Uint32 windowWidth,
    Uint32 windowHeight,
    bool allowPreTransform,
    bool isApple,
    bool isAndroidOrOpenHarmony)
{
    VulkanSwapchainTransformSelection selection;
    Uint32 desiredWidth;
    Uint32 desiredHeight;

    SDL_zero(selection);

    if (allowPreTransform) {
        bool isSupportedRotation = false;
        SDL_GPUSwapchainTransform mapped = VULKAN_INTERNAL_VkTransformToSDL(
            capabilities->currentTransform,
            &isSupportedRotation);
        if (isSupportedRotation &&
            (capabilities->supportedTransforms & capabilities->currentTransform) != 0) {
            selection.preTransform = capabilities->currentTransform;
            selection.sdlTransform = mapped;
        } else if ((capabilities->supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) != 0) {
            selection.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
            selection.sdlTransform = SDL_GPU_SWAPCHAINTRANSFORM_IDENTITY;
        } else {
            selection.preTransform = capabilities->currentTransform;
            selection.sdlTransform = mapped;
        }
    } else if (isAndroidOrOpenHarmony) {
        selection.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
        selection.sdlTransform = SDL_GPU_SWAPCHAINTRANSFORM_IDENTITY;
    } else {
        selection.preTransform = capabilities->currentTransform;
        selection.sdlTransform = SDL_GPU_SWAPCHAINTRANSFORM_IDENTITY;
    }

    selection.matchedCurrentTransform = (selection.preTransform == capabilities->currentTransform);

    if (isApple) {
        desiredWidth = capabilities->currentExtent.width;
        desiredHeight = capabilities->currentExtent.height;
    } else {
        desiredWidth = windowWidth;
        desiredHeight = windowHeight;
        // On Android/OpenHarmony with pre-transform enabled, currentExtent updates atomically
        // with currentTransform on orientation changes, avoiding stale cached window sizes.
        if (allowPreTransform &&
            isAndroidOrOpenHarmony &&
            capabilities->currentExtent.width != 0xFFFFFFFFu &&
            capabilities->currentExtent.height != 0xFFFFFFFFu) {
            desiredWidth = capabilities->currentExtent.width;
            desiredHeight = capabilities->currentExtent.height;
        }
    }

    if (allowPreTransform &&
        (selection.preTransform == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR ||
         selection.preTransform == VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR)) {
        Uint32 tmp = desiredWidth;
        desiredWidth = desiredHeight;
        desiredHeight = tmp;
    }

    if (isApple) {
        selection.imageExtent.width = desiredWidth;
        selection.imageExtent.height = desiredHeight;
    } else {
        selection.imageExtent.width = SDL_clamp(
            desiredWidth,
            capabilities->minImageExtent.width,
            capabilities->maxImageExtent.width);
        selection.imageExtent.height = SDL_clamp(
            desiredHeight,
            capabilities->minImageExtent.height,
            capabilities->maxImageExtent.height);
    }

    return selection;
}

SDL_FORCE_INLINE bool VULKAN_INTERNAL_ShouldRecreateOnSuboptimal(
    bool isAndroidOrOpenHarmony,
    bool allowPreTransform,
    bool preTransformMatchedSurface)
{
    if (!isAndroidOrOpenHarmony) {
        return true;
    }
    return allowPreTransform && preTransformMatchedSurface;
}

#endif // SDL_VULKAN_SWAPCHAIN_TRANSFORM_H
