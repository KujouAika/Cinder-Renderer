#pragma once
#include "RHI/Vulkan/VulkanDevice.h"
#include <mutex>

enum class EVulkanQueueType : uint8_t
{
    Graphics = 0,
    Present,
    AsyncCompute,
    Transfer,
    Count,
};

class FVulkanQueue
{
public:
    FVulkanQueue(FVulkanDevice& Device, uint32_t FamilyIndex, EVulkanQueueType QueueType);
    ~FVulkanQueue() = default;

    FVulkanQueue(const FVulkanQueue&) = delete;
    FVulkanQueue& operator=(const FVulkanQueue&) = delete;

    void Submit(const VkSubmitInfo2& SubmitInfo, VkFence Fence);
    void Submit(uint32_t SubmitCount, const VkSubmitInfo2* pSubmits, VkFence Fence);
    VkResult Present(const VkPresentInfoKHR& PresentInfo);

    VkQueue GetHandle() const { return Handle; }
    uint32_t GetFamilyIndex() const { return FamilyIndex; }
    uint32_t GetQueueIndex() const { return QueueIndex; }

private:
    VkQueue Handle = VK_NULL_HANDLE;
    uint32_t FamilyIndex = 0;
    uint32_t QueueIndex = 0;

    FVulkanDevice* Device = nullptr;
    std::mutex Mutex;
};