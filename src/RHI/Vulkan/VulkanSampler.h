#pragma once
#include "RHI/RHIResources.h"
#include "RHI/Vulkan/VulkanCommon.h"

class FVulkanSampler : public FRHISampler
{
public:
    FVulkanSampler(VkSampler InSampler, VkDevice InLogicalDevice, const FRHISamplerDesc& InDesc)
        : FRHISampler(InDesc)
        , Sampler(InSampler)
        , LogicalDevice(InLogicalDevice)
    {
    }

    virtual ~FVulkanSampler() override
    {
        if (Sampler != VK_NULL_HANDLE && LogicalDevice != VK_NULL_HANDLE)
        {
            vkDestroySampler(LogicalDevice, Sampler, nullptr);
            Sampler = VK_NULL_HANDLE;
        }
    }

    VkSampler GetHandle() const { return Sampler; }

private:
    VkSampler Sampler = VK_NULL_HANDLE;
    VkDevice LogicalDevice = VK_NULL_HANDLE;
};
