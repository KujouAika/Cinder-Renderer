#pragma once
#include "RHI/RHIResources.h"
#include "RHI/Vulkan/VulkanCommon.h"

class FVulkanBuffer : public FRHIBuffer {
public:
    FVulkanBuffer(VkBuffer buffer, VmaAllocation allocation, VmaAllocator allocator, const FRHIBufferDesc& desc)
        : FRHIBuffer(desc), Buffer(buffer), Allocation(allocation), Allocator(allocator) {
    }

    virtual ~FVulkanBuffer() {
        if (Buffer != VK_NULL_HANDLE && Allocator != VK_NULL_HANDLE) {
            vmaDestroyBuffer(Allocator, Buffer, Allocation);
        }
    }

    VkBuffer GetHandle() const { return Buffer; }

private:
    VkBuffer Buffer;
    VmaAllocation Allocation;
    VmaAllocator Allocator; // 需要持有分配器来销毁自己
};