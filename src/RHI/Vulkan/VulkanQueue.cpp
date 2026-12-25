#include "RHI/Vulkan/VulkanQueue.h"
#include "RHI/Vulkan/VulkanDevice.h"
#include <stdexcept>

FVulkanQueue::FVulkanQueue(FVulkanDevice& InDevice, uint32_t InFamilyIndex, EVulkanQueueType InQueueType)
    : FamilyIndex(InFamilyIndex)
    , QueueIndex(0)
    , QueueType(InQueueType)
    , Device(&InDevice)
{
    vkGetDeviceQueue(Device->GetLogicalDevice(), FamilyIndex, QueueIndex, &Handle);
}

void FVulkanQueue::Submit(const VkSubmitInfo2& InSubmitInfo, VkFence InFence)
{
    Submit(1, &InSubmitInfo, InFence);
}

void FVulkanQueue::Submit(uint32_t InSubmitCount, const VkSubmitInfo2* InSubmits, VkFence InFence)
{
    // 加锁，确保多线程下不会同时向同一个 Queue 提交指令
    std::lock_guard<std::mutex> Lock(Mutex);
    VkResult Result = vkQueueSubmit2(Handle, InSubmitCount, InSubmits, InFence);
    if (Result != VK_SUCCESS)
    {
        throw std::runtime_error("错误：vkQueueSubmit2 提交命令失败！(VkResult=" + std::to_string(static_cast<int>(Result)) + ")");
    }
}

VkResult FVulkanQueue::Present(const VkPresentInfoKHR& InPresentInfo)
{
    // Present 同样需要对 Queue 加锁
    std::lock_guard<std::mutex> Lock(Mutex);
    return vkQueuePresentKHR(Handle, &InPresentInfo);
}
