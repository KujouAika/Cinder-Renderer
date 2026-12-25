#pragma once
#include "RHI/RHIResources.h"
#include "RHI/Vulkan/VulkanCommon.h"
#include <stdexcept>

class FVulkanBuffer : public FRHIBuffer
{
public:
    FVulkanBuffer(
        VkBuffer InBuffer,
        VmaAllocation InAllocation,
        VmaAllocator InAllocator,
        VkDevice InLogicalDevice,
        const FRHIBufferDesc& InDesc,
        const VmaAllocationInfo& InAllocationInfo = {})
        : FRHIBuffer(InDesc)
        , Buffer(InBuffer)
        , Allocation(InAllocation)
        , Allocator(InAllocator)
        , LogicalDevice(InLogicalDevice)
        , AllocationInfo(InAllocationInfo)
        , bPersistentlyMapped(InAllocationInfo.pMappedData != nullptr)
    {
        if (Buffer != VK_NULL_HANDLE && LogicalDevice != VK_NULL_HANDLE &&
            (InDesc.Usage & ERHIBufferUsage::ShaderDeviceAddress))
        {
            VkBufferDeviceAddressInfo AddressInfo{};
            ZeroVulkanStruct(AddressInfo, VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO);
            AddressInfo.buffer = Buffer;
            DeviceAddress = vkGetBufferDeviceAddress(LogicalDevice, &AddressInfo);
        }
    }

    virtual ~FVulkanBuffer() override
    {
        if (bManuallyMapped && Allocator != VK_NULL_HANDLE && Allocation != VK_NULL_HANDLE)
        {
            vmaUnmapMemory(Allocator, Allocation);
            bManuallyMapped = false;
        }

        if (Buffer != VK_NULL_HANDLE && Allocator != VK_NULL_HANDLE)
        {
            vmaDestroyBuffer(Allocator, Buffer, Allocation);
            Buffer = VK_NULL_HANDLE;
            Allocation = VK_NULL_HANDLE;
        }
    }

    virtual uint64_t GetDeviceAddress() const override
    {
        return DeviceAddress;
    }

    virtual void* Map() override
    {
        if (bPersistentlyMapped)
        {
            return AllocationInfo.pMappedData;
        }

        if (Allocator == VK_NULL_HANDLE || Allocation == VK_NULL_HANDLE)
        {
            return nullptr;
        }

        if (!bManuallyMapped)
        {
            if (vmaMapMemory(Allocator, Allocation, &MappedPtr) != VK_SUCCESS)
            {
                throw std::runtime_error("错误：映射 Vulkan Buffer 内存失败！");
            }
            bManuallyMapped = true;
        }
        return MappedPtr;
    }

    virtual void Unmap() override
    {
        if (bPersistentlyMapped)
        {
            return;
        }

        if (bManuallyMapped && Allocator != VK_NULL_HANDLE && Allocation != VK_NULL_HANDLE)
        {
            vmaUnmapMemory(Allocator, Allocation);
            MappedPtr = nullptr;
            bManuallyMapped = false;
        }
    }

    virtual void Flush(uint64_t InOffset = 0, uint64_t InSize = UINT64_MAX) const override
    {
        if (Allocator != VK_NULL_HANDLE && Allocation != VK_NULL_HANDLE)
        {
            const VkDeviceSize ActualSize = (InSize == UINT64_MAX) ? VK_WHOLE_SIZE : static_cast<VkDeviceSize>(InSize);
            vmaFlushAllocation(Allocator, Allocation, static_cast<VkDeviceSize>(InOffset), ActualSize);
        }
    }

    virtual void Invalidate(uint64_t InOffset = 0, uint64_t InSize = UINT64_MAX) const override
    {
        if (Allocator != VK_NULL_HANDLE && Allocation != VK_NULL_HANDLE)
        {
            const VkDeviceSize ActualSize = (InSize == UINT64_MAX) ? VK_WHOLE_SIZE : static_cast<VkDeviceSize>(InSize);
            vmaInvalidateAllocation(Allocator, Allocation, static_cast<VkDeviceSize>(InOffset), ActualSize);
        }
    }

    VkBuffer GetHandle() const { return Buffer; }
    VmaAllocation GetAllocation() const { return Allocation; }

private:
    VkBuffer Buffer = VK_NULL_HANDLE;
    VmaAllocation Allocation = VK_NULL_HANDLE;
    VmaAllocator Allocator = VK_NULL_HANDLE;
    VkDevice LogicalDevice = VK_NULL_HANDLE;
    VmaAllocationInfo AllocationInfo{};
    uint64_t DeviceAddress = 0;
    void* MappedPtr = nullptr;
    bool bPersistentlyMapped = false;
    bool bManuallyMapped = false;
};
