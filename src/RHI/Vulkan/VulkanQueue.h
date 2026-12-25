#pragma once
#include "RHI/Vulkan/VulkanCommon.h"
#include <mutex>

class FVulkanDevice;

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
    FVulkanQueue(FVulkanDevice& InDevice, uint32_t InFamilyIndex, EVulkanQueueType InQueueType);
    ~FVulkanQueue() = default;

    FVulkanQueue(const FVulkanQueue&) = delete;
    FVulkanQueue& operator=(const FVulkanQueue&) = delete;

    void Submit(const VkSubmitInfo2& InSubmitInfo, VkFence InFence = VK_NULL_HANDLE);
    void Submit(uint32_t InSubmitCount, const VkSubmitInfo2* InSubmits, VkFence InFence = VK_NULL_HANDLE);
    VkResult Present(const VkPresentInfoKHR& InPresentInfo);

    VkQueue GetHandle() const { return Handle; }
    uint32_t GetFamilyIndex() const { return FamilyIndex; }
    uint32_t GetQueueIndex() const { return QueueIndex; }
    EVulkanQueueType GetQueueType() const { return QueueType; }

private:
    VkQueue Handle = VK_NULL_HANDLE;
    uint32_t FamilyIndex = 0;
    uint32_t QueueIndex = 0;
    EVulkanQueueType QueueType = EVulkanQueueType::Graphics;

    FVulkanDevice* Device = nullptr;
    std::mutex Mutex;
};
