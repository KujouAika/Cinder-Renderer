#pragma once
#include <vulkan/vulkan.h>
#include "ThirdParty/VMA/vk_mem_alloc.h"

constexpr uint32_t VK_API_VERSION = VK_API_VERSION_1_3;

template< class T >
static inline void ZeroVulkanStruct(T& structObj, VkStructureType type)
{
    structObj = {};
    structObj.sType = type;
    structObj.pNext = nullptr;
}