#pragma once

#include <vulkan/vulkan.h>

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wnullability-completeness"
#pragma clang diagnostic ignored "-Wunused-variable"
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wmissing-field-initializers"
#endif
#include "ThirdParty/VMA/vk_mem_alloc.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

#include "RHI/RHIDefinitions.h"

constexpr uint32_t VK_API_VERSION = VK_API_VERSION_1_3;

template<class T>
static inline void ZeroVulkanStruct(T& InStructObj, VkStructureType InType)
{
    InStructObj = {};
    InStructObj.sType = InType;
    InStructObj.pNext = nullptr;
}

namespace VulkanUtils
{
    inline VkFormat ToVkFormat(ERHIFormat InFormat)
    {
        switch (InFormat)
        {
        case ERHIFormat::Undefined:                return VK_FORMAT_UNDEFINED;
        case ERHIFormat::R8G8B8A8_UNORM:           return VK_FORMAT_R8G8B8A8_UNORM;
        case ERHIFormat::R8G8B8A8_SRGB:            return VK_FORMAT_R8G8B8A8_SRGB;
        case ERHIFormat::B8G8R8A8_UNORM:           return VK_FORMAT_B8G8R8A8_UNORM;
        case ERHIFormat::B8G8R8A8_SRGB:            return VK_FORMAT_B8G8R8A8_SRGB;
        case ERHIFormat::A2B10G10R10_UNORM_PACK32: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
        case ERHIFormat::R16G16B16A16_SFLOAT:      return VK_FORMAT_R16G16B16A16_SFLOAT;
        case ERHIFormat::R32_SFLOAT:               return VK_FORMAT_R32_SFLOAT;
        case ERHIFormat::R32G32_UINT:              return VK_FORMAT_R32G32_UINT;
        case ERHIFormat::D32_SFLOAT:               return VK_FORMAT_D32_SFLOAT;
        default:                                   return VK_FORMAT_UNDEFINED;
        }
    }

    inline ERHIFormat FromVkFormat(VkFormat InFormat)
    {
        switch (InFormat)
        {
        case VK_FORMAT_R8G8B8A8_UNORM:           return ERHIFormat::R8G8B8A8_UNORM;
        case VK_FORMAT_R8G8B8A8_SRGB:            return ERHIFormat::R8G8B8A8_SRGB;
        case VK_FORMAT_B8G8R8A8_UNORM:           return ERHIFormat::B8G8R8A8_UNORM;
        case VK_FORMAT_B8G8R8A8_SRGB:            return ERHIFormat::B8G8R8A8_SRGB;
        case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return ERHIFormat::A2B10G10R10_UNORM_PACK32;
        case VK_FORMAT_R16G16B16A16_SFLOAT:      return ERHIFormat::R16G16B16A16_SFLOAT;
        case VK_FORMAT_R32_SFLOAT:               return ERHIFormat::R32_SFLOAT;
        case VK_FORMAT_R32G32_UINT:              return ERHIFormat::R32G32_UINT;
        case VK_FORMAT_D32_SFLOAT:               return ERHIFormat::D32_SFLOAT;
        default:                                 return ERHIFormat::Undefined;
        }
    }

    inline bool IsDepthFormat(ERHIFormat InFormat)
    {
        return InFormat == ERHIFormat::D32_SFLOAT;
    }

    inline VkImageAspectFlags GetImageAspectFlags(ERHIFormat InFormat)
    {
        return IsDepthFormat(InFormat) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    }

    inline VkShaderStageFlags ToVkShaderStageFlags(ERHIShaderStage InStages)
    {
        VkShaderStageFlags Flags = 0;
        if (InStages & ERHIShaderStage::Vertex)
        {
            Flags |= VK_SHADER_STAGE_VERTEX_BIT;
        }
        if (InStages & ERHIShaderStage::Fragment)
        {
            Flags |= VK_SHADER_STAGE_FRAGMENT_BIT;
        }
        if (InStages & ERHIShaderStage::Compute)
        {
            Flags |= VK_SHADER_STAGE_COMPUTE_BIT;
        }
#ifdef VK_EXT_mesh_shader
        if (InStages & ERHIShaderStage::Task)
        {
            Flags |= VK_SHADER_STAGE_TASK_BIT_EXT;
        }
        if (InStages & ERHIShaderStage::Mesh)
        {
            Flags |= VK_SHADER_STAGE_MESH_BIT_EXT;
        }
#endif
        return Flags;
    }
}
