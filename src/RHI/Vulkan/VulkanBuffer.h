#pragma once
#include "RHI/RHIResources.h"
#include "RHI/Vulkan/VulkanCommon.h"

class FVulkanBuffer : public FRHIBuffer {
public:
    FVulkanBuffer(VkBuffer Buffer, VmaAllocation Allocation, VmaAllocator Allocator, const FRHIBufferDesc& Desc)
        : FRHIBuffer(Desc), Buffer(Buffer), Allocation(Allocation), Allocator(Allocator) {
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